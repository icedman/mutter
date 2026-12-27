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
MUTTER_LAYOUT_SCRIPT="7000:layoutDump;7100:focusWindowLeft;7100:focusWindowLeft;7100:focusWindowLeft;7300:layoutDump;7400:focusWindowRight;7600:layoutDump;7700:workspaceNext;7900:workspacePrevious;8100:layoutDump;8200:layoutSet tiling;8500:layoutDump;8600:layoutSet scrolling;8800:layoutDump;8900:focusColumnLast;9100:layoutDump;9200:focusColumnFirst;9400:layoutDump;9500:consumeOrExpelWindowRight;9700:layoutDump;9800:consumeOrExpelWindowLeft;10000:layoutDump;10100:moveColumnToLast;10300:layoutDump;10400:moveColumnToFirst;10600:layoutDump;10700:maximizeColumn;10900:layoutDump;11000:maximizeColumn;11200:layoutDump;11300:setColumnWidth -0.25;11500:layoutDump;11600:expandColumn;11800:layoutDump;11900:setColumnWidth -0.25;12100:layoutDump;12200:centerVisibleColumns;12400:layoutDump;12500:setColumnWidth 0.5;12700:layoutDump;12800:setColumnWidth previous;13000:layoutDump;13100:consumeIntoColumn;13300:layoutDump;13400:expelFromColumn;13600:layoutDump;13700:consumeIntoColumn;13900:layoutDump;14000:toggleStack;14200:layoutDump;14300:focusColumnFirst;14500:layoutDump;14600:consumeOrExpelWindowRight;14800:layoutDump;14900:consumeOrExpelWindowRight;15100:layoutDump" \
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
    foot -o resize-by-cells=no -T "$t" sleep 60 >/dev/null 2>&1 & PIDS="$PIDS $!"
    sleep 0.8
  done
  sleep 18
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

# The tree, and one window's x and width, in dump $1.
tree() { L "$1" | sed 's/.*tree=\(.*\): .*/\1/'; }
xw() { L "$1" | grep -o " $2[^{]*{[0-9-]*,[0-9]* [0-9]*x" | sed 's/.*{\([0-9-]*\),[0-9]* \([0-9]*\)x/\1 \2/'; }
expect "focusColumnLast"            "$(offs "$(L 7)")" "W1 W2 "
expect "focusColumnFirst"           "$(offs "$(L 8)")" "W3 W4 "
expect "consume-or-expel joins"     "$(tree 9)"  "(H (V W2 W1) W3 W4)"
expect "consume-or-expel leaves"    "$(tree 10)" "(H W1 W2 W3 W4)"
expect "moveColumnToLast"           "$(tree 11)" "(H W2 W3 W4 W1)"
expect "moveColumnToFirst"          "$(tree 12)" "(H W1 W2 W3 W4)"
expect "maximizeColumn"             "$(xw 13 W1)" "8 1264"
expect "maximizeColumn hides rest"  "$(offs "$(L 13)")" "W2 W3 W4 "
expect "maximizeColumn restores"    "$(xw 14 W1)" "8 628"
expect "setColumnWidth -0.25"       "$(xw 15 W1)" "8 310"
expect "expandColumn"               "$(xw 16 W1)" "8 628"
expect "centerVisibleColumns"       "$(xw 18 W1)" "167 310"
expect "setColumnWidth previous"    "$(xw 20 W1 | cut -d' ' -f2)" "416"
expect "consumeIntoColumn"          "$(tree 21)" "(H (V W1 W2) W3 W4)"
expect "expelFromColumn"            "$(tree 22)" "(H W2 W1 W3 W4)"
expect "toggleStack tabs the column"   "$(tree 24)" "(H W2 (S [W1] W3) W4)"
expect "join a tabbed column"         "$(tree 26)" "(H (S W1 [W2] W3) W4)"
expect "leave a tabbed column"        "$(tree 27)" "(H (S [W1] W3) W2 W4)"
expect "no window left hidden"        "$(L 27 | grep -c '(hidden)')" "0"
if grep -q "giving up\|CRITICAL" "$LOG"; then echo "FAIL: giving up / CRITICAL in log"; fails=1; fi
[ $fails = 0 ] && echo "PASS" || { echo "FAILED"; exit 1; }
