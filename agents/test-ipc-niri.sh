#!/bin/sh
# Headless test for the niri IPC transport and the i3 dpms/exit commands.
# Private session bus and runtime dir; never touches the real session.
# Usage: agents/test-ipc-niri.sh [layout|nolayout] [logfile]
# Needs foot and niri (only its `msg` client).
set -u
cd "$(dirname "$0")/.."
B="$PWD/build"
MODE="${1:-layout}"
LOG="${2:-/tmp/ipc-niri-test.log}"
CFG="$(mktemp -d)"
mkdir -p "$CFG/mutterland"
if [ "$MODE" = layout ]; then
  echo '{ "layout": { "enabled": true, "workspaces": 4, "default": "tiling" }, "ipc": { "dbus": false, "i3": true, "niri": true } }' > "$CFG/mutterland/config.json"
  export MUTTER_DEBUG_DISABLE_ANIMATIONS=1
else
  echo '{ "ipc": { "dbus": false, "i3": true, "niri": true } }' > "$CFG/mutterland/config.json"
fi
export XDG_CONFIG_HOME="$CFG" MUTTER_IPC_I3_SOCKET="$CFG/i3.sock" MUTTER_IPC_NIRI_SOCKET="$CFG/niri.sock"
export MODE
export G_MESSAGES_DEBUG=all
dbus-run-session -- sh -c '
  "$1/src/mutter" --headless --wayland --virtual-monitor 1280x720 --virtual-monitor 1280x720 \
    --wayland-display=ipc-niri-0 \
    --mutter-plugin="$1/src/compositor/mutterland/libmutterland.so" >"$2" 2>&1 &
  M=$!
  i=0; while [ ! -S "$MUTTER_IPC_NIRI_SOCKET" ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i+1)); done
  sleep 1
  timeout 60 python3 -I agents/tools/ipc-niri-test.py "$MUTTER_IPC_NIRI_SOCKET" "$MUTTER_IPC_I3_SOCKET" ipc-niri-0 "$MODE"
  RC=$?
  kill $M; wait $M 2>/dev/null
  grep -E "CRITICAL|assertion" "$2" && RC=1
  exit $RC
' sh "$B" "$LOG"
RC=$?
rm -rf "$CFG"
exit $RC
