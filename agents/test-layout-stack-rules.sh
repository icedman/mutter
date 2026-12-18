#!/bin/sh
# Headless check of the "stack" rule and layout.stack_new_windows
# (agents/STACKS.md).
#
# Run 1: rule {match title ^R, stack "g"}: R1 R2 R3 share one stack, X stays
#        a tile of its own.
# Run 2: stack_new_windows: every new window joins the focused window's stack.
#
# Usage: agents/test-layout-stack-rules.sh

set -u
cd "$(dirname "$0")/.."
B="$PWD/build"
fails=0

run() { # $1 = layout json extra, $2 = rules json, $3 = log, $4.. = titles
  EXTRA="$1"; RULES="$2"; LOG="$3"; shift 3
  CFG="$(mktemp -d)"
  mkdir -p "$CFG/mutterland"
  cat > "$CFG/mutterland/config.json" <<JSON
{ "layout": { "enabled": true, "workspaces": 2, "default": "tiling", "gap": 8, "outer_gap": 8 $EXTRA },
  "rules": $RULES }
JSON
  XDG_CONFIG_HOME="$CFG" MUTTER_DEBUG_DISABLE_ANIMATIONS=1 \
  MUTTER_LAYOUT_SCRIPT="9000:layoutDump" \
  dbus-run-session -- sh -c '
    B="$1"; LOG="$2"; shift 2
    "$B/src/mutter" --headless --wayland --virtual-monitor 1280x720 \
      --wayland-display=srules-0 \
      --mutter-plugin="$B/src/compositor/mutterland/libmutterland.so" >"$LOG" 2>&1 &
    M=$!
    sleep 3
    export WAYLAND_DISPLAY=srules-0
    PIDS=""
    for t in "$@"; do
      foot -T "$t" sleep 60 >/dev/null 2>&1 & PIDS="$PIDS $!"
      sleep 0.8
    done
    sleep 8
    kill $PIDS $M 2>/dev/null
    wait 2>/dev/null
  ' sh "$B" "$LOG" "$@" >/dev/null 2>&1
  rm -rf "$CFG"
}

tree() { grep 'LAYOUT mon0 ws1\*' "$1" | tail -1 | sed -n 's/.*tree=\(.*\): .*/\1/p'; }
expect() { # $1 = name, $2 = actual, $3 = expected
  if [ "$2" = "$3" ]; then echo "ok   $1: $2"; else echo "FAIL $1: got '$2', expected '$3'"; fails=1; fi
}

run "" '[{"match":{"title":"^R"},"stack":"g"}]' /tmp/srules1.log R1 X1 R2 R3
expect "stack rule" "$(tree /tmp/srules1.log)" "(H (S R1 R2 [R3]) X1)"

run ', "stack_new_windows": true' '[]' /tmp/srules2.log A1 A2 A3
expect "stack_new_windows" "$(tree /tmp/srules2.log)" "(S A1 A2 [A3])"

run "" '[]' /tmp/srules3.log A1 A2
expect "default unchanged" "$(tree /tmp/srules3.log)" "(H A1 A2)"

for f in /tmp/srules1.log /tmp/srules2.log /tmp/srules3.log; do
  if grep -q CRITICAL "$f"; then echo "FAIL CRITICAL in $f"; fails=1; else echo "ok   no CRITICAL in $f"; fi
done
exit $fails
