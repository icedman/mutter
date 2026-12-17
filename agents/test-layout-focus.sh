#!/bin/sh
# Headless smoke test for the layout system (agents/LAYOUT.md).
#
# Starts the *uninstalled* build headless with two virtual monitors, a
# throw-away XDG config (layout enabled, wrap on) and a scripted command
# sequence (MUTTER_LAYOUT_SCRIPT), opens foot windows, and prints the
# "LAYOUT ..." model dumps from the log.
#
# Usage: agents/test-layout.sh [logfile]      (default /tmp/layout-test.log)

set -u
cd "$(dirname "$0")/.."
B="$PWD/build"
LOG="${1:-/tmp/layout-test.log}"
CFG="$(mktemp -d)"
mkdir -p "$CFG/mutterland"
cat > "$CFG/mutterland/config.json" <<JSON
{ "layout": { "enabled": true, "workspaces": 4, "wrap_workspaces": true, "default": "tiling", "gap": 8, "outer_gap": 8 } }
JSON

export XDG_CONFIG_HOME="$CFG"
export MUTTER_DEBUG_DISABLE_ANIMATIONS="${MUTTER_DEBUG_DISABLE_ANIMATIONS:-0}"
export MUTTER_LAYOUT_SCRIPT="${MUTTER_LAYOUT_SCRIPT:-7000:layoutDump;7500:focusWindowLeft;8000:layoutDump;8500:focusWindowLeft;9000:layoutDump;9500:focusWindowRight;10000:layoutDump;10500:focusWindowRight;11000:focusWindowRight;11500:layoutDump;12000:setOption wrap_workspaces off;12500:workspace 1;13000:focusWindowLeft;13500:focusWindowLeft;14000:layoutDump}"

dbus-run-session -- sh -c '
  B="$1"; LOG="$2"
  "$B/src/mutter" --headless --wayland \
    --virtual-monitor 1280x720 --virtual-monitor 1280x720 \
    --wayland-display=layout-test-0 \
    --mutter-plugin="$B/src/compositor/mutterland/libmutterland.so" >"$LOG" 2>&1 &
  M=$!
  sleep 3
  export WAYLAND_DISPLAY=layout-test-0
  foot -T A1 sleep 60 >/dev/null 2>&1 & P1=$!
  sleep 1
  foot -T A2 sleep 60 >/dev/null 2>&1 & P2=$!
  foot -T A3 sleep 60 >/dev/null 2>&1 & P3=$!
  sleep 15
  kill $P1 $P2 $P3 $M 2>/dev/null
  wait 2>/dev/null
' sh "$B" "$LOG" >/dev/null 2>&1

rm -rf "$CFG"
grep -E "LAYOUT|Layout:|CRITICAL|WARNING|assert" "$LOG" | sed 's/^[^ ]* [0-9:.]*: //'
