#!/bin/sh
# Headless test for config reload (agents/CONFIG.md "Reloading").
#
# Starts the layout with gap 8, then rewrites the config and calls the
# D-Bus ReloadConfig method:
#   1. valid file (gap 40, one rule)  -> gap changes at once, rule counted
#   2. invalid JSON                   -> nothing changes
#   3. "rules" not an array           -> rejected, nothing changes
#   4. valid file again (gap 8)       -> applied
# Keybindings are reloaded the same way; their effect is checked from the log
# (no key can be pressed headless).
#
# Usage: agents/test-config-reload.sh [logfile]
# Exit status is non-zero if a check fails.

set -u
cd "$(dirname "$0")/.."
[ -n "${CR_IN_SESSION:-}" ] || exec env CR_IN_SESSION=1 dbus-run-session -- "$0" "$@"
B="$PWD/build"
LOG="${1:-/tmp/config-reload.log}"
T="$(mktemp -d)"
mkdir -p "$T/cfg/mutterland"
CFG="$T/cfg/mutterland/config.json"
N=org.mutterland.Compositor
P=/org/mutterland/Compositor
I=org.mutterland.Compositor1

write() { printf '%s\n' "$1" > "$CFG"; }
write '{ "layout": { "enabled": true, "workspaces": 3, "default": "tiling", "gap": 8, "outer_gap": 8 }, "bindings": [ {"keys":"<Super>1","dispatch":"workspace 1"} ] }'

export XDG_CONFIG_HOME="$T/cfg"
export MUTTER_DEBUG_DISABLE_ANIMATIONS=1
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
DISP=cfg-reload-0
FAIL=0
ok()  { echo "ok   $1"; }
bad() { echo "FAIL $1"; FAIL=1; }
reload() { gdbus call --session -d $N -o $P -m $I.ReloadConfig >/dev/null 2>&1; }

# Timed dumps (ms after the layout starts): the config is rewritten and
# reloaded between them from this shell.
export MUTTER_LAYOUT_SCRIPT="7000:layoutDump;10000:layoutDump;13000:layoutDump;16000:layoutDump;19000:layoutDump"

"$B/src/mutter" --headless --wayland --virtual-monitor 1280x720 \
  --wayland-display=$DISP \
  --mutter-plugin="$B/src/compositor/mutterland/libmutterland.so" >"$LOG" 2>&1 &
M=$!
gdbus wait --session --timeout 15 $N || { echo "NO BUS NAME"; kill $M; exit 1; }
sleep 1
export WAYLAND_DISPLAY=$DISP

foot -T R1 sleep 60 >/dev/null 2>&1 & P1=$!
sleep 1.5
foot -T R2 sleep 60 >/dev/null 2>&1 & P2=$!

sleep 6.5   # past the first dump
write '{ "layout": { "enabled": true, "workspaces": 3, "default": "tiling", "gap": 40, "outer_gap": 40 }, "bindings": [ {"keys":"<Super>1","dispatch":"workspace 1"}, {"keys":"<Super>2","dispatch":"workspace 2"} ], "rules": [ {"match":{"app_id":"foot"},"floating":true} ] }'
reload
sleep 3
write '{ "layout": { "gap": 99, '
reload
sleep 3
write '{ "layout": { "enabled": true, "gap": 99, "outer_gap": 99 }, "bindings": [ {"keys":"<Super>1","dispatch":"noSuchCommand"} ], "rules": "oops" }'
reload
sleep 3
write '{ "layout": { "enabled": true, "workspaces": 3, "default": "tiling", "gap": 8, "outer_gap": 8 }, "bindings": [ {"keys":"<Super>1","dispatch":"workspace 1"} ] }'
reload
sleep 3.5

DUMPS="$T/dumps"
grep "LAYOUT mon0 ws1\*" "$LOG" > "$DUMPS"
d() { sed -n "$1p" "$DUMPS" | sed "s/^.*LAYOUT/LAYOUT/"; }
[ "$(wc -l < "$DUMPS")" = 5 ] && ok "five dumps" || { bad "five dumps"; cat "$DUMPS"; }
d 1 | grep -q "R1{8,8 "   && ok "initial outer gap 8" || { bad "initial outer gap 8"; d 1; }
d 2 | grep -q "R1{40,40 " && ok "valid reload applies the new outer gap" || { bad "valid reload applies the new outer gap"; d 2; }
grep -q "config reloaded (1 rules)" "$LOG" && ok "reload logged with rule count" || bad "reload logged with rule count"
[ "$(d 3)" = "$(d 2)" ] && ok "invalid JSON: nothing changes" || { bad "invalid JSON: nothing changes"; d 3; }
[ "$(d 4)" = "$(d 2)" ] && ok "rules not an array: rejected, nothing changes" || { bad "rules not an array: rejected, nothing changes"; d 4; }
grep -q "config reload rejected" "$LOG" && ok "rejection logged" || bad "rejection logged"
grep -q "config reload skipped" "$LOG" && ok "skip logged" || bad "skip logged"
d 5 | grep -q "R1{8,8 "   && ok "valid reload back to gap 8" || { bad "valid reload back to gap 8"; d 5; }
grep -q "Keybindings: reloaded (2 of 2" "$LOG" && ok "bindings replaced (2 active)" || bad "bindings replaced (2 active)"
grep -q "Keybindings: reload rejected" "$LOG" && ok "bad binding: bindings reload rejected" || bad "bad binding: bindings reload rejected"
grep -q "Keybindings: reloaded (1 of 1" "$LOG" && ok "bindings back to 1" || bad "bindings back to 1"
grep -q "config reloaded (0 rules)" "$LOG" && ok "rules replaced (0 now)" || bad "rules replaced (0 now)"

kill $P1 $P2 $M 2>/dev/null; wait 2>/dev/null
grep -q "CRITICAL" "$LOG" && bad "no CRITICAL in log" || ok "no CRITICAL in log"
rm -rf "$T"
exit $FAIL
