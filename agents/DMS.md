# DMS (Dank/Dux Modular Shell) on this compositor — compatibility analysis

Tested 2026-12-16 with `dms` v2.1.2 (`/usr/bin/dms`, UI in `/usr/share/quickshell/dms`, run by `qs`/quickshell) against the uninstalled build of this tree (`build/src/compositor/plugins/libdefault.so`), headless (`mutter --wayland --headless --virtual-monitor 1280x720`).

## 1. Why `dms run` did not start at login

**Cause: the autostart entry was malformed. It was not a compositor check.**

```json
{ "command": ["dms run"] }      // argv = ["dms run"]  -> program literally named "dms run"
```

`command` is an argv array run with no shell (`agents/CONFIG.md`, `src/compositor/plugins/autostart.c`). The single element `"dms run"` is looked up in `PATH` as one program name. Compositor log:

```
mutter-WARNING: autostart[0]: failed to run 'dms run': Failed to execute child process “dms run” (No such file or directory)
```

Fixed in `agents/mutterland.json`. Any of these work:

```json
{ "command": ["dms", "run"] }
{ "exec": "dms run" }          // shell-style split, no shell
{ "sh": "dms run" }
```

The other two entries use `"-command"` (a disabled-entry convention). The compositor still warns `needs 'command', 'sh' or 'exec'` for each, which is harmless.

Also remember:
- The config is read once at compositor start. Restart the session to apply changes.
- Warnings go to the compositor's stderr/journal (`journalctl --user -b | grep autostart`).
- `~/.config/mutterland/config.json` is the file actually read (`plugin-config.c`). `agents/mutterland.json` is only the template, so copy it over.

## 2. Does DMS look for a compatible compositor?

Yes, but it does not refuse to start. After the fix, `dms run` launched the Go backend and the quickshell UI. Both ran for 40 s with no crash.

How DMS identifies the compositor (`Services/CompositorService.qml`, `DCommon/Common/Compositor.qml`):

1. It finds which process owns the `$WAYLAND_DISPLAY` socket and reads `/proc/<pid>/comm`. The whitelist is `niri, hyprland, sway, scroll, mango, miracle-wm, labwc, umbriel, kwin_wayland`.
2. If that fails, it falls back to env vars: `NIRI_SOCKET`, `HYPRLAND_INSTANCE_SIGNATURE`, `SWAYSOCK`, `MIRACLESOCK`, `MANGO_INSTANCE_SIGNATURE`, `LABWC_PID`, and `XDG_CURRENT_DESKTOP` in some places.
3. If nothing matches, it applies `"unknown"` and logs `No compositor detected`. There is no abort.

Our compositor's process is `mutter`, which is not in the whitelist, so by the code DMS treats it as an **unknown compositor** (generic mode). This is read from the source, not observed: the headless log never printed a `CompositorService` detection line. `XDG_CURRENT_DESKTOP=mutterland` is not recognised either (it is read by `Compositor.qml`'s tiling check and `SettingsData.qml`).

Consequences of "unknown" (all from `CompositorService.qml`):
- `isNiri/isHyprland/isMango/isSway/…` are all false. Features that need compositor IPC are disabled. That covers workspace switcher/overview integration, window rules, layout/cursor/display/input config pages, smart dock, and native overview.
- `hasWorkspaceIpc` is false, so the bar has no workspace widget data from the compositor.
- `Compositor.tiling` is false, so DMS shows minimize buttons, but mutterland hides windows by minimizing them for workspaces. Treat that as a conflict.
- It takes the `genericPowerBackend` path: `dms dpms list/on/off` for monitor power, which needs `wlr-output-power-management`.
- Toplevels, the dock, and the task list still work through Quickshell's `ToplevelManager`, which uses `wlr-foreign-toplevel-management` (implemented here in `ipc-wayland-wlr.c`).

## 3. Protocol / feature matrix

Layer-shell, session-lock and toplevel management are all present in this tree, so the shell itself can map surfaces. What is missing are optional DMS services.

