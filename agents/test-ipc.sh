#!/bin/sh
# Headless smoke test for the IPC D-Bus transport (agents/IPC.md).
#
# Starts the *uninstalled* build headless with two virtual monitors on a
# private session bus, opens/closes clients, and prints what `gdbus monitor`
# sees plus the results of a few calls.
#
# Usage: agents/test-ipc.sh [layout|nolayout] [logfile]
#   layout   (default) layout system on  -> virtual per-monitor workspaces
#   nolayout           layout system off -> Mutter workspaces, no "floating"
#
# ANIM=1 keeps animations on (to count signals per operation).
# Exit status is non-zero if a check fails.

set -u
cd "$(dirname "$0")/.."
B="$PWD/build"
MODE="${1:-layout}"
LOG="${2:-/tmp/ipc-test.log}"
OUT="${OUT:-/tmp/ipc-test.out}"
CFG="$(mktemp -d)"
mkdir -p "$CFG/mutterland"
if [ "$MODE" = layout ]; then
  cat > "$CFG/mutterland/config.json" <<JSON
{ "layout": { "enabled": true, "workspaces": 4, "default": "tiling" }, "ipc": { "socket": true } }
JSON
else
  echo '{ "ipc": { "socket": true } }' > "$CFG/mutterland/config.json"
fi

export XDG_CONFIG_HOME="$CFG"
export MUTTER_IPC_SOCKET="$CFG/ipc.sock"
[ "${ANIM:-0}" = 1 ] || export MUTTER_DEBUG_DISABLE_ANIMATIONS=1
: > "$OUT"

