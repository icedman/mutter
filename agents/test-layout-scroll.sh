#!/bin/sh
# Headless check of the scrolling workspace mode (agents/SCROLLING.md).
# Four half-width columns on a 1280 px monitor: two are in view, the others
# are hidden; focus moves pan the view; layoutSet tiling shows all four.
#
# Usage: agents/test-layout-scroll.sh

set -u
cd "$(dirname "$0")/.."
B="$PWD/build"
fails=0
LOG=/tmp/scroll.log

CFG="$(mktemp -d)"
mkdir -p "$CFG/mutterland"
cat > "$CFG/mutterland/config.json" <<JSON
{ "layout": { "enabled": true, "workspaces": 2, "default": "scrolling", "gap": 8, "outer_gap": 8 } }
JSON
XDG_CONFIG_HOME="$CFG" MUTTER_DEBUG_DISABLE_ANIMATIONS=1 \
MUTTER_LAYOUT_SCRIPT="7000:layoutDump;7100:focusWindowLeft;7100:focusWindowLeft;7100:focusWindowLeft;7300:layoutDump;7400:focusWindowRight;7600:layoutDump;7700:workspaceNext;7900:workspacePrevious;8100:layoutDump;8200:layoutSet tiling;8500:layoutDump" \
dbus-run-session -- sh -c '
  B="$1"; LOG="$2"
  "$B/src/mutter" --headless --wayland --virtual-monitor 1280x720 \
    --wayland-display=sscroll-0 \
    --mutter-plugin="$B/src/compositor/mutterland/libmutterland.so" >"$LOG" 2>&1 &
  M=$!
  sleep 3
  export WAYLAND_DISPLAY=sscroll-0
  PIDS=""
  for t in W1 W2 W3 W4; do
    foot -T "$t" sleep 60 >/dev/null 2>&1 & PIDS="$PIDS $!"
    sleep 0.8
  done
  sleep 10
  kill $PIDS $M 2>/dev/null
  wait 2>/dev/null
' sh "$B" "$LOG" >/dev/null 2>&1
rm -rf "$CFG"

L() { grep 'LAYOUT mon0 ws1\*' "$LOG" | sed -n "$1p"; }
offs() { echo "$1" | grep -o '[A-Z0-9]*(off)' | sed 's/(off)//' | sort | tr '\n' ' '; }
expect() { if [ "$2" = "$3" ]; then echo "ok   $1: $2"; else echo "FAIL $1: got '$2', expected '$3'"; fails=1; fi; }

expect "new windows pan to the last column" "$(offs "$(L 1)")" "W1 W2 "
expect "focus left x3 shows the first two"  "$(offs "$(L 2)")" "W3 W4 "
expect "focus right inside the view keeps it" "$(offs "$(L 3)")" "W3 W4 "
expect "workspace round trip keeps the view" "$(offs "$(L 4)")" "W3 W4 "
expect "layoutSet tiling shows all four"    "$(offs "$(L 5)")" ""
expect "tiling mode"                        "$(L 5 | grep -c '\[tiling\]')" "1"
if grep -q "giving up\|CRITICAL" "$LOG"; then echo "FAIL: giving up / CRITICAL in log"; fails=1; fi
[ $fails = 0 ] && echo "PASS" || { echo "FAILED"; exit 1; }