| DMS need | Protocol / interface | This tree | Observed in test |
|---|---|---|---|
| Bar, dock, popouts, wallpaper, OSD | `zwlr_layer_shell_v1` | Yes (`layer-shell.c`) | Nothing logged against it. Not visually verified, since the run was headless with no screenshot |
| Taskbar / window list | `zwlr_foreign_toplevel_manager_v1` | Yes (v3, `ipc-wayland-wlr.c`) | — |
| Lock screen | `ext_session_lock_v1` | Yes (`session-lock.c`) | Only the nested run's missing logind session was warned about |
| Workspaces (generic) | `ext_workspace_v1` | Yes (`ipc-wayland-workspace.c`) | Not used by DMS (it uses compositor-specific IPC only) |
| Night mode / gamma (`gamma` service) | `zwlr_gamma_control_manager_v1` | **Now yes** (`gamma-control.c`), hardware path untested | Was: `ERROR: compositor does not support gamma control`. Headless virtual CRTCs have no LUT, so the control answers `failed` there |
| Clipboard history | `ext_data_control_manager_v1` (or wlr-data-control) | **Now yes** (`data-control.c`, needs `protocols.data_control: true`) | Was: `ERROR: compositor does not support ext_data_control_manager_v1`. `wl-copy`/`wl-paste`/`--watch` verified. The older wlr variant is not implemented |
| Output management (scale, display settings) | `zwlr_output_manager_v1` | **Now yes** (`output-management.c`) | Was: `outputs: []`. Test, apply, disable/enable and scale changes verified headless |
| Blur behind surfaces | `ext_background_effect_v1` | **Now yes** (`background-effect.c`, `blur-effect.c`) | Blur of the requested region verified by screenshot in a headless run |
| Monitor DPMS | `zwlr_output_power_manager_v1` | **No** | Not exercised |
| Screenshots / screen picker | `zwlr_screencopy_manager_v1` | **Now yes** (`screencopy.c`, needs `protocols.screencopy: true`, `wl_shm` only) | Not yet tested with `grim`/`dms` |
| Color management | `wp_color_manager_v1` | Present in mutter core (`meta-wayland-color-management.c`) | Not exercised (found in binary strings) |
| Idle / lock timeouts | `ext_idle_notify_v1` | Not checked | — |
| Brightness, network, bluetooth, audio, notifications | D-Bus / sysfs / logind | Compositor-independent | Worked |

The last two rows were taken from `strings /usr/bin/dms`, not from a runtime test.

## 4. Why it may still seem "not to launch" at login

After the config fix, if DMS still does not appear:

1. **Needs `WAYLAND_DISPLAY`.** Autostart sets this to the compositor's socket, so that is fine.
2. **Another instance.** A running `gnome-shell` session's DMS or an old `dms` blocks a second one. Check `pgrep -a dms`, and use `dms kill` first.
3. **`dms.service` systemd unit.** `dms` has a `--session` mode for systemd. If a unit is enabled it may race with autostart.
4. **Rules.** `mutterland.json` has `{"app_id":"org.quickshell","floating":true}`. That only affects normal windows, not layer surfaces.
5. **Not verified.** I did not capture a screenshot of the bar, so I have not confirmed the bar renders correctly. Only that the surfaces were not rejected.

## 5. What to do to make DMS fully work (suggested, not implemented)

Ranked by value:

1. **Make `dms` identify the compositor.** Its only hook is the whitelist of `/proc/<pid>/comm` values and env vars. Options: (a) run the compositor binary under a recognised name (not sensible), or (b) upstream a `mutterland`/`mutter` entry to DMS. Until then "unknown/generic" is the supported path and works for bar, dock, launcher, lock and notifications.
2. ~~`ext-data-control-v1`~~, ~~`wlr-gamma-control`~~, ~~`wlr-output-management`~~ and ~~`ext-background-effect-v1`~~ are implemented (see the table above and `protocols` in CONFIG.md).
3. **`wlr-output-power-management`** (DPMS) is still missing and `wlr-data-control` (wlr variant).
6. **Workspace IPC.** DMS has no generic backend, so the bar's workspace widget will stay empty until the `ext_workspace_v1` bridge is used by DMS. For a custom integration use the D-Bus `org.mutterland.Compositor1` interface (`agents/IPC.md`) and a DMS plugin (`~/.config/DankMaterialShell/plugins`).
7. Minimize buttons / `supportsMinimize`: DMS enables them because it does not see a tiling compositor. `Compositor.qml` treats `XDG_CURRENT_DESKTOP` values like `dwl` or `river` as tiling, which hides the minimize buttons. That would not change `CompositorService`, which uses the socket owner.

## 6. Reproduce

```sh
mkdir -p /tmp/dmstest/cfg/mutterland
cp agents/mutterland.json /tmp/dmstest/cfg/mutterland/config.json
XDG_CONFIG_HOME=/tmp/dmstest/cfg timeout 40 dbus-run-session -- env GSETTINGS_BACKEND=memory \
  build/src/mutter --wayland --headless --virtual-monitor 1280x720 \
  --wayland-display=dmstest --mutter-plugin=$PWD/build/src/compositor/plugins/libdefault.so
```

With `{"command": ["dms run"]}` the warning in §1 appears. With `["dms","run"]` DMS starts. Replace with `["dms","run","--log-level","debug"]` to see the backend and QML logs.
