#!/bin/sh
# Run the *uninstalled* mutter build as a nested compositor with the devkit
# viewer window.
#
# Usage: agents/run-devkit.sh [wayland-display-name] [extra mutter args...]
#   e.g. agents/run-devkit.sh display-4
#   then from any terminal: WAYLAND_DISPLAY=display-4 swaybg -c '#336699'
#
# Why not just `mutter --devkit`:
#  1. Without a private D-Bus session, mutter can't own
#     org.gnome.Mutter.ScreenCast/RemoteDesktop (the running gnome-shell has
#     them), and the viewer is only launched once those exist -> it just hangs.
#  2. mutter launches the viewer from MUTTER_LIBEXECDIR
#     (/usr/local/libexec/mutter-devkit), which doesn't exist without
#     `meson install` (src/core/meta-mdk.c:36). So we start the built viewer
#     (build/mdk/mutter-devkit) ourselves; mutter's own attempt fails with a
#     harmless "Failed to launch devkit" warning.

set -e
cd "$(dirname "$0")/.."

WAYLAND_NAME="${1:-display-4}"
[ $# -gt 0 ] && shift

exec dbus-run-session -- sh -c '
  wayland_name="$1"; shift
  ./build/src/mutter --wayland --devkit \
    --wayland-display="$wayland_name" \
    --mutter-plugin="$PWD/build/src/compositor/plugins/libdefault.so" \
    "$@" &
  mutter_pid=$!

  # Wait until mutter exported its devkit D-Bus API, then attach the viewer.
  gdbus wait --session --timeout 30 org.gnome.Mutter.Devkit
  ./build/mdk/mutter-devkit

  # Viewer window closed -> stop the nested compositor.
  kill "$mutter_pid" 2>/dev/null || true
  wait "$mutter_pid" 2>/dev/null || true
' sh "$WAYLAND_NAME" "$@"
