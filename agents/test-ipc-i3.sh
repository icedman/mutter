#!/bin/sh
# Headless test for the i3/sway IPC transport (agents/IPC.md §14).
# Private session bus and runtime dir; never touches the real session.
# Usage: agents/test-ipc-i3.sh [layout|nolayout] [logfile]
# nolayout keeps animations on (stock default.c CRITICAL otherwise).
set -u
cd "$(dirname "$0")/.."
B="$PWD/build"
MODE="${1:-layout}"
LOG="${2:-/tmp/ipc-i3-test.log}"
CFG="$(mktemp -d)"
mkdir -p "$CFG/mutterland"
if [ "$MODE" = layout ]; then
  echo '{ "layout": { "enabled": true, "workspaces": 4, "default": "tiling" }, "ipc": { "dbus": false, "i3": true } }' > "$CFG/mutterland/config.json"
  export MUTTER_DEBUG_DISABLE_ANIMATIONS=1
else
  echo '{ "ipc": { "dbus": false, "i3": true } }' > "$CFG/mutterland/config.json"
fi
export XDG_CONFIG_HOME="$CFG" MUTTER_IPC_I3_SOCKET="$CFG/i3.sock"
export G_MESSAGES_DEBUG=all
dbus-run-session -- sh -c '
  "$1/src/mutter" --headless --wayland --virtual-monitor 1280x720 --virtual-monitor 1280x720 \
    --wayland-display=ipc-i3-0 \
    --mutter-plugin="$1/src/compositor/mutterland/libmutterland.so" >"$2" 2>&1 &
  M=$!
  i=0; while [ ! -S "$MUTTER_IPC_I3_SOCKET" ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i+1)); done
  sleep 1
  timeout 60 python3 -I agents/tools/ipc-i3-test.py "$MUTTER_IPC_I3_SOCKET" ipc-i3-0
  RC=$?
  kill $M; wait $M 2>/dev/null
  grep -E "CRITICAL|assertion" "$2" && RC=1
  exit $RC
' sh "$B" "$LOG"
RC=$?
rm -rf "$CFG"
exit $RC
