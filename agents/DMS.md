# DMS (DankMaterialShell) on Mutterland

What DMS needs from the compositor, how to run it here, and known issues. DMS (`dms`, UI run by `qs`/quickshell) provides the bar, dock, launcher, lock screen and notifications.

**Status:** `dms run` starts against this compositor and the Go backend and quickshell UI ran for 40 s headless without a crash (2026-12-16, `dms` v2.1.2). The bar has since been visually verified by the maintainer in a real session (2026-12-17, reported by the user; not an automated check). Protocols added after that test (screencopy, gamma, introspect) are not run-tested with DMS itself.

## Running DMS

Add to `~/.config/mutterland/config.json` (see [CONFIG.md](CONFIG.md#autostart--environment); the sample [mutterland.json](mutterland.json) already has it):

```json
"autostart": [ { "command": ["dms", "run"] } ],
"ipc": { "wayland": true },
"protocols": { "output_management": true, "gamma": true, "background_effect": true,
               "data_control": true, "screencopy": true }
```

`command` is an argv array with no shell, so `["dms run"]` fails. Equivalent forms: `{ "exec": "dms run" }`, `{ "sh": "dms run" }`. The config is read once at start. Autostart failures show in the compositor log (`journalctl --user -b | grep autostart`). `data_control` and `screencopy` are off by default because any client binding them can read the clipboard or the screen.

Sample keybindings for DMS: `exec dms screenshot`, `exec dms ipc call spotlight toggle`.

## What DMS needs

| DMS need | Protocol / interface | Status | Source |
|---|---|---|---|
| Bar, dock, popouts, wallpaper, OSD | `zwlr_layer_shell_v1` | Supported | `layer-shell.c` |
| Taskbar, window list | `zwlr_foreign_toplevel_manager_v1` (v3) | Supported, needs `ipc.wayland` | `ipc-wayland-wlr.c` |
| Foreign toplevel list | `ext_foreign_toplevel_list_v1` | Supported, needs `ipc.wayland` | `ipc-wayland-toplevel.c` |
| Workspaces (generic) | `ext_workspace_v1` | Supported, needs `ipc.wayland`; DMS itself does not use it | `ipc-wayland-workspace.c` |
| Lock screen | `ext_session_lock_v1` | Supported | `session-lock.c` |
| Idle and lock timeouts | `ext_idle_notifier_v1` (v2) | Supported (global on by default, `MUTTER_IDLE_NOTIFY=off` removes it) | `idle-notify.c` |
| Night mode | `zwlr_gamma_control_manager_v1` | Supported (`protocols.gamma`, default on); hardware path untested | `gamma-control.c` |
| Clipboard history | `ext_data_control_manager_v1` | Supported (`protocols.data_control`, default off). The older `zwlr_data_control` variant is not implemented | `data-control.c` |
| Display settings, scale | `zwlr_output_manager_v1` | Supported (`protocols.output_management`, default on) | `output-management.c` |
| Blur behind surfaces | `ext_background_effect_manager_v1` | Supported (`protocols.background_effect`, default on) | `background-effect.c`, `blur-effect.c` |
| Screenshots | `zwlr_screencopy_manager_v1` v3 | Supported (`protocols.screencopy`, default off). `wl_shm` only, no dmabuf. See [SCREENSHOT.md](SCREENSHOT.md) | `screencopy.c` |
| Screen sharing, shell introspection | `org.gnome.Shell.Introspect` (D-Bus) | Supported. See [OBS.md](OBS.md) | `introspect.c` |
| Monitor DPMS | `zwlr_output_power_manager_v1` | Supported (`protocols.output_power`, default on). Global only: Mutter has a single power-save mode, so the display blanks once every active output is off. Verified headless with a test client, not with `dms dpms` on real hardware | `output-power.c` |
| Color management | `wp_color_manager_v1` | Provided by mutter core, not exercised with DMS | core |
| Brightness, network, bluetooth, audio, notifications | D-Bus / sysfs / logind | Compositor independent, worked | n/a |

## Known issues

- **DMS treats Mutterland as an unknown compositor.** It identifies the compositor through the `/proc/<pid>/comm` of the `$WAYLAND_DISPLAY` socket owner (whitelist: niri, hyprland, sway, scroll, mango, miracle-wm, labwc, umbriel, kwin_wayland), then env vars (`NIRI_SOCKET`, `SWAYSOCK`, ...). Ours is `mutter`, so by the code DMS falls back to `"unknown"`/generic mode. It does not refuse to start.
- **Consequences of generic mode** (read from `CompositorService.qml`, not observed):
  - no workspace widget data in the bar (`hasWorkspaceIpc` false), no overview, window-rule, layout, input or display config pages, no smart dock;
  - minimize buttons are shown because DMS does not see a tiling compositor, but Mutterland hides windows of other workspaces by minimizing them. Treat that as a conflict;
  - the generic power backend calls `dms dpms list/on/off`, which uses `wlr-output-power-management` (now provided, see table).
- **Workarounds and options:** for a workspace widget use a DMS plugin (`~/.config/DankMaterialShell/plugins`) against `org.mutterland.Compositor` ([IPC.md](IPC.md)). `XDG_CURRENT_DESKTOP` values such as `dwl` or `river` make `Compositor.qml` treat the session as tiling and hide minimize buttons, but that does not change `CompositorService`. The real fix is an upstream DMS entry for this compositor.
- If the bar does not appear: another `dms` instance running (`pgrep -a dms`, `dms kill`), a `dms.service` unit racing with autostart, or `WAYLAND_DISPLAY` unset (autostart sets it).
- The sample rule `{"app_id":"org.quickshell","floating":true}` only affects normal windows, not layer surfaces.

## Known gaps

- DPMS is global, not per output (Mutter limitation); `dms dpms` itself and real-hardware blanking and wake are unverified.
- `zwlr_data_control` (wlr variant) for older clipboard tools.
- DMS-side compositor detection and workspace IPC.
- Screenshots with `dms screenshot` and `grim`, and the gamma hardware path, are implemented but not yet verified against DMS.

## How to test

```sh
mkdir -p /tmp/dmstest/cfg/mutterland
cp agents/mutterland.json /tmp/dmstest/cfg/mutterland/config.json
XDG_CONFIG_HOME=/tmp/dmstest/cfg timeout 40 dbus-run-session -- env GSETTINGS_BACKEND=memory \
  build/src/mutter --wayland --headless --virtual-monitor 1280x720 \
  --wayland-display=dmstest --mutter-plugin=$PWD/build/src/compositor/mutterland/libmutterland.so
```

Use `["dms","run","--log-level","debug"]` for backend and QML logs. A screenshot is needed to confirm the bar renders; the headless run only shows that surfaces are not rejected.

## Agent notes

- **Why `dms run` did not start at login (2026-12-16).** The autostart entry was `{ "command": ["dms run"] }`, so the compositor looked for a program literally named `dms run`: `autostart[0]: failed to run 'dms run': Failed to execute child process "dms run" (No such file or directory)`. It was not a compositor check. Fixed in `mutterland.json`.
- **Test method.** `dms` v2.1.2 (`/usr/bin/dms`, UI in `/usr/share/quickshell/dms`) against the uninstalled build, headless, 40 s, using the recipe above. Only the sample config was used. The CompositorService detection log line never printed, so the "unknown compositor" behavior comes from reading the QML, not observation.
- **Evidence for the earlier gaps.** Before the implementations landed, DMS logged `compositor does not support gamma control`, `compositor does not support ext_data_control_manager_v1` and `outputs: []`. Since then: data control verified with `wl-copy`/`wl-paste --watch`; output management test/apply/disable/scale verified headless; blur verified by screenshot headless; gamma answers `failed` on headless virtual CRTCs (no LUT).
- **Unverified claims.** The `wp_color_manager_v1` and idle rows came from `strings /usr/bin/dms` and source reading, not runtime tests. Commit 0b3ee8527c added screencopy and Introspect after the DMS test run, so the 2026-12-16 results predate them.
- **Config location.** `~/.config/mutterland/config.json` is what is read. `agents/mutterland.json` is only a template.
