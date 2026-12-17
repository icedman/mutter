# MUTTERLAND

Mutterland is this branch of Mutter turned into a keyboard-driven, scrollable-tiling Wayland compositor (in the spirit of niri, dwl and COSMIC). It is built in-tree as a selectable Mutter plugin, so stock GNOME Shell sessions are unaffected. Configuration lives in `~/.config/mutterland/config.json` (template: [agents/mutterland.json](agents/mutterland.json)).

![Mutterland running DMS with tiled terminals](src/compositor/mutterland/screenshots/screenshot_2026-12-17_10-48-31.png)

**Works with DMS.** It is currently updated to run [DMS (DankMaterialShell)](agents/DMS.md) as its bar, dock, launcher, lock screen and notification shell. It provides the protocols DMS relies on: layer-shell, session lock, foreign-toplevel management, output management, gamma control, data control (clipboard history) and background blur.

Features:

- **Tiling layout**: tree-based tiling and floating windows, directional focus/move/swap/resize, per-monitor workspaces, and window rules ([LAYOUT.md](agents/LAYOUT.md), [STACKS.md](agents/STACKS.md))
- **Keybindings and commands**: config-driven bindings with variables, plus an `exec` command ([CONFIG.md](agents/CONFIG.md))
- **Touchpad gestures**: 4-finger workspace swipe
- **Animations and borders**: window map and workspace-switch animations, and a shader-drawn window border ([ANIMATION.md](agents/ANIMATION.md), [XDG-DECORATION.md](agents/XDG-DECORATION.md))
- **Layer-shell**: native `zwlr_layer_shell_v1` for bars, docks and wallpapers ([LAYER_SHELL.md](agents/LAYER_SHELL.md))
- **Session lock and idle**: `ext_session_lock_v1`, logind lock integration ([SESSION-LOCK.md](agents/SESSION-LOCK.md))
- **IPC**: `org.mutterland.Compositor` on D-Bus, an optional JSON socket, an i3/sway-compatible socket, and wlr/ext toplevel and workspace protocols for stock bars ([IPC.md](agents/IPC.md))
- **Optional protocols**: output management, gamma, background effect and data control, each toggled in the config
- **Autostart and environment**: launch programs such as `dms run` at session start

See [agents/MUTTERLAND.md](agents/MUTTERLAND.md) for the Mutterland readme (build, install, run, documentation index) and [agents/DMS.md](agents/DMS.md) for DMS compatibility notes.

# Mutter

Mutter is a Wayland display server.

Mutter runs on top of KMS and libinput. It
implements the compositor side of the Wayland core protocol as well as various
protocol extensions. It also has functionality related to running X11
applications using Xwayland.

It contains functionality related to, among other things, window management,
window compositing, focus tracking, workspace management, keybindings and
monitor configuration.

Internally it uses a fork of Cogl, a hardware acceleration abstraction library
used to simplify usage of OpenGL pipelines, as well as a fork of Clutter, a
scene graph and user interface toolkit.

Mutter is used by, for example, GNOME Shell, the GNOME core user interface, and
by  Gala, elementary OS's window manager. It can also be run standalone, using
the  command "mutter", but just running plain mutter is only intended for
debugging purposes.

## Contributing

To contribute, open merge requests at https://gitlab.gnome.org/GNOME/mutter.

It can be useful to first look at the
[GNOME Handbook](https://handbook.gnome.org/development.html) and the
documentation and API references below first.

## Documentation

- [Coding style and conventions](doc/coding-style.md)
- [Git conventions](doc/git-conventions.md)
- [Code overview](doc/code-overview.md)
- [Building and Running](doc/building-and-running.md)
- [Debugging](doc/debugging.md)
- [Monitor configuration](doc/monitor-configuration.md)
- [Multi-GPU](doc/multi-gpu.md)

## API Reference

- Meta: <https://mutter.gnome.org/meta/>
- Clutter: <https://mutter.gnome.org/clutter/>
- Cogl: <https://mutter.gnome.org/cogl/>
- Mtk: <https://mutter.gnome.org/mtk/>

## Meetings

There are [recurring meetings](https://hedgedoc.gnome.org/s/ymP_L5MUs) to
discuss development of GNOME Shell, mutter and related components.

## License

Mutter is distributed under the terms of the GNU General Public License,
version 2 or later. See the [COPYING][license] file for detalis.

[bug-tracker]: https://gitlab.gnome.org/GNOME/mutter/issues
[license]: COPYING
