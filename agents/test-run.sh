#!/bin/sh
# Run the *uninstalled* mutter build as a nested compositor with the devkit
# viewer window.
#
# Usage: agents/test-run.sh [wayland-display-name] [extra mutter args...]
#   e.g. agents/test-run.sh display-4
#   then from any terminal: WAYLAND_DISPLAY=display-4 gtk4-layer-demo
#
# Set TRACE=1 to log the viewer's input forwarding (mdk debug) and the nested
# Mutter's EIS/focus debug topics to $TRACE_LOG (default
# /tmp/mutter-devkit-trace.log).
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

set -eu
cd "$(dirname "$0")/.."

BUILD_DIR="$PWD/build"
MUTTER_BIN="$BUILD_DIR/src/mutter"
DEVKIT_BIN="$BUILD_DIR/mdk/mutter-devkit"
PLUGIN="$BUILD_DIR/src/compositor/mutterland/libmutterland.so"

if [ ! -x "$MUTTER_BIN" ] || [ ! -x "$DEVKIT_BIN" ] || [ ! -f "$PLUGIN" ]; then
  echo "Missing build artifacts. Run: meson compile -C build" >&2
  echo "Expected:" >&2
  echo "  $MUTTER_BIN" >&2
  echo "  $DEVKIT_BIN" >&2
  echo "  $PLUGIN" >&2
  exit 1
fi

WAYLAND_NAME="${1:-display-4}"
[ $# -gt 0 ] && shift

export GTK_A11Y=none
export NO_AT_BRIDGE=1
unset GDK_DEBUG

if [ "${TRACE:-0}" = 1 ]; then
  TRACE_LOG="${TRACE_LOG:-/tmp/mutter-devkit-trace.log}"
  export G_MESSAGES_DEBUG=mdk
  export MUTTER_DEBUG=eis,focus
  echo "Tracing input to $TRACE_LOG"
  exec > "$TRACE_LOG" 2>&1
fi

cat <<EOF
Starting nested Mutter devkit.

Run layer-shell clients from another terminal with:
  WAYLAND_DISPLAY=$WAYLAND_NAME <client-command>

Examples:
  WAYLAND_DISPLAY=$WAYLAND_NAME gtk4-layer-demo
  WAYLAND_DISPLAY=$WAYLAND_NAME gtk-layer-demo

Close the devkit viewer window to stop nested Mutter.
EOF

exec dbus-run-session -- sh -c '
  build_dir="$1"
  wayland_name="$2"
  plugin="$3"
  shift 3

  export GSETTINGS_BACKEND=memory
  export GTK_A11Y=none
  export NO_AT_BRIDGE=1
  unset GDK_DEBUG

  cleanup() {
    if [ "${mutter_pid:-}" ]; then
      kill "$mutter_pid" 2>/dev/null || true
      wait "$mutter_pid" 2>/dev/null || true
    fi
  }
  trap cleanup EXIT INT TERM

  "$build_dir/src/mutter" --wayland --devkit \
    --wayland-display="$wayland_name" \
    --mutter-plugin="$plugin" \
    "$@" &
  mutter_pid=$!

  if ! gdbus wait --session --timeout 30 org.gnome.Mutter.Devkit; then
    echo "Timed out waiting for org.gnome.Mutter.Devkit; nested Mutter may have failed to start" >&2
    exit 1
  fi

  "$build_dir/mdk/mutter-devkit"
' sh "$BUILD_DIR" "$WAYLAND_NAME" "$PLUGIN" "$@"
