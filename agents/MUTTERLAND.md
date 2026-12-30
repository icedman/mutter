# Mutterland

Mutterland is a keyboard-driven, scrollable-tiling Wayland compositor built on Mutter (in the spirit of niri, dwl and COSMIC). It lives in this tree as a selectable Mutter plugin (`src/compositor/mutterland/`, built as its own `libmutterland.so`, separate from the stock `plugins/` directory), so stock GNOME Shell sessions are unaffected. It is designed to run [DMS (DankMaterialShell)](DMS.md) or [Noctalia](NOCTALIA.md) as its bar, dock, launcher, lock screen and notification shell.

**Status:** usable daily on the `mutterland` branch. Per-feature status is in the table below and at the top of each document.

## Features

| Area | What you get | Document |
|---|---|---|
| Tiling layout | Tree-based tiling and floating layouts per workspace, directional focus/move/swap/resize, workspace spill, per-monitor workspaces, window rules | [LAYOUT.md](LAYOUT.md) |
| Stacks (tabbed groups) | Implemented | [STACKS.md](STACKS.md) |
| Scrolling workspaces | Niri-style columns on a strip, view follows focus | [SCROLLING.md](SCROLLING.md) |
| Keybindings and commands | Config-driven bindings with variables, `exec` and layout commands | [CONFIG.md](CONFIG.md) |
| Gestures | Touchpad swipe workspace switching | [CONFIG.md](CONFIG.md#gestures) |
| Animations | Window map/move/resize and workspace-switch animations | [ANIMATION.md](ANIMATION.md) |
| Borders and decoration | Shader-drawn window border; `xdg-decoration` server policy | [XDG-DECORATION.md](XDG-DECORATION.md) |
| Layer-shell | Native `zwlr_layer_shell_v1` for bars, docks, wallpapers | [LAYER_SHELL.md](LAYER_SHELL.md) |
| Session lock and idle | `ext_session_lock_v1`, logind lock integration, `ext_idle_notify_v1` | [SESSION-LOCK.md](SESSION-LOCK.md) |
| IPC | `org.mutterland.Compositor` on D-Bus, JSON socket, i3/sway-compatible socket, wlr/ext toplevel and workspace protocols | [IPC.md](IPC.md) |
| Screenshots | `wlr-screencopy` (wl_shm) | [SCREENSHOT.md](SCREENSHOT.md) |
| Screen sharing and OBS | systemd user session, portal setup, `org.gnome.Shell.Introspect` | [OBS.md](OBS.md) |
| Other protocols | Output management, gamma control, data control, background blur; each toggled in the config | [CONFIG.md](CONFIG.md#protocols), [DMS.md](DMS.md) |
| Autostart and environment | Launch programs such as `dms run` at session start | [CONFIG.md](CONFIG.md#autostart--environment) |

## Requirements

Mutterland builds the whole Mutter tree, so it needs Mutter's build dependencies, plus a few runtime pieces for the session.

**Build:** `meson`, `ninja`, a C compiler, `pkg-config`, and Mutter's development libraries. On Fedora, `sudo dnf builddep mutter` installs nearly all of them (the Fedora list is verified; the others below are not). On Debian/Ubuntu try `sudo apt build-dep mutter`; on Arch the `mutter` package's makedepends. If `meson setup` reports a missing dependency, install that `-devel`/`-dev` package and rerun. The tree must match your installed GNOME major (see [VERSIONS.md](VERSIONS.md)): use branch `mutterland-gNN` for GNOME NN.

**Install:** `sudo` (or write access to the prefix), `systemctl`, and a display manager that reads `/usr/share/wayland-sessions`.

**Runtime for the session:** `systemd` user session, `xdg-desktop-portal`, `xdg-desktop-portal-gnome` (screen capture), `xdg-desktop-portal-gtk` (the default portal backend in `mutterland-portals.conf`), `pipewire` and `wireplumber`, `dbus-update-activation-environment` (from `dbus`) and `loginctl`.

**Other display managers and distros:** `mutterland.py` writes to `/usr/share/wayland-sessions`, `/etc/systemd/user` and `/usr/share/xdg-desktop-portal`. Override with `--session-dir`, `--unit-dir` and `--portals-dir` (for example `--unit-dir /usr/lib/systemd/user`). The install goes to `/usr/local` by default; GSettings schemas and typelibs are found only if `XDG_DATA_DIRS` lists `/usr/local/share` (the usual default; unchecked on non-Fedora distros). After installing units, run `systemctl --user daemon-reload`.

## Build and install

```sh
meson setup build            # first time; buildtype=debug is fine
meson compile -C build
```

The compositor is `build/src/mutter` and the plugin is `build/src/compositor/mutterland/libmutterland.so`.

To install and register a GDM session:

```sh
./mutterland.py                    # build + install to /usr/local + session entry
./mutterland.py --prefix /opt/ml   # other prefix
./mutterland.py --no-session       # skip the GDM session entry
./mutterland.py --uninstall        # remove the session entry and unit files
./mutterland.py --uninstall --purge # also remove everything meson installed (asks first; --yes skips)
```

It installs `libmutterland.so` next to the stock `libdefault.so` (which stays untouched), `bin/mutterland-session`, the user units `mutterland.service` and `mutterland-shutdown.target`, a portal drop-in and `mutterland-portals.conf` (templates in `data/mutterland/`), and the `mutterland.desktop` session. Pick **Mutterland** from the gear menu on the GDM login screen.

## Run

- **Nested, safe next to a running desktop:** `agents/test-run.sh [display-name]` starts the uninstalled build in a devkit viewer window inside its own D-Bus session. Run clients with `WAYLAND_DISPLAY=<display-name> <client>`.
- **Headless:** `mutter --wayland --headless --virtual-monitor 1280x720 --mutter-plugin build/src/compositor/mutterland/libmutterland.so` (this is what the test scripts use).
- **As a login session:** the GDM entry runs `mutterland.service` (a `Type=notify` systemd user unit bound to `graphical-session.target`), so `xdg-desktop-portal` works. Details in [OBS.md](OBS.md).
- **Plain mutter with the plugin:** `mutter --wayland --mutter-plugin <path>/libmutterland.so`. `agents/mutterland.desktop` is an example launcher for the uninstalled build; edit its paths.

## Configuration

`$XDG_CONFIG_HOME/mutterland/config.json` (usually `~/.config/mutterland/config.json`). Reference: [CONFIG.md](CONFIG.md). Ready-to-copy sample: [mutterland.json](mutterland.json).

## Documentation index

Each document starts with a status line and ends with an **Agent notes** section holding context for future work (design rationale, gotchas, what was and was not verified).

| Document | Kind | Content |
|---|---|---|
| [CONFIG.md](CONFIG.md) | Reference | Every config key, environment variable and command |
| [LAYOUT.md](LAYOUT.md) | Reference | Layout model, commands, focus and workspace behavior |
| [VISUAL-CHECKS.md](VISUAL-CHECKS.md) | Verification | Headless pixel checks and the hardware checklist |
| [ROADMAP.md](ROADMAP.md) | Plan | What exists, what is planned, proposed layout and visual work, compositor comparison |
| [STACKS.md](STACKS.md) | Implemented | Tabbed groups |
| [SCROLLING.md](SCROLLING.md) | Implemented (v1) | Scrolling workspace mode |
| [SCROLLING_NIRI.md](SCROLLING_NIRI.md) | Reference | How niri scrolls, and our gaps against it |
| [ANIMATION.md](ANIMATION.md) | Reference | Animation system and config |
| [XDG-DECORATION.md](XDG-DECORATION.md) | Reference | `xdg-decoration` and border decoration |
| [LAYER_SHELL.md](LAYER_SHELL.md) | Reference and compliance tracker | `wlr-layer-shell` v5 |
| [SESSION-LOCK.md](SESSION-LOCK.md) | Reference | `ext-session-lock-v1`, logind, idle |
| [IPC.md](IPC.md) | Reference | D-Bus, socket, i3 and Wayland-protocol IPC |
| [SCREENSHOT.md](SCREENSHOT.md) | Reference | `wlr-screencopy` and how DMS takes screenshots |
| [OBS.md](OBS.md) | Reference | Session setup, portals, screen capture |
| [DMS.md](DMS.md) | Reference | DMS compatibility and missing protocols |
| [NOCTALIA.md](NOCTALIA.md) | Reference | Noctalia setup, compatibility and known issues |
| [UPDATE_MUTTER.md](UPDATE_MUTTER.md) | Procedure | Merging upstream Mutter into this branch |
| [VERSIONS.md](VERSIONS.md) | Procedure | Branch model per GNOME version (`mutterland`, `mutterland-gNN`) |

## Test scripts

All are headless and run from the repository root against the uninstalled `build/` tree.

| Script | Covers |
|---|---|
| `agents/test-run.sh` | Nested devkit run (manual testing) |
| `agents/test-layout*.sh` | Layout: base, `-tiling`, `-focus`, `-ops`, `-rules`, `-monitors`, `-wsmove` ([LAYOUT.md](LAYOUT.md)) |
| `agents/test-ipc.sh`, `test-ipc-wayland.sh`, `test-ipc-i3.sh` | IPC D-Bus, Wayland protocol bridge, i3 socket ([IPC.md](IPC.md)) |
| `agents/test-layout-stacks.sh` | Stacks: one visible tab per stack through tab switch, workspace round trip, mode toggle, dissolve ([STACKS.md](STACKS.md)) |
| `agents/test-layout-scroll.sh` | Scrolling: view panning with focus, workspace round trip, switch to tiling ([SCROLLING.md](SCROLLING.md)) |
| `agents/test-layout-stack-rules.sh` | `stack` rule and `stack_new_windows` ([STACKS.md](STACKS.md)) |
| `agents/test-spring.sh` | Spring animations on vs off: identical final layout state, no warnings ([ANIMATION.md](ANIMATION.md)) |
| `agents/test-visual.sh` | Headless pixel checks of border colour, thickness, radius, focus swap via grim ([VISUAL-CHECKS.md](VISUAL-CHECKS.md)) |
| `agents/test-config-reload.sh` | Config reload: layout options, rules, bindings, all-or-nothing ([CONFIG.md](CONFIG.md#reloading)) |
| `agents/test-output-power.sh` | `wlr-output-power-management` (global DPMS mapping, one-shot controls) ([DMS.md](DMS.md)) |
| `agents/test-session-lock.sh` | `ext-session-lock-v1` ([SESSION-LOCK.md](SESSION-LOCK.md)) |
| `agents/test-introspect.sh` | `org.gnome.Shell.Introspect` ([OBS.md](OBS.md)) |

Helpers (C and Python clients the scripts build or run) are in `agents/tools/`. Layout unit tests are in `src/compositor/mutterland/tests/`.

## Source layout

Everything is in `src/compositor/mutterland/`; `default.c` is the plugin entry point. Mutter core only gains small, generic hooks where a plugin cannot do the job alone.

| Files | Role |
|---|---|
| `default.c`, `plugin-config.c`, `plugin-events.c`, `autostart.c` | Plugin lifecycle, config loading, event bus, autostart |
| `layout-manager.c`, `layout-tree.c`, `layout-focus.c`, `layout-anim.c`, `workspace-grab.h` | Layout engine ([LAYOUT.md](LAYOUT.md), [ANIMATION.md](ANIMATION.md)) |
| `commands.c`, `keybindings.c`, `gestures.c`, `window-behavior.c` | Input, commands, window behavior |
| `window-border.c`, `xdg-decoration.c`, `wallpaper.c`, `blur-effect.c`, `background-effect.c` | Visuals |
| `layer-shell.c` | `zwlr_layer_shell_v1` |
| `session-lock.c`, `session-lock-logind.c`, `idle-notify.c` | Lock and idle |
| `ipc-core.c`, `ipc-dbus.c`, `ipc-socket.c`, `ipc-i3.c`, `ipc-wayland-*.c` | IPC |
| `screencopy.c`, `introspect.c`, `output-management.c`, `output-power.c`, `gamma-control.c`, `data-control.c` | Screen capture and shell-support protocols |

## Agent notes

- **Branches and upstream.** Work lives on the `mutterland` branch and is merged, never rebased, with upstream `gnome-NN`. Follow [UPDATE_MUTTER.md](UPDATE_MUTTER.md); per-GNOME-version branches are in [VERSIONS.md](VERSIONS.md).
- **Where code goes.** New protocols and features go in the in-tree plugin. Add a generic hook to Mutter core only when the plugin cannot do it alone, and keep it useful beyond Mutterland.
- **Docs convention.** One document per feature: title, purpose, status, features, config keys (link to [CONFIG.md](CONFIG.md)), source files, tests, known gaps, then Agent notes. Update the document and the table above when a feature changes. Do not upgrade a "not run-tested" claim without evidence.
- **Naming.** The D-Bus name is `org.mutterland.Compositor`; the config directory is `~/.config/mutterland/`.
- **History.** An earlier out-of-tree prototype also called Mutterland existed. It is retired and this tree is Mutterland now. Nothing here depends on it.
