#!/bin/sh
# Headless check of stacks (agents/STACKS.md): after every step each stack
# must have exactly one visible tab, and the other tabs must be "(tab)".
#
# Usage: agents/test-layout-stacks.sh

set -u
cd "$(dirname "$0")/.."
B="$PWD/build"
LOG=/tmp/stacks-test.log
CFG="$(mktemp -d)"
mkdir -p "$CFG/mutterland"
cat > "$CFG/mutterland/config.json" <<JSON
{ "layout": { "enabled": true, "workspaces": 4, "default": "tiling", "gap": 8, "outer_gap": 8 } }
JSON
export XDG_CONFIG_HOME="$CFG"
export MUTTER_DEBUG_DISABLE_ANIMATIONS=1
# dump numbers: 1 tiled, 2 stacked (T2+T3, the parent split), 3 next tab,
# 4 after ws round trip, 5 floating, 6 back to tiling, 7 dissolved
export MUTTER_LAYOUT_SCRIPT="6000:layoutDump;6500:toggleStack;7500:layoutDump;8000:focusTab next;9000:layoutDump;9500:workspace 2;10500:workspace 1;11500:layoutDump;12000:layoutSet floating;13000:layoutDump;13500:layoutSet tiling;14500:layoutDump;15000:toggleStack;16000:layoutDump"

dbus-run-session -- sh -c '
  B="$1"; LOG="$2"
  "$B/src/mutter" --headless --wayland --virtual-monitor 1280x720 \
    --wayland-display=stacks-test-0 \
    --mutter-plugin="$B/src/compositor/mutterland/libmutterland.so" >"$LOG" 2>&1 &
  M=$!
  sleep 3
  export WAYLAND_DISPLAY=stacks-test-0
  foot -T T1 sleep 60 >/dev/null 2>&1 & P1=$!
  sleep 0.7
  foot -T T2 sleep 60 >/dev/null 2>&1 & P2=$!
  sleep 0.7
  foot -T T3 sleep 60 >/dev/null 2>&1 & P3=$!
  sleep 15
  kill $P1 $P2 $P3 $M 2>/dev/null
  wait 2>/dev/null
' sh "$B" "$LOG" >/dev/null 2>&1
rm -rf "$CFG"

grep 'LAYOUT mon0 ws1\*' "$LOG" | sed 's/^[^ ]* [0-9:.]*: //' > /tmp/stacks.dump
cat /tmp/stacks.dump
fails=0
n=$(wc -l < /tmp/stacks.dump)
[ "$n" -eq 7 ] && echo "ok   $n dumps" || { echo "FAIL only $n dumps"; fails=1; }

check() { # $1 = dump index, $2 = expected visible tiled windows, $3 = expected tabs
  line=$(sed -n "${1}p" /tmp/stacks.dump)
  tabs=$(printf '%s' "$line" | grep -o '(tab)' | wc -l)
  [ "$tabs" -eq "$3" ] && echo "ok   dump $1: $3 hidden tab(s)" || { echo "FAIL dump $1: expected $3 tabs, got $tabs"; fails=1; }
}
check 1 3 0
check 2 2 1
check 3 2 1
check 4 2 1
check 5 3 0
check 6 2 1
check 7 3 0

if grep -qE "CRITICAL" "$LOG"; then echo "FAIL CRITICAL in log"; grep CRITICAL "$LOG" | head -3; fails=1; else echo "ok   no CRITICAL"; fi
exit $fails
