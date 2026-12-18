#!/bin/sh
# Headless check of spring animations (agents/ANIMATION.md).
#
# Runs the same scripted layout sequence twice with animations ON: once with
# animations.spring off, once on. Layout state is applied before any effect, so
# the final model dumps must be identical, and neither run may log a
# CRITICAL/WARNING. Motion itself can only be judged by eye (VISUAL-CHECKS.md);
# the pure curve is unit-tested in the layout-tests binary.
#
# Usage: agents/test-spring.sh

set -u
cd "$(dirname "$0")/.."
B="$PWD/build"
fails=0

run() { # $1 = spring enabled (true|false), $2 = log
  CFG="$(mktemp -d)"
  mkdir -p "$CFG/mutterland"
  cat > "$CFG/mutterland/config.json" <<JSON
{ "layout": { "enabled": true, "workspaces": 4, "default": "tiling", "gap": 8, "outer_gap": 8 },
  "animations": { "enabled": true, "spring": { "enabled": $1, "damping": 0.5, "duration": 400 } } }
JSON
  XDG_CONFIG_HOME="$CFG" MUTTER_DEBUG_DISABLE_ANIMATIONS=0 \
  MUTTER_LAYOUT_SCRIPT="7000:layoutDump;7500:layoutToggle;8500:workspace 2;10000:workspace 1;11500:layoutDump;12000:layoutToggle;13500:layoutDump" \
  dbus-run-session -- sh -c '
    B="$1"; LOG="$2"
    "$B/src/mutter" --headless --wayland --virtual-monitor 1280x720 \
      --wayland-display=spring-test-0 \
      --mutter-plugin="$B/src/compositor/mutterland/libmutterland.so" >"$LOG" 2>&1 &
    M=$!
    sleep 3
    export WAYLAND_DISPLAY=spring-test-0
    foot -T S1 sleep 60 >/dev/null 2>&1 & P1=$!
    sleep 1
    foot -T S2 sleep 60 >/dev/null 2>&1 & P2=$!
    sleep 1
    foot -T S3 sleep 60 >/dev/null 2>&1 & P3=$!
    sleep 15
    kill $P1 $P2 $P3 $M 2>/dev/null
    wait 2>/dev/null
  ' sh "$B" "$2" >/dev/null 2>&1
  rm -rf "$CFG"
}

dumps() { grep "LAYOUT" "$1" | sed 's/^[^ ]* [0-9:.]*: //'; }

run false /tmp/spring-off.log
run true /tmp/spring-on.log

dumps /tmp/spring-off.log > /tmp/spring-off.dump
dumps /tmp/spring-on.log > /tmp/spring-on.dump

[ -s /tmp/spring-on.dump ] && echo "ok   dumps produced ($(wc -l < /tmp/spring-on.dump) lines)" || { echo "FAIL no dumps"; fails=1; }
if cmp -s /tmp/spring-off.dump /tmp/spring-on.dump; then echo "ok   end state identical with spring on and off"; else echo "FAIL end state differs"; diff /tmp/spring-off.dump /tmp/spring-on.dump | head; fails=1; fi
for f in /tmp/spring-off.log /tmp/spring-on.log; do
  if grep -qE "CRITICAL|WARNING.*(layout_anim|Clutter)" "$f"; then echo "FAIL warnings in $f"; grep -E "CRITICAL|WARNING" "$f" | head -3; fails=1; else echo "ok   no CRITICAL in $f"; fi
done
exit $fails
