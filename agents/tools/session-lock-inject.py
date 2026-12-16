#!/usr/bin/python3 -I
"""Input injection for agents/test-session-lock.sh via org.gnome.Mutter.RemoteDesktop.

Reads commands from stdin (one per line) and applies them on the *session*
bus; the RemoteDesktop session lives as long as this process:
  key EVDEV_CODE     press+release
  combo MOD KEY      hold MOD, press+release KEY, release MOD
  button EVDEV_CODE  press+release (272 = BTN_LEFT)
  move DX DY         relative pointer motion
  scroll STEPS       discrete vertical scroll
  quit
"""
import sys
import gi
gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib

bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
NAME = "org.gnome.Mutter.RemoteDesktop"


def call(path, iface, method, args=None, reply="()"):
    return bus.call_sync(NAME, path, iface, method, args, GLib.VariantType(reply),
                         Gio.DBusCallFlags.NONE, -1, None)


path = call("/org/gnome/Mutter/RemoteDesktop", NAME, "CreateSession",
            None, "(o)").unpack()[0]
S = NAME + ".Session"
call(path, S, "Start")
print("ready", flush=True)

for line in sys.stdin:
    p = line.split()
    if not p:
        continue
    if p[0] == "key":
        for st in (True, False):
            call(path, S, "NotifyKeyboardKeycode", GLib.Variant("(ub)", (int(p[1]), st)))
    elif p[0] == "combo":
        k = lambda c, st: call(path, S, "NotifyKeyboardKeycode", GLib.Variant("(ub)", (int(c), st)))
        k(p[1], True); k(p[2], True); k(p[2], False); k(p[1], False)
    elif p[0] == "button":
        for st in (True, False):
            call(path, S, "NotifyPointerButton", GLib.Variant("(ib)", (int(p[1]), st)))
    elif p[0] == "move":
        call(path, S, "NotifyPointerMotionRelative",
             GLib.Variant("(dd)", (float(p[1]), float(p[2]))))
    elif p[0] == "scroll":
        call(path, S, "NotifyPointerAxisDiscrete", GLib.Variant("(ui)", (0, int(p[1]))))
    elif p[0] == "quit":
        break
    print("done " + line.strip(), flush=True)
