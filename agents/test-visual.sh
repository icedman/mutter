#!/bin/sh
# Headless visual check of the window border (agents/XDG-DECORATION.md).
#
# Starts the uninstalled build headless with screencopy on, opens two foot
# windows, takes screenshots with grim and checks pixels: border colour for
# focused/unfocused, thickness, rounded-corner clipping, continuous edges,
# content not covered, and the focus swap when the front window closes.
# Needs grim, foot and python3 with PIL.
#
# Usage: agents/test-visual.sh [logfile]
# SCALE=1.5 is accepted but MUTTER_DEBUG_DUMMY_MONITOR_SCALES has no effect on
# --virtual-monitor (screenshot stays 1280x720), so fractional scale is a
# hardware check, see agents/VISUAL-CHECKS.md.
# Screenshots are left in /tmp/visual-check/ for looking at.

set -u
cd "$(dirname "$0")/.."
[ -n "${VIS_IN_SESSION:-}" ] || exec env VIS_IN_SESSION=1 dbus-run-session -- "$0" "$@"
B="$PWD/build"
LOG="${1:-/tmp/visual-check.log}"
OUT=/tmp/visual-check
SCALE="${SCALE:-1}"
THICK=8
RADIUS=24
T="$(mktemp -d)"
mkdir -p "$OUT" "$T/cfg/mutterland"
cat > "$T/cfg/mutterland/config.json" <<JSON
{ "protocols": {"screencopy": true},
  "border": {"thickness": $THICK, "radius": $RADIUS, "color": "#ff0000", "color_unfocused": "#0000ff"},
  "layout": {"enabled": true, "default": "floating"} }
JSON
export XDG_CONFIG_HOME="$T/cfg" MUTTER_DEBUG_DISABLE_ANIMATIONS=1
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
[ "$SCALE" != 1 ] && export MUTTER_DEBUG_DUMMY_MONITOR_SCALES="$SCALE"
DISP=visual-0

"$B/src/mutter" --headless --wayland --virtual-monitor 1280x720 \
  --wayland-display=$DISP \
  --mutter-plugin="$B/src/compositor/mutterland/libmutterland.so" >"$LOG" 2>&1 &
M=$!
i=0; while [ ! -S "$XDG_RUNTIME_DIR/$DISP" ] && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
sleep 1
export WAYLAND_DISPLAY=$DISP

foot -T V1 sleep 60 >/dev/null 2>&1 & P1=$!
sleep 2
foot -T V2 sleep 60 >/dev/null 2>&1 & P2=$!
sleep 2
grim "$OUT/focused.png" && cp "$OUT/focused.png" "$OUT/unfocused.png"
kill $P2; sleep 2
grim "$OUT/after.png"
kill $P1 $M 2>/dev/null; wait 2>/dev/null

python3 -I agents/tools/visual-check.py "$OUT/focused.png" "$OUT/unfocused.png" "$OUT/after.png" $THICK $RADIUS "$SCALE"
RC=$?
grep -q "CRITICAL" "$LOG" && { echo "FAIL no CRITICAL in log"; RC=1; } || echo "ok   no CRITICAL in log"
rm -rf "$T"
exit $RC