dbus-run-session -- sh -c '
  B="$1"; LOG="$2"; OUT="$3"
  N=org.mutterland.Compositor; P=/org/mutterland/Compositor; I=org.mutterland.Compositor1
  call() { gdbus call --session -d $N -o $P -m $I.$1 "${@:2}" 2>&1; }
  "$B/src/mutter" --headless --wayland \
    --virtual-monitor 1280x720 --virtual-monitor 1280x720 \
    --wayland-display=ipc-test-0 \
    --mutter-plugin="$B/src/compositor/mutterland/libmutterland.so" >"$LOG" 2>&1 &
  M=$!
  gdbus wait --session --timeout 15 $N || { echo "NO BUS NAME" >>"$OUT"; kill $M; exit 1; }
  gdbus monitor --session -d $N >"$OUT.monitor" 2>&1 &
  W=$!
  # socket transport: a subscriber feed for the whole run
  echo "{\"method\":\"Subscribe\",\"id\":0}" |
    socat -t 100 - UNIX-CONNECT:"$MUTTER_IPC_SOCKET" >"$OUT.socket" 2>&1 &
  S=$!
  sock() { echo "$1" | socat -t1 - UNIX-CONNECT:"$MUTTER_IPC_SOCKET" 2>&1; }
  sleep 1
  echo "== GetState (empty)" >>"$OUT"; call GetState >>"$OUT"
  export WAYLAND_DISPLAY=ipc-test-0
  foot -T C1 sleep 60 >/dev/null 2>&1 & P1=$!
  sleep 2
  foot -T C2 sleep 60 >/dev/null 2>&1 & P2=$!
  sleep 2
  echo "== GetState (2 clients)" >>"$OUT"; call GetState >>"$OUT"
  echo "== properties" >>"$OUT"
  for p in Version Serial Features ExecAllowed; do
    printf "%s = " $p >>"$OUT"
    gdbus call --session -d $N -o $P -m org.freedesktop.DBus.Properties.Get $I $p >>"$OUT" 2>&1
  done
  echo "== Dispatch focusWindowLeft" >>"$OUT"; call Dispatch focusWindowLeft >>"$OUT"
  echo "== Dispatch exec true (must be Denied)" >>"$OUT"; call Dispatch "exec true" >>"$OUT"
  echo "== Dispatch nonsense (must be InvalidArgs)" >>"$OUT"; call Dispatch nonsense >>"$OUT"
  echo "== FocusWindow 999999 (must be NotFound)" >>"$OUT"; call FocusWindow 999999 >>"$OUT"
  # (stock switch_workspace in default.c logs CRITICALs with animations off
  # and layout off; unrelated to IPC, so only exercise it with layout on.)
  if [ "$4" = layout ]; then
    echo "== workspace switch" >>"$OUT"; call Dispatch "workspace 2" >>"$OUT"; sleep 2
    call Dispatch "workspace 1" >>"$OUT"; sleep 2
  fi
  ID=$(gdbus call --session -d $N -o $P -m $I.GetState | grep -o "uint64 [0-9]*" | sed -n 2p | cut -d" " -f2)
  echo "== typed methods" >>"$OUT"
  if [ "$4" = layout ]; then
    echo "-- SetWindowGeometry tiled (must be NotFloating)" >>"$OUT"; call SetWindowGeometry "$ID" "(100,100,500,400)" >>"$OUT"
    echo "-- SetWindowFloating true" >>"$OUT"; call SetWindowFloating "$ID" true >>"$OUT"; sleep 1
    echo "-- SetWindowGeometry floating" >>"$OUT"; call SetWindowGeometry "$ID" "(100,100,500,400)" >>"$OUT"; sleep 1
    echo "-- MoveWindowToWorkspace ws3" >>"$OUT"; call MoveWindowToWorkspace "$ID" "" 3 false >>"$OUT"; sleep 1
    echo "-- MoveWindowToWorkspace bad output (must be NotFound)" >>"$OUT"; call MoveWindowToWorkspace "$ID" "9" 1 false >>"$OUT"
    echo "-- SwitchWorkspace 3" >>"$OUT"; call SwitchWorkspace "" 3 >>"$OUT"; sleep 2
    echo "-- SwitchWorkspace 99 (must be NotFound)" >>"$OUT"; call SwitchWorkspace "" 99 >>"$OUT"
    call SwitchWorkspace "" 1 >>"$OUT"; sleep 2
    call MoveWindowToWorkspace "$ID" "" 1 false >>"$OUT"; sleep 1
    call SetWindowFloating "$ID" false >>"$OUT"; sleep 1
  else
    echo "-- SetWindowFloating (must be Disabled)" >>"$OUT"; call SetWindowFloating "$ID" true >>"$OUT"
    echo "-- SetWindowGeometry" >>"$OUT"; call SetWindowGeometry "$ID" "(100,100,500,400)" >>"$OUT"; sleep 1
  fi
  echo "== socket requests" >>"$OUT"
  sock "{\"id\":1,\"method\":\"GetState\"}" | cut -c1-200 >>"$OUT"
  sock "{\"id\":2,\"method\":\"Dispatch\",\"params\":[\"exec true\"]}" >>"$OUT"
  sock "{\"id\":3,\"method\":\"Dispatch\",\"params\":[\"nonsense\"]}" >>"$OUT"
  sock "{\"id\":4,\"method\":\"FocusWindow\",\"params\":[999999]}" >>"$OUT"
  sock "{\"id\":5,\"method\":\"FocusWindow\",\"params\":[\"x\"]}" >>"$OUT"
  sock "{\"id\":6,\"method\":\"Nope\"}" >>"$OUT"
  sock "not json" >>"$OUT"
  sock "{\"id\":8,\"method\":\"Dispatch\",\"params\":[\"focusWindowLeft\"]}" >>"$OUT"
  echo "-- ReloadConfig" >>"$OUT"; call ReloadConfig >>"$OUT"; sleep 1
  echo "-- SwitchWorkspace 0 (must be InvalidArgs)" >>"$OUT"; call SwitchWorkspace "" 0 >>"$OUT"
  echo "== CloseWindow via id of first window" >>"$OUT"
  ID=$(gdbus call --session -d $N -o $P -m $I.GetState | grep -o "uint64 [0-9]*" | sed -n 2p | cut -d" " -f2)
  call CloseWindow "$ID" >>"$OUT"
  sleep 2
  echo "== GetState (after close)" >>"$OUT"; call GetState >>"$OUT"
  kill $P1 $P2 $W $S $M 2>/dev/null
  wait 2>/dev/null
' sh "$B" "$LOG" "$OUT" "$MODE" >/dev/null 2>&1

rm -rf "$CFG"
cat "$OUT"
echo "== monitor"; cat "$OUT.monitor"
echo "== log"; grep -E "IPC|CRITICAL|WARNING|assert" "$LOG"

# ---- checks -------------------------------------------------------------
FAIL=0
ok()  { echo "ok   $1"; }
bad() { echo "FAIL $1"; FAIL=1; }
chk() { desc="$1"; shift; if "$@"; then ok "$desc"; else bad "$desc"; fi; }
has() { grep -q -- "$1" "$2"; }

