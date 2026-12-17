#!/bin/sh
# Headless test for org.gnome.Shell.Introspect (agents/OBS.md).
#
# Starts the *uninstalled* build headless on a private session bus, opens two
# clients and checks GetWindows / access control / WindowsChanged, and that a
# returned window id resolves in org.gnome.Mutter.ScreenCast.RecordWindow
# (which is how the portal turns a picked window into a stream).
#
# Usage: agents/test-introspect.sh [logfile]
# Exit status is non-zero if a check fails.

set -u
cd "$(dirname "$0")/.."
B="$PWD/build"
LOG="${1:-/tmp/introspect-test.log}"
OUT=/tmp/introspect-test.out
: > "$OUT"
export MUTTER_DEBUG_DISABLE_ANIMATIONS=1

dbus-run-session -- sh -c '
  B="$1"; LOG="$2"; OUT="$3"
  N=org.gnome.Shell.Introspect; P=/org/gnome/Shell/Introspect; I=org.gnome.Shell.Introspect
  fail=0
  check() { if eval "$2"; then echo "PASS $1" >>"$OUT"; else echo "FAIL $1" >>"$OUT"; fail=1; fi; }
  "$B/src/mutter" --headless --wayland --virtual-monitor 1280x720 \
    --wayland-display=introspect-test-0 \
    --mutter-plugin="$B/src/compositor/mutterland/libmutterland.so" >"$LOG" 2>&1 &
  M=$!
  gdbus wait --session --timeout 15 $N || { echo "FAIL no bus name" >>"$OUT"; kill $M; exit 1; }
  gdbus monitor --session -d $N >"$OUT.monitor" 2>&1 &
  W=$!
  export WAYLAND_DISPLAY=introspect-test-0
  foot -T IntroA sleep 60 >/dev/null 2>&1 & P1=$!
  foot -T IntroB sleep 60 >/dev/null 2>&1 & P2=$!
  sleep 3

  # Not a portal backend -> denied.
  R=$(gdbus call --session -d $N -o $P -m $I.GetWindows 2>&1)
  echo "== GetWindows without access: $R" >>"$OUT"
  check "denied for non-portal caller" "echo \"\$R\" | grep -q -i \"permission denied\\|AccessDenied\""

  # Debug override for the rest.
  kill $M; wait $M 2>/dev/null; kill $P1 $P2 $W 2>/dev/null
  export MUTTERLAND_INTROSPECT_UNSAFE=1
  "$B/src/mutter" --headless --wayland --virtual-monitor 1280x720 \
    --wayland-display=introspect-test-1 \
    --mutter-plugin="$B/src/compositor/mutterland/libmutterland.so" >>"$LOG" 2>&1 &
  M=$!
  gdbus wait --session --timeout 15 $N || { echo "FAIL no bus name (2)" >>"$OUT"; kill $M; exit 1; }
  gdbus monitor --session -d $N >"$OUT.monitor" 2>&1 &
  W=$!
  export WAYLAND_DISPLAY=introspect-test-1
  sleep 1
  R0=$(gdbus call --session -d $N -o $P -m $I.GetWindows 2>&1)
  echo "== GetWindows (empty): $R0" >>"$OUT"
  check "empty before clients" "echo \"\$R0\" | grep -q \"{}\""
  foot -T IntroA sleep 60 >/dev/null 2>&1 & P1=$!
  sleep 2
  foot -T IntroB sleep 60 >/dev/null 2>&1 & P2=$!
  sleep 2
  R=$(gdbus call --session -d $N -o $P -m $I.GetWindows 2>&1)
  echo "== GetWindows: $R" >>"$OUT"
  check "lists IntroA" "echo \"\$R\" | grep -q \"IntroA\""
  check "lists IntroB" "echo \"\$R\" | grep -q \"IntroB\""
  check "has app-id" "echo \"\$R\" | grep -q \"app-id\""
  check "has width/height" "echo \"\$R\" | grep -q \"width\" && echo \"\$R\" | grep -q \"height\""
  A=$(gdbus call --session -d $N -o $P -m $I.GetRunningApplications 2>&1)
  echo "== GetRunningApplications: $A" >>"$OUT"
  check "running apps non-empty" "! echo \"\$A\" | grep -q \"{}\""
  V=$(gdbus call --session -d $N -o $P -m org.freedesktop.DBus.Properties.Get $I version 2>&1)
  echo "== version: $V" >>"$OUT"
  check "version 3" "echo \"\$V\" | grep -q \"uint32 3\""
  S=$(gdbus call --session -d $N -o $P -m org.freedesktop.DBus.Properties.Get $I ScreenSize 2>&1)
  echo "== ScreenSize: $S" >>"$OUT"
  check "screen size 1280x720" "echo \"\$S\" | grep -q \"1280, 720\""

  # A listed id must resolve in ScreenCast.RecordWindow.
  ID=$(echo "$R" | grep -o "{uint64 [0-9]*:" | head -1 | grep -o "[0-9]*:" | tr -d ":")
  echo "== first window id: $ID" >>"$OUT"
  # One connection: the session dies when its creator leaves the bus.
  RW=$(python3 -I - "$ID" 2>&1 <<PYEOF
import sys
from gi.repository import Gio, GLib
c = Gio.bus_get_sync(Gio.BusType.SESSION, None)
def call(path, iface, m, args, t):
    return c.call_sync("org.gnome.Mutter.ScreenCast", path, iface, m, args, GLib.VariantType(t), 0, 5000, None)
s = call("/org/gnome/Mutter/ScreenCast", "org.gnome.Mutter.ScreenCast", "CreateSession", GLib.Variant("(a{sv})", ({},)), "(o)").unpack()[0]
try:
    r = call(s, "org.gnome.Mutter.ScreenCast.Session", "RecordWindow",
             GLib.Variant("(a{sv})", ({"window-id": GLib.Variant("t", int(sys.argv[1]))},)), "(o)")
    print("Stream/ok", r.unpack()[0])
except Exception as e:
    print("ERR", e)
PYEOF
)
  check "RecordWindow accepts id" "echo \"\$RW\" | grep -q \"Stream/\""

  # WindowsChanged on open and on close.
  : > "$OUT.monitor"; foot -T IntroC sleep 60 >/dev/null 2>&1 & P3=$!
  sleep 2; kill $P3; sleep 2
  echo "== signals:" >>"$OUT"; cat "$OUT.monitor" >>"$OUT"
  check "WindowsChanged emitted" "grep -q WindowsChanged \"$OUT.monitor\""

  kill $P1 $P2 $W $M 2>/dev/null
  exit $fail
' sh "$B" "$LOG" "$OUT"
rc=$?
cat "$OUT"
exit $rc
