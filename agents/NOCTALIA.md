# Noctalia on Mutterland

What [Noctalia](https://github.com/noctalia-dev/noctalia-shell) needs from the compositor, how to run it here, and known issues. Noctalia is a Quickshell UI (`qs`) providing the bar, dock, launcher, lock screen and notifications. It is an alternative to [DMS](DMS.md).

**Status:** Noctalia 3.7.5 on Quickshell 0.3.2 runs on this compositor with `ipc.niri` on. Verified headless (2026-12-30): bar, workspaces, window title, dock, launcher, control center, notifications, wallpaper, clipboard history and locking. Bar and wallpaper were also seen in a real two-monitor session, on an installed build without the stacking fix below; the fix is verified headless only.

## Running Noctalia

The code is expected in `~/.config/quickshell/noctalia-shell/`. In `~/.config/mutterland/config.json` (see [CONFIG.md](CONFIG.md#autostart--environment)):

```json
"autostart": [ { "command": ["qs", "-c", "noctalia-shell"] } ],
"ipc": { "niri": true, "wayland": true },
"protocols": { "data_control": true },
"session_lock": { "command": "qs -c noctalia-shell ipc call lockScreen lock" }
```

- `ipc.niri` is what gives Noctalia workspaces and windows. It is off by default.
- The `niri` package must be installed: Noctalia runs `niri msg action ...` to switch workspaces, focus or close windows and log out. niri does not need to be running.
- `data_control` is for clipboard history (also needs `cliphist` and `wl-clipboard`). It lets any client that binds it read the clipboard, so it is off by default.
- `session_lock.command` is meant to make `loginctl lock-session` and suspend use Noctalia's lock screen (not run).
- Autostart has no shell, so `~` does not expand. Do not run DMS at the same time.

Keybindings, as `bindings[]` entries:

```json
{ "keys": "<Super>space", "dispatch": "exec qs -c noctalia-shell ipc call launcher toggle" },
{ "keys": "<Super>x",     "dispatch": "exec qs -c noctalia-shell ipc call sessionMenu toggle" },
{ "keys": "<Super>a",     "dispatch": "exec qs -c noctalia-shell ipc call controlCenter toggle" },
{ "keys": "<Super><Alt>Escape", "dispatch": "exec qs -c noctalia-shell ipc call lockScreen lock" }
```

Other targets are listed in Noctalia's `Services/Control/IPCService.qml`.

## Compositor detection

Noctalia checks, in order: `XDG_CURRENT_DESKTOP` containing `mango`, `LABWC_PID`, `NIRI_SOCKET`, `HYPRLAND_INSTANCE_SIGNATURE`, `SWAYSOCK`, and otherwise falls back to its niri backend (`Services/Compositor/CompositorService.qml`). Mutterland exports `NIRI_SOCKET` when `ipc.niri` is on, so the niri backend is used and works against [the niri compatibility socket](IPC.md#niri-compatibility-socket-ipcniri). Without `ipc.niri` the same backend is chosen with no socket, so expect no workspaces or window list (not run). Leave stale `LABWC_PID` or a `mango` desktop name out of the environment.

The i3 socket (`ipc.i3`) is not a substitute: the niri fallback applies unless `SWAYSOCK` is set, and Noctalia's sway backend was not tried.

## What Noctalia needs

"Observed" means seen in the headless run. "Source" means read from Noctalia or compositor source only.

| Noctalia need | Protocol / interface | Status | Evidence |
|---|---|---|---|
| Bar, panels, wallpaper, toasts | `zwlr_layer_shell_v1` | Works | Observed |
| Workspaces, active window title, window list | niri IPC (`ipc.niri`) | Works | Observed: workspaces and title in the bar |
| Switch workspace, focus and close window | `niri msg action` | Works | Observed by running the same commands, not by clicking |
| Log out | `niri msg action quit --skip-confirmation` | Served by the socket | Source |
| Dock, running apps | `zwlr_foreign_toplevel_manager_v1` (`ipc.wayland`) | Works | Observed with `dock.displayMode` `always_visible` (the default auto-hides); clicking it not tried |
| Lock screen | `ext_session_lock_v1` | Works | Observed: IPC actions refused as "session is locked". Not seen on screen (screen copy is refused while locked); unlocking not tried |
| Clipboard history | `ext_data_control_manager_v1`, `cliphist` | Works | Observed: `wl-copy` text appeared in `cliphist list` |
| Notifications | D-Bus | Works | Observed with `notify-send` |
| Tray and dock menus, tooltips | `xdg_popup` on layer surfaces | Expected to work | Source; not exercised (no pointer input) |
| Night light | `zwlr_gamma_control_manager_v1`, via `wlsunset` | Unverified | Source; `wlsunset` was not installed |
| Screen recorder | `gpu-screen-recorder` | Unverified | Source |
| Brightness, network, bluetooth, audio, power | sysfs / `ddcutil` / D-Bus / PipeWire | Compositor independent | Not exercised (no system bus or PipeWire in the test) |

Noctalia uses neither `ext_idle_notifier_v1` nor `ext_background_effect_manager_v1`.

## Known issues

- **No idle lock.** Noctalia has no idle timer of its own here. Use an idle daemon, for example `swayidle -w timeout 300 'qs -c noctalia-shell ipc call lockScreen lock'` (not run).
- **Keep-awake depends on the idle daemon** (source). Noctalia runs `systemd-inhibit --what=idle`, a logind inhibitor. Mutter's idle monitor, which `ext_idle_notifier_v1` uses, only listens to `org.gnome.SessionManager`, so the compositor does not hold idle timers back. `swayidle` checks logind's `BlockInhibited` itself (seen in its binary), so it should honour keep-awake; other idle daemons may not. Not run.
- **Workspace clicks on a second monitor** (source). Noctalia sends `focus-workspace <idx>` without an output, and the socket applies it to the focused monitor. Clicking a workspace on another monitor's bar may switch the wrong one. Real niri receives the same command.
- **No keyboard layout widget or overview** (source): the niri socket provides neither.
- **A locked session stays locked if Noctalia exits** (observed). This is what `ext-session-lock` requires.
- **Fixed 2026-12-30: bar widgets hidden behind the bar background.** Noctalia draws the bar as two Top-layer surfaces, background below and widgets above. With `raise_on_click`, a click outside an open panel raised the background surface over the widgets on that monitor. Layer surfaces now keep their order, which Noctalia relies on. Reproduced and verified headless with a virtual pointer. An installed build needs reinstalling.
- `niri msg` prints a "different version" warning when an action fails, because we report `26.04 (mutterland)`. It is harmless.

## Known gaps

- Most features have not been tried in a real session.
- Pointer-driven paths (only one click outside a panel was tried): bar clicks, tray and dock menus, settings dropdowns, unlocking with a password.
- Night light, screen recorder, `loginctl lock-session` and suspend with `session_lock.command`, and logout.
- Noctalia plugins and their compositor needs.

## How to test

Run it isolated from your own session and Noctalia settings. The private network and the missing system bus keep it from changing Wi-Fi or Bluetooth.

```sh
T=$(mktemp -d); mkdir -p $T/cfg/mutterland $T/run; chmod 700 $T/run
cat > $T/cfg/mutterland/config.json <<EOF
{ "layout": { "enabled": true, "default": "scrolling" },
  "ipc": { "niri": true, "wayland": true },
  "protocols": { "data_control": true, "screencopy": true },
  "autostart": [ { "command": ["qs", "-p", "$HOME/.config/quickshell/noctalia-shell"] } ] }
EOF
timeout 40 bwrap --dev-bind / / --unshare-pid --unshare-net --die-with-parent --proc /proc \
  env -i PATH="$PATH" HOME=$T XDG_CONFIG_HOME=$T/cfg XDG_CACHE_HOME=$T/cache XDG_RUNTIME_DIR=$T/run \
  DBUS_SYSTEM_BUS_ADDRESS=unix:path=/nonexistent GSETTINGS_BACKEND=memory \
  dbus-run-session -- build/src/mutter --wayland --headless --virtual-monitor 1280x720 \
  --wayland-display=noctalia-test --mutter-plugin=$PWD/build/src/compositor/mutterland/libmutterland.so
```

To drive it, add an autostart script that runs `grim`, `niri msg` and `qs -p <path> ipc call ...`; it inherits `WAYLAND_DISPLAY` and `NIRI_SOCKET`.

## Agent notes

- **Test method (2026-12-30).** The recipe above with two monitors, `appLauncher.enableClipboardHistory` and `dock.enabled` set in a temporary `settings.json`, and a driver script. `__EGL_VENDOR_LIBRARY_FILENAMES` was pinned to Mesa's `50_mesa.json` (see the Quickshell segfault note in [DMS.md](DMS.md#agent-notes)).
- **Clicking headless.** `org.gnome.Mutter.RemoteDesktop` on the private bus: `CreateSession`, `Start`, then `NotifyPointerMotionRelative` and `NotifyPointerButton` from one connection.
- **Stacking.** `meta_window_raise()` and `meta_window_lower()` ignore windows with a stack layer override (layer and lock surfaces), so a shell can rely on the order in which it created them.
- **First run shows a "What's new" panel** that dims the monitor. In screenshots this looked like a missing wallpaper; toggle the launcher twice to close it.
- **Expected log noise in the isolated run:** no PipeWire, UPower, Bluetooth or NetworkManager, failed network fetches, and `TypeError`s for weather data in `LockScreen.qml`.
- **Versions.** Behaviour above is from Noctalia 3.7.5. Re-read `CompositorService.qml` and `NiriService.qml` after an update.
