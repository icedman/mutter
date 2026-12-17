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
{ "layout": { "enabled": true, "workspaces": 4, "wrap_workspaces": true } }
JSON

export XDG_CONFIG_HOME="$CFG"
export MUTTER_DEBUG_DISABLE_ANIMATIONS="${MUTTER_DEBUG_DISABLE_ANIMATIONS:-0}"
export MUTTER_LAYOUT_SCRIPT="${MUTTER_LAYOUT_SCRIPT:-7000:layoutDump;8000:workspace 2;9000:layoutDump;12000:layoutDump;13000:workspace 1;14000:layoutDump;15000:workspacePrevious;16000:layoutDump;17000:workspaceNext;18000:moveWindowToWorkspace 3;19000:layoutDump;20000:workspace 3;21000:layoutDump;22000:workspace 1;23000:layoutDump}"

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
  sleep 7   # ws 2 is active here (see script): B1 must land on ws 2
  foot -T B1 sleep 60 >/dev/null 2>&1 & P3=$!
  sleep 17
  kill $P1 $P2 $P3 $M 2>/dev/null
  wait 2>/dev/null
' sh "$B" "$LOG" >/dev/null 2>&1

rm -rf "$CFG"
grep -E "LAYOUT|Layout:|CRITICAL|WARNING|assert" "$LOG" | sed 's/^[^ ]* [0-9:.]*: //'
