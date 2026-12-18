#!/bin/sh
# Headless test for wlr-output-power-management-unstable-v1 (agents/DMS.md).
#
# Mutter has one global power-save mode, so with two outputs the mode only
# turns off once both outputs were asked to be off.
#
# Usage: agents/test-output-power.sh [logfile]
# Exit status is non-zero if a check fails.

set -u
cd "$(dirname "$0")/.."
[ -n "${OP_IN_SESSION:-}" ] || exec env OP_IN_SESSION=1 dbus-run-session -- "$0" "$@"
B="$PWD/build"
LOG="${1:-/tmp/output-power.log}"
T="$(mktemp -d)"
S="$B/src"
CLIENT="$T/client"

cc -Wall -I"$S" -o "$CLIENT" agents/tools/output-power-client.c \
  "$S/wlr-output-power-management-unstable-v1-protocol.c" \
  $(pkg-config --cflags --libs wayland-client) || { echo "client build failed"; exit 1; }

mkdir -p "$T/cfg/mutterland"
echo '{}' > "$T/cfg/mutterland/config.json"
export XDG_CONFIG_HOME="$T/cfg"
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
DISP=output-power-0
FAIL=0
ok()  { echo "ok   $1"; }
bad() { echo "FAIL $1"; FAIL=1; }
check() { # description expected-output command...
  d="$1"; want="$2"; shift 2
  got="$("$@" 2>&1)"
  [ "$got" = "$want" ] && ok "$d" || { bad "$d"; echo "  want: $(echo "$want" | tr '\n' '|')"; echo "  got:  $(echo "$got" | tr '\n' '|')"; }
}

"$B/src/mutter" --headless --wayland \
  --virtual-monitor 1280x720 --virtual-monitor 1280x720 \
  --wayland-display=$DISP \
  --mutter-plugin="$B/src/compositor/mutterland/libmutterland.so" >"$LOG" 2>&1 &
M=$!
i=0; while [ ! -S "$XDG_RUNTIME_DIR/$DISP" ] && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
sleep 1
export WAYLAND_DISPLAY=$DISP

ON="$(printf 'output 0 mode on\noutput 1 mode on')"
OFF="$(printf 'output 0 mode off\noutput 1 mode off')"

check "initially on" "$ON" "$CLIENT" query
check "one output off: global stays on" "$ON" "$CLIENT" off 0
check "second output off too: all off (one-shot controls persist)" "$OFF" "$CLIENT" off 1
check "state survives control destruction" "$OFF" "$CLIENT" query
check "one output on: wakes" "$ON" "$CLIENT" on 0
check "all off again" "$OFF" "$CLIENT" off all
check "all on" "$ON" "$CLIENT" on all

kill $M 2>/dev/null; wait 2>/dev/null
grep -q "CRITICAL" "$LOG" && bad "no CRITICAL in log" || ok "no CRITICAL in log"
rm -rf "$T"
exit $FAIL
