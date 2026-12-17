#!/bin/sh
# Headless test for the IPC Wayland bridge (agents/IPC.md §13):
# ext-foreign-toplevel-list-v1 and ext-workspace-v1.
#
# Only "ipc.wayland" is enabled (D-Bus and socket off), which also checks
# that the core starts for the bridge alone.
#
# Usage: agents/test-ipc-wayland.sh [layout|nolayout] [logfile]
# Exit status is non-zero if a check fails.

set -u
cd "$(dirname "$0")/.."
# Never run a compositor on the caller's session bus: use a private one.
[ -n "${IPC_WL_IN_SESSION:-}" ] || exec env IPC_WL_IN_SESSION=1 dbus-run-session -- "$0" "$@"
B="$PWD/build"
MODE="${1:-layout}"
LOG="${2:-/tmp/ipc-wl.log}"
T="$(mktemp -d)"
S="$B/src"
CLIENT="$T/client"

cc -Wall -I"$S" -o "$CLIENT" agents/tools/ipc-wayland-client.c \
  "$S/ext-foreign-toplevel-list-v1-protocol.c" "$S/ext-workspace-v1-protocol.c" \
  "$S/wlr-foreign-toplevel-management-unstable-v1-protocol.c" \
  $(pkg-config --cflags --libs wayland-client) || { echo "client build failed"; exit 1; }

mkdir -p "$T/cfg/mutterland"
if [ "$MODE" = layout ]; then
  echo '{ "layout": { "enabled": true, "workspaces": 3, "default": "tiling" }, "ipc": { "dbus": false, "wayland": true } }' > "$T/cfg/mutterland/config.json"
else
  echo '{ "ipc": { "dbus": false, "wayland": true } }' > "$T/cfg/mutterland/config.json"
fi
export XDG_CONFIG_HOME="$T/cfg"
# Layout-off workspace switches need animations (stock default.c asserts).
[ "$MODE" = layout ] && export MUTTER_DEBUG_DISABLE_ANIMATIONS=1
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
DISP=ipc-wl-0

FAIL=0
ok()   { echo "ok   $1"; }
bad()  { echo "FAIL $1"; FAIL=1; }
has()  { grep -q -- "$2" "$1" && ok "$3" || bad "$3 (missing: $2)"; }
hasnt(){ grep -q -- "$2" "$1" && bad "$3 (unexpected: $2)" || ok "$3"; }

G_MESSAGES_DEBUG=all "$B/src/mutter" --headless --wayland \
  --virtual-monitor 1280x720 --virtual-monitor 1280x720 \
  --wayland-display=$DISP \
  --mutter-plugin="$B/src/compositor/mutterland/libmutterland.so" >"$LOG" 2>&1 &
M=$!
i=0; while [ ! -S "$XDG_RUNTIME_DIR/$DISP" ] && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
sleep 1
export WAYLAND_DISPLAY=$DISP

has "$LOG" "IPC: enabled (Wayland)" "core started with only the Wayland bridge"

foot -T C1 sleep 60 >/dev/null 2>&1 & P1=$!
sleep 2
foot -T C2 sleep 60 >/dev/null 2>&1 & P2=$!
sleep 2

"$CLIENT" -t 1 > "$T/initial" 2>&1
echo "-- initial"; cat "$T/initial"
has "$T/initial" 'title="C1"' "existing window C1 listed"
has "$T/initial" 'title="C2"' "existing window C2 listed"
has "$T/initial" 'toplevel mutterland-[0-9]* ' "stable identifiers"
[ "$(grep -c '^toplevel ' "$T/initial")" = 2 ] && ok "exactly two toplevels" || bad "exactly two toplevels"
has "$T/initial" '^group-output-enter' "group enters an output"
if [ "$MODE" = layout ]; then
  [ "$(grep -c '^workspace-caps ' "$T/initial")" = 6 ] && ok "6 workspaces (2 outputs x 3)" || bad "6 workspaces"
  [ "$(grep -c '^group$' "$T/initial")" = 2 ] && ok "one group per output" || bad "one group per output"
  has "$T/initial" '^workspace-caps 1/2 1 coord=1 name=2' "workspace 1/2 id/name/coordinates/activate cap"
  has "$T/initial" '^workspace 1/1 active=1' "1/1 active"
else
  [ "$(grep -c '^group$' "$T/initial")" = 1 ] && ok "one group (layout off)" || bad "one group (layout off)"
fi

# Live changes seen by a long-running client.
"$CLIENT" -t 9 > "$T/live" 2>&1 &
L=$!
sleep 1
foot -T C3 sh -c 'sleep 3; printf "\033]2;RENAMED\007"; sleep 60' >/dev/null 2>&1 & P3=$!
sleep 6
kill $P1 2>/dev/null; wait $P1 2>/dev/null
wait $L
echo "-- live"; cat "$T/live"
has "$T/live" 'title="C3"' "new window announced"
has "$T/live" 'title="RENAMED"' "title change announced"
has "$T/live" '^toplevel-closed ' "closed window announced"

