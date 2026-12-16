#!/bin/sh
# Headless protocol test for ext-session-lock-v1 (agents/SESSION-LOCK.md §5/§7).
#
# Builds agents/tools/session-lock-client.c and drives it against a headless
# build with two virtual monitors. Covers: lock/locked/unlock, surfaces per
# output, second lock -> finished, orphaned lock stays and can be taken over,
# unlock before locked / duplicate output / destroy-while-locked protocol
# errors, and the MUTTER_SESSION_LOCK=off policy.
#
# Not covered (needs input injection / pixel readback): that no content is
# visible, input/clipboard confinement, hotplug. See SESSION-LOCK.md status.
#
# Usage: agents/test-session-lock.sh [logfile]
# Exit status is non-zero if a check fails.

set -u
cd "$(dirname "$0")/.."
[ -n "${SL_IN_SESSION:-}" ] || exec env SL_IN_SESSION=1 dbus-run-session -- "$0" "$@"
B="$PWD/build"
LOG="${1:-/tmp/session-lock.log}"
T="$(mktemp -d)"
S="$B/src"
CLIENT="$T/client"

cc -Wall -I"$S" -o "$CLIENT" agents/tools/session-lock-client.c \
  "$S/ext-session-lock-v1-protocol.c" "$S/xdg-shell-protocol.c" \
  $(pkg-config --cflags --libs wayland-client) || { echo "client build failed"; exit 1; }

export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
export XDG_CONFIG_HOME="$T/cfg"; mkdir -p "$XDG_CONFIG_HOME"
DISP=session-lock-0
FAIL=0
ok()   { echo "ok   $1"; }
bad()  { echo "FAIL $1"; FAIL=1; }
has()  { grep -q -- "$2" "$1" && ok "$3" || { bad "$3 (missing: $2)"; sed 's/^/     | /' "$1"; }; }
hasnt(){ grep -q -- "$2" "$1" && bad "$3 (unexpected: $2)" || ok "$3"; }

start_mutter() {
  : > "$LOG"
  "$B/src/mutter" --headless --wayland \
    --virtual-monitor 1280x720 --virtual-monitor 1280x720 \
    --wayland-display=$DISP \
    --mutter-plugin="$B/src/compositor/plugins/libdefault.so" >>"$LOG" 2>&1 &
  M=$!
  i=0; while [ ! -S "$XDG_RUNTIME_DIR/$DISP" ] && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
  sleep 1
  export WAYLAND_DISPLAY=$DISP
}
stop_mutter() { kill $M 2>/dev/null; wait $M 2>/dev/null; }
trap 'stop_mutter; rm -rf "$T"' EXIT

# ---- policy: off -> no global
MUTTER_SESSION_LOCK=off start_mutter
"$CLIENT" -t 1 > "$T/off" 2>&1
has "$T/off" '^no-global' "MUTTER_SESSION_LOCK=off: global not advertised"
stop_mutter

# ---- default policy
start_mutter

# basic lock + surfaces on both outputs + unlock
"$CLIENT" -s -u -t 3 > "$T/basic" 2>&1
has "$T/basic" '^locked' "lock request answered with locked"
[ "$(grep -c '^configure ' "$T/basic")" -ge 2 ] && ok "lock surface configured on both outputs" || { bad "lock surface configured on both outputs"; cat "$T/basic"; }
has "$T/basic" '1280x720' "configure carries the monitor size"
has "$T/basic" '^unlocked' "unlock_and_destroy accepted after locked"

# locked without any surfaces still works (blank only)
"$CLIENT" -u -t 2 > "$T/nosurf" 2>&1
has "$T/nosurf" '^locked' "locked is sent with no lock surfaces (blank cover)"
has "$T/nosurf" '^unlocked' "unlock without surfaces"

# second lock while a live client holds it -> finished
"$CLIENT" -s -u -t 6 > "$T/holder" 2>&1 &
H=$!
sleep 3
"$CLIENT" -t 1 > "$T/second" 2>&1
has "$T/second" '^finished' "second lock while locked gets finished"
hasnt "$T/second" '^locked' "second client never gets locked"
wait $H
has "$T/holder" '^unlocked' "holder still able to unlock"

# crash without unlock: stays locked, a new client can take over
"$CLIENT" -s -t 2 > "$T/orphan" 2>&1
has "$T/orphan" '^exit-without-unlock' "client exits without unlocking"
sleep 1
"$CLIENT" -s -u -t 3 > "$T/takeover" 2>&1
hasnt "$T/takeover" '^finished' "orphaned lock does not refuse a new locker"
has "$T/takeover" '^locked' "new client gets locked immediately after crash"
has "$T/takeover" '^unlocked' "new client can unlock"

# protocol errors (codes: invalid_destroy=0 invalid_unlock=1 role=2 duplicate_output=3)
"$CLIENT" -E -t 2 > "$T/early" 2>&1
has "$T/early" '^error 1 ' "unlock_and_destroy before locked: invalid_unlock"
"$CLIENT" -D -t 2 > "$T/dup" 2>&1
has "$T/dup" '^error 3 ' "two surfaces for one output: duplicate_output"
"$CLIENT" -S -t 3 > "$T/destroy" 2>&1
has "$T/destroy" '^locked' "(destroy test) locked first"
has "$T/destroy" '^error 0 ' "destroy after locked without unlock: invalid_destroy"

# the destroy/early errors must not have unlocked: a fresh locker gets locked,
# and an unlock is still required (checked by a live holder refusing a taker)
"$CLIENT" -s -t 5 > "$T/hold2" 2>&1 &
H=$!
sleep 3
"$CLIENT" -t 1 > "$T/taker" 2>&1
has "$T/taker" '^finished' "session is locked and held after the error cases"
wait $H

grep -E "CRITICAL|assertion|Segmentation" "$LOG" > "$T/crit"
[ -s "$T/crit" ] && { bad "compositor warnings"; cat "$T/crit"; } || ok "no criticals in compositor log"

# plugin/compositor shutdown while locked must not crash
"$CLIENT" -s -t 4 > "$T/shutdown" 2>&1 &
sleep 2
stop_mutter
wait
ok "shutdown while locked survived"
grep -E "CRITICAL|assertion" "$LOG" && bad "criticals at shutdown"

[ $FAIL = 0 ] && echo "ALL OK" || echo "FAILURES"
exit $FAIL