M="$OUT.monitor"
SERIALS=$(grep -o "^/org/mutterland/Compositor: org.mutterland.Compositor1\.[A-Za-z]* (uint64 [0-9]*" "$M" | grep -o "[0-9]*$")
chk "signals seen" test -n "$SERIALS"
chk "serials strictly increase" sh -c 'echo "$1" | awk "NR>1 && \$1<=p {exit 1} {p=\$1}"' sh "$SERIALS"
LAST=$(echo "$SERIALS" | tail -1)
FINAL=$(grep -o "^(uint64 [0-9]*" "$OUT" | tail -1 | grep -o "[0-9]*$")
chk "final GetState serial ($FINAL) == last signal ($LAST)" test "$FINAL" = "$LAST"
chk "exec Denied"          has "org.mutterland.Error.Denied" "$OUT"
chk "bad command InvalidArgs" has "org.mutterland.Error.InvalidArgs" "$OUT"
chk "unknown window NotFound" has "org.mutterland.Error.NotFound" "$OUT"
if [ "$MODE" = layout ]; then
  chk "Features has layout" has "Features = .*layout" "$OUT"
  chk "windows carry floating" has "'floating'" "$OUT"
else
  chk "Features lacks layout" sh -c '! grep -q "Features = .*layout" "$1"' sh "$OUT"
  chk "no floating key" sh -c '! grep -q "'"'"'floating'"'"': <" "$1"' sh "$OUT"
fi
chk "ConfigReloaded signalled" has "ConfigReloaded (uint64 [0-9]*, true)" "$M"
chk "SwitchWorkspace 0 InvalidArgs" sh -c '[ $(grep -c "Error.InvalidArgs" "$1") -ge 2 ]' sh "$OUT"
if [ "$MODE" = layout ]; then
  chk "NotFound for bad output/workspace" sh -c '[ $(grep -c "Error.NotFound" "$1") -ge 2 ]' sh "$OUT"
  chk "tiled SetWindowGeometry NotFloating" has "Error.NotFloating" "$OUT"
  chk "floating window moved to requested x,y" has "'geometry': <(100, 100, " "$M"
  chk "window floating:true event" has "'floating': <true>" "$M"
  chk "window moved to workspace 3" has "'workspace': <uint32 3>" "$M"
else
  chk "SetWindowFloating Disabled" has "Error.Disabled" "$OUT"
fi
# ---- socket transport ----
SOUT=$(sed -n '/== socket requests/,/-- ReloadConfig/p' "$OUT")
sk() { desc="$1"; pat="$2"; if echo "$SOUT" | grep -q "$pat"; then ok "$desc"; else bad "$desc"; fi; }
sk "socket: GetState ok"               '"id":1.*"ok":\[[0-9]'
sk "socket: exec Denied"               '"id":2.*"code":"Denied"'
sk "socket: nonsense InvalidArgs"      '"id":3.*"code":"InvalidArgs"'
sk "socket: unknown id NotFound"       '"id":4.*"code":"NotFound"'
sk "socket: wrong arg type InvalidArgs" '"id":5.*"code":"InvalidArgs"'
sk "socket: unknown method InvalidArgs" '"id":6.*"code":"InvalidArgs"'
sk "socket: bad JSON InvalidArgs"      '"err".*InvalidArgs'
[ "$MODE" = layout ] && sk "socket: valid dispatch ok"         '"id":8.*"ok":\[\]'  # focusWindowLeft needs the layout
# Same events, names and serials on both transports (drift check).
python3 -I - "$M" "$OUT.socket" <<'PY'
import json,re,sys
dbus=[(m.group(1),int(m.group(2))) for m in re.finditer(r"Compositor1\.(\w+) \(uint64 (\d+)",open(sys.argv[1]).read())]
sock=[]
for l in open(sys.argv[2]):
    try: o=json.loads(l)
    except Exception: continue
    if "event" in o and o["event"]!="State": sock.append((o["event"],o["serial"]))
print("dbus events",len(dbus),"socket events",len(sock))
sys.exit(0 if dbus==sock and dbus else 1)
PY
chk "socket feed == D-Bus signals (names+serials)" test $? = 0
chk "socket: first line is the State event" sh -c 'head -3 "$1" | grep -q "\"event\":\"State\""' sh "$OUT.socket"
chk "no CRITICAL in log" sh -c '! grep -q CRITICAL "$1"' sh "$LOG"
# every window id named by a WindowChanged/WindowClosed/FocusChanged was
# announced by a WindowOpened earlier in the stream
UNKNOWN=$(sed -n \
  -e "s/.*\\.WindowOpened (uint64 [0-9]*, {'id': <uint64 \\([0-9]*\\)>.*/O \\1/p" \
  -e "s/.*\\.\\(WindowChanged\\|WindowClosed\\|FocusChanged\\) (uint64 [0-9]*, uint64 \\([0-9]*\\).*/U \\2/p" "$M" |
  awk '$1=="O"{s[$2]=1} $1=="U"&&$2!=0&&!s[$2]{print $2}')
chk "no event names an unannounced window" test -z "$UNKNOWN"
echo "signals per type:"; grep -o "Compositor1\.[A-Za-z]*" "$M" | sort | uniq -c
exit $FAIL