# wlr-foreign-toplevel-management: state and requests (taskbars)
"$CLIENT" -t 1 > "$T/wlr0" 2>&1
has "$T/wlr0" '^wlr title="C2" app_id="foot" outputs=1' "wlr: window listed with its output"
has "$T/wlr0" '^wlr title="RENAMED".*' "wlr: C3 listed"
hasnt "$T/wlr0" 'state: .*minimized' "wlr: nothing minimized initially"
# exactly one activated
[ "$(grep '^wlr title' "$T/wlr0" | tail -n 2 | grep -c activated)" -le 1 ] && ok "wlr: at most one activated" || bad "wlr: several activated"
"$CLIENT" -t 3 -w minimize:C2 > "$T/wlr1" 2>&1
echo "-- wlr minimize"; cat "$T/wlr1"
has "$T/wlr1" '^wlr title="C2".*minimized' "wlr: minimize request reflected in state"
"$CLIENT" -t 3 -w unminimize:C2 > "$T/wlr2" 2>&1
has "$T/wlr2" '^wlr title="C2".*minimized' "wlr: (state before unminimize)"
"$CLIENT" -t 2 > "$T/wlr3" 2>&1
hasnt "$T/wlr3" '^wlr title="C2".*minimized' "wlr: unminimize request reflected"
"$CLIENT" -t 3 -w maximize:C2 > "$T/wlr4" 2>&1
has "$T/wlr4" '^wlr title="C2".*maximized' "wlr: maximize request reflected"
"$CLIENT" -t 3 -w unmaximize:C2 > "$T/wlr4b" 2>&1
"$CLIENT" -t 2 > "$T/wlr4c" 2>&1
hasnt "$T/wlr4c" '^wlr title="C2".*maximized' "wlr: unmaximize request reflected"
"$CLIENT" -t 3 -w fullscreen:C2 > "$T/wlr4d" 2>&1
"$CLIENT" -t 2 > "$T/wlr4e" 2>&1
has "$T/wlr4e" '^wlr title="C2".*fullscreen' "wlr: fullscreen request reflected"
"$CLIENT" -t 3 -w unfullscreen:C2 > "$T/wlr4f" 2>&1
"$CLIENT" -t 2 > "$T/wlr4g" 2>&1
hasnt "$T/wlr4g" '^wlr title="C2".*fullscreen' "wlr: unfullscreen request reflected"
"$CLIENT" -t 3 -w activate:RENAMED > "$T/wlr5" 2>&1
echo "-- wlr activate"; cat "$T/wlr5"
has "$T/wlr5" '^wlr title="RENAMED".*activated' "wlr: activate focuses the window"
"$CLIENT" -t 3 -w close:RENAMED > "$T/wlr6" 2>&1
has "$T/wlr6" '^wlr-closed title="RENAMED"' "wlr: close request closes the window"

# (after the wlr checks: switching workspaces hides this workspace's windows)
if [ "$MODE" = layout ]; then
  "$CLIENT" -t 2 -a 1/2 > "$T/act" 2>&1
  echo "-- activate"; cat "$T/act"
  has "$T/act" '^workspace 1/2 active=1' "activate switches workspace"
  hasnt "$T/act" '^workspace 2/2 active=1' "other output untouched"
  "$CLIENT" -t 1 > "$T/after" 2>&1
  has "$T/after" '^workspace 1/2 active=1' "new client sees the switched state"
  has "$T/after" '^workspace 1/1 active=0' "old workspace inactive"
  # `done` is atomic: every one shows exactly one active workspace per output
  awk '/^workspace-done active:/ { n1=0; n2=0; for (i=3;i<=NF;i++) { if ($i ~ /^1\//) n1++; if ($i ~ /^2\//) n2++ } if (n1!=1 || n2!=1) bad=1 } END { exit bad }' "$T/act" \
    && ok "every done has one active workspace per output" || bad "a done had !=1 active workspace on an output"
else
  "$CLIENT" -t 2 -a /2 > "$T/act" 2>&1
  echo "-- activate (layout off)"; cat "$T/act"
  has "$T/act" '^workspace /2 active=1' "activate works with layout off"
fi

if [ "$MODE" = layout ]; then
  # taskbar click on a window living on an inactive virtual workspace
  "$CLIENT" -t 3 -w activate:C2 > "$T/hidden" 2>&1
  echo "-- activate a window on a hidden workspace"; cat "$T/hidden"
  has "$T/hidden" '^workspace-done active: .*1/1' "activating a hidden window switches to its workspace"
  has "$T/hidden" '^wlr title="C2".*activated' "hidden window is activated"
  "$CLIENT" -t 2 > "$T/hidden2" 2>&1
  hasnt "$T/hidden2" '^wlr title="C2".*minimized' "hidden window not left minimized"
fi
# a client that vanishes must not hurt the compositor
"$CLIENT" -t 30 >/dev/null 2>&1 & K=$!
sleep 1; kill -9 $K 2>/dev/null; wait $K 2>/dev/null
"$CLIENT" -t 1 > "$T/final" 2>&1
has "$T/final" '^initial-done' "compositor survives a killed client"

kill $P2 $P3 2>/dev/null
kill -0 $M 2>/dev/null && ok "compositor alive" || bad "compositor alive"
# shutdown with a bridge client still connected
"$CLIENT" -t 30 >"$T/shut" 2>&1 & K=$!
sleep 1
kill $M; wait $M; RC=$?
kill $K 2>/dev/null; wait $K 2>/dev/null
[ $RC = 0 ] || [ $RC = 143 ] && ok "clean shutdown with a connected client (rc $RC)" || bad "shutdown rc $RC"
# NB: mutter does not dispose the plugin on SIGTERM, so this does not run
# the bridges' _free() paths; it only checks the compositor exits cleanly.
grep -qiE "segfault|stack trace|assertion|abort" "$LOG" && bad "crash in log on shutdown"
grep -E "CRITICAL|Wayland protocol error|ASSERT" "$LOG" | grep -v "actor_animate" | head -5
grep -qE "CRITICAL" "$LOG" && [ "$MODE" = layout ] && bad "no CRITICALs in log"
[ $FAIL = 0 ] && echo "ALL OK" || echo "FAILED"
rm -rf "$T"
exit $FAIL
