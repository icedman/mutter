#!/bin/sh
# Headless check of focus and view after closing windows on a scrolling
# workspace (agents/SCROLLING.md). Half-width columns on a 1280 px monitor.
#
# Usage: agents/test-layout-scroll-close.sh

set -u
cd "$(dirname "$0")/.."
B="$PWD/build"
ANIM="${MUTTER_DEBUG_DISABLE_ANIMATIONS:-1}"
fails=0

expect() { if [ "$2" = "$3" ]; then echo "ok   $1: $2"; else echo "FAIL $1: got '$2', expected '$3'"; fails=1; fi; }

# run NAME SCRIPT: opens W1..W4, then runs SCRIPT; the log is in $LOG.
run() {
  LOG="/tmp/scroll-close-$1.log"
  CFG="$(mktemp -d)"
  mkdir -p "$CFG/mutterland"
  cat > "$CFG/mutterland/config.json" <<JSON
{ "layout": { "enabled": true, "workspaces": 2, "default": "scrolling", "gap": 8, "outer_gap": 8 } }
JSON
  XDG_CONFIG_HOME="$CFG" MUTTER_DEBUG_DISABLE_ANIMATIONS="$ANIM" \
  MUTTER_LAYOUT_SCRIPT="$2" \
  dbus-run-session -- sh -c '
    B="$1"; LOG="$2"
    "$B/src/mutter" --headless --wayland --virtual-monitor 1280x720 \
      --wayland-display=sclose-0 \
      --mutter-plugin="$B/src/compositor/mutterland/libmutterland.so" >"$LOG" 2>&1 &
    M=$!
    sleep 3
    export WAYLAND_DISPLAY=sclose-0
    PIDS=""
    for t in W1 W2 W3 W4; do
      foot -o resize-by-cells=no -T "$t" sleep 60 >/dev/null 2>&1 & PIDS="$PIDS $!"
      sleep 0.8
    done
    sleep 10
    kill $PIDS $M 2>/dev/null
    wait 2>/dev/null
  ' sh "$B" "$LOG" >/dev/null 2>&1
  rm -rf "$CFG"
  if grep -q "giving up\|CRITICAL" "$LOG"; then echo "FAIL $1: giving up / CRITICAL in log"; fails=1; fi
}

L()     { grep 'LAYOUT mon0 ws1\*' "$LOG" | sed -n "$1p"; }
offs()  { L "$1" | grep -o '[A-Z0-9]*(off)' | sed 's/(off)//' | sort | tr '\n' ' '; }
tree()  { L "$1" | sed 's/.*tree=\(.*\): .*/\1/'; }
focus() { grep 'LAYOUT focus=' "$LOG" | sed -n "$1p" | sed "s/.*focus='\([^']*\)'.*/\1/"; }

run open "7000:closeWindow;7600:layoutDump"
expect "open then close: focus returns"   "$(focus 1)" "W3"
expect "open then close: view returns"    "$(offs 1)"  "W1 "

run neighbour "7000:focusColumnFirst;7300:focusWindowRight;7600:closeWindow;8200:layoutDump"
expect "close goes to the right neighbour" "$(focus 1)" "W3"
expect "the view stays"                    "$(offs 1)"  "W4 "

run maximized "7000:focusColumnFirst;7300:maximizeColumn;7600:closeWindow;8200:layoutDump"
expect "closing a maximized column"       "$(focus 1)" "W2"

run shared "7000:focusColumnFirst;7300:consumeIntoColumn;7600:closeWindow;8200:layoutDump"
expect "a shared column keeps the focus"  "$(focus 1)" "W2"
expect "the column is left"               "$(tree 1)"  "(H W2 W3 W4)"

[ $fails = 0 ] && echo "PASS" || { echo "FAILED"; exit 1; }
