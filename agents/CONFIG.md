# Configuration reference

Every config key, environment variable and command of Mutterland.

**Status:** keys, ranges and defaults cross-checked against `plugin-config.c`, `layout-manager.c`, `gestures.c`, `ipc-core.c`, `window-behavior.c` and the protocol sources on 2026-12-17; the stacks, scrolling and spring-gate additions of 2026-12-18 were added afterwards. Parsing was verified by reading the code; individual features carry their own status in their documents.

File: `$XDG_CONFIG_HOME/mutterland/config.json` (usually `~/.config/mutterland/config.json`). A ready-to-copy sample is `agents/mutterland.json`.

- Top level must be a JSON object. Unknown keys are ignored; invalid values are warned about and ignored (defaults kept).
- Each feature reads the file independently, **once at plugin start** (autostart included), so restart the compositor to apply changes, except for [reloading](#reloading). [background](#background), `border`, `ssd` and `titlebar` are also watched and hot-reloaded on file change (about 200 ms).
- Precedence where an env var exists: defaults < config file < env var.
- Colors are `#RRGGBB` or `#RRGGBBAA`.

## Reloading

`reloadConfig` (command, bindable) and the D-Bus method `ReloadConfig` re-read the file and apply, without a restart:

| Part | Reloaded |
|---|---|
| `layout` options | `wrap_workspaces`, `gap`, `outer_gap`, `min_size`, `min_ratio`, `step`, `new_split`, `workspace_axis`, `spill_skip_empty`, `watchdog_retries`, `stack_header`, `tab_height`, `stack_new_windows`, `scroll_column_width`, `center_single_column`. Windows are re-arranged at once. This replaces values set at runtime with `setOption` |
| `rules` | Replaced. Rules still only run when a window is first mapped, so open windows are not moved |
| `bindings`, `vars` | Replaced (all old grabs released, new ones grabbed) |
| `animations` | Re-read |
| `background` | Re-read, and also hot-reloaded when the file changes |
| `ipc.allow_exec` | Re-read |
| `border`, `ssd`, `titlebar` | Applied to open windows, and also hot-reloaded when the file changes. A missing or invalid file changes nothing. A rejected reload (below) does not stop these. |

Not reloaded (restart needed): `layout.enabled`, `layout.workspaces`, `layout.default`, `gestures`, `window_behavior`, `protocols`, `autostart`, `session_lock`, `idle_inhibit`, and the other `ipc` keys.

**All or nothing.** The file is checked before anything changes. If it is missing, is not valid JSON, has `layout` not an object, `rules` not an array, or any binding malformed or naming an unknown command, the reload is rejected, a message is logged and the current settings stay. An individual bad rule is skipped with a warning (as at startup). A key that cannot be grabbed (invalid or already taken) is skipped with a warning. Test: `agents/test-config-reload.sh`.

Sections: [autostart](#autostart--environment) · [layout](#layout) · [rules](#rules) · [bindings / vars](#bindings--vars) · [gestures](#gestures) · [animations](#animations) · [border](#border) · [ssd and titlebar](#ssd-and-titlebar) · [window behavior](#window-behavior) · [protocols](#protocols) · [session_lock](#session_lock) · [idle_inhibit](#idle_inhibit) · [ipc](#ipc) · [background](#background) · [environment variables](#environment-variables) · [commands](#commands)

---

## autostart / environment

Commands launched once when the compositor starts (like niri's `spawn-at-startup` / `spawn-sh-at-startup`). They are **not** re-run when the config changes, and are started right after the plugin is up with `WAYLAND_DISPLAY` set to this compositor. stdout/stderr are inherited (see the compositor's journal); stdin is `/dev/null`. A failing entry is warned about and skipped.

`autostart[]` entries are objects with exactly one of:

| Key | Type | Meaning |
|---|---|---|
| `command` | array of strings | argv, run directly, no shell (`~`, `$VAR`, pipes are **not** interpreted). Program is looked up in `PATH` |
| `sh` | string | run with `/bin/sh -c`, so pipes, `~`, `&&`, `$HOME` work |
| `exec` | string | shell-style split into argv, no shell (shell-style convenience form) |

`$name` entries of [`vars`](#bindings--vars) are expanded in all of these.

`environment` (optional object) sets variables in the compositor process before autostart runs, so every client it launches (autostart, `exec`, bindings) inherits them. A string sets, `null` unsets.

```json
"environment": { "QT_QPA_PLATFORM": "wayland", "DISPLAY": null },
"autostart": [
  { "command": ["waybar"] },
  { "command": ["swaybg", "-i", "/usr/share/backgrounds/wall.png"] },
  { "sh": "wl-paste --watch cliphist store" }
]
```

Waybar needs layer-shell, which is on by default (`MUTTER_LAYER_SHELL=1`). Its workspace and taskbar modules use the Wayland bridge: set `"ipc": { "wayland": true }`.

## layout

Tiling/workspace manager. **Disabled unless `layout.enabled` is `true`.**

| Key | Type | Default | Values / range |
|---|---|---|---|
| `enabled` | bool | `false` | `true`, `false` |
| `default` | string | `"floating"` | `"floating"`, `"tiling"`, `"scrolling"` (initial mode of each workspace; anything else = floating) |
| `workspaces` | int | `4` | per-monitor workspace count (clamped by the manager) |
| `wrap_workspaces` | bool | `false` | wrap at first/last workspace for next/previous and focus spill |
| `workspace_axis` | string | `"horizontal"` | `"horizontal"`, `"vertical"`, `"both"` — which directions spill to a neighbouring workspace. A monitor with a scrolling workspace is always vertical ([SCROLLING.md](SCROLLING.md#vertical-workspaces)) |
| `spill_skip_empty` | bool | `false` | skip empty workspaces when spilling focus |
| `gap` | int px | `8` | 0–200, space between windows |
| `outer_gap` | int px | `8` | 0–200, space to the work-area edge |
| `watchdog_retries` | int | `3` | 0–10, corrections the misplacement watchdog tries per window in a burst of activity; 0 disables it |
| `min_size` | int px | `120` | 1–2000, smallest window dimension when resizing |
| `step` | int px | `40` | 1–1000, `resizeWindow*` increment (a negative argument, e.g. `resizeWindowRight -40`, moves that edge inward = shrink) |
| `min_ratio` | float | `0.1` | 0.01–0.5, smallest split share |
| `stack_header` | string | `"horizontal"` | `"horizontal"` shows a tab bar on stacks, `"none"` hides it ([STACKS.md](STACKS.md)) |
| `tab_height` | int | `28` | Tab bar height, 16 to 100 |
| `scroll_column_width` | float | `0.5` | Default column width on scrolling workspaces, share of the view, 0.1 to 1 ([SCROLLING.md](SCROLLING.md)) |
| `center_single_column` | bool | `false` | Scrolling workspaces: a column that is alone on the strip sits in the middle of the view |
| `stack_new_windows` | bool | `false` | A new window joins the stack of the window it would otherwise split (reloadable) |
| `new_split` | string | `"auto"` | `"auto"` (wide→horizontal, tall→vertical), `"horizontal"`, `"vertical"` |

Runtime changes (not persisted): `setOption <name> <value>` for `wrap_workspaces`, `spill_skip_empty` (`on|off`), `workspace_axis` (`horizontal|vertical|both`), `new_split` (`auto|horizontal|vertical`), `gap`, `outer_gap`, `step` (integer).

Designed in [LAYOUT.md](LAYOUT.md) but **not read by the code yet**: `dynamic_workspaces`, `new_window_monitor`, `monitors[]` (per-monitor `default`/`workspaces`).

## rules

Array `rules[]`, applied to windows when the layout manager first places them. Requires `layout.enabled`.

| Key | Type | Values |
|---|---|---|
| `match` | object, required | needs `app_id` and/or `title`; when both are given both must match |
| `match.app_id` | string | exact app id |
| `match.title` | string | regular expression (GRegex) |
| `floating` | bool | force floating (`true`) or tiled (`false`) |
| `workspace` | int | 1-based workspace index |
| `stack` | string | windows matching rules with the same id share one stack (tabs) on their workspace; the first one lays out normally ([STACKS.md](STACKS.md)) |

Each rule needs `floating`, `workspace` and/or `stack`, otherwise it is dropped with a warning.

## bindings / vars

`bindings[]` — keyboard shortcuts grabbed at startup.

| Key | Type | Notes |
|---|---|---|
| `keys` | string, required | GTK accelerator syntax: `<Super>Left`, `<Super><Shift>q`, `<Ctrl><Alt>t`, `XF86AudioMute` |
| `dispatch` | string, required | a [command](#commands) with arguments, shell-style quoting. Unknown commands are rejected at load |

A binding whose accelerator is invalid or already grabbed is skipped with a warning.

`vars` — optional object of string values. Every `$name` in `keys` and `dispatch` is textually replaced (longest name first, so `$term2` wins over `$term`).

```json
"vars": { "$term": "kitty" },
"bindings": [ { "keys": "<Super>Return", "dispatch": "exec $term" } ]
```

## gestures

Touchpad swipes. Enabled by default; the object may be omitted entirely.

| Key | Type | Default | Values / range |
|---|---|---|---|
| `enabled` | bool | `true` | |
| `fingers` | int | `4` | 3–5; finger count that drags workspaces |
| `natural_scroll` | bool | `true` | content follows the fingers |
| `begin_distance` | px | `8` | 0–1000; horizontal travel before the grab starts |
| `threshold` | px | `100` | 0–10000; minimum travel to commit a switch |
| `threshold_percent` | % | `10` | 0–100; or this share of the screen width |
| `flick_velocity` | px/ms | `2` | 0.1–100; release speed that commits regardless of distance |
| `swipes[]` | array | `[]` | up to 16 command bindings (below) |

`swipes[]` entries: `fingers` (3–5), `direction` (`"left"`, `"right"`, `"up"`, `"down"` — direction the fingers move), `command` (any known [command](#commands)). Entries with a bad direction or unknown command are dropped.

Swipes may use the same finger count as the drag (`fingers`). The drag then keeps the workspace direction (up/down on a monitor with a scrolling workspace, left/right otherwise) and the swipes run for the other two; a swipe bound along the workspace direction is ignored there. The first 16 px of motion decide which it is.

## animations

| Key | Type | Default | Range |
|---|---|---|---|
| `enabled` | bool | `true` | overridden by `MUTTER_DEBUG_DISABLE_ANIMATIONS=1` |
| `duration` | ms | `200` | 0–2000; window geometry changes |
| `workspace_min` | ms | `100` | 0–2000; shortest workspace slide |
| `workspace_max` | ms | `350` | `workspace_min`–2000; longest workspace slide |
| `spring` | object | off | damped-spring motion, below |

`spring` (off by default): `enabled` (bool, `false`), `damping` (damping ratio 0.1–2, default `0.6`: below 1 overshoots and rings, 0.4 bouncy, 0.7 gentle, 1 and above settles with no overshoot), `duration` (ms 50–3000, default `450`: settle time for window geometry and map). When on, only window create (scale pop), destroy, orientation change and window resize (and the tile moves they cause) use the spring curve; everything else, including focus and workspace changes, keeps ease-out. Workspace slides stay a smooth slide (critically damped, so the panels never overshoot into a gap), with no bounce after landing. Destroy stays a plain fade. Applied by config reload.

Map/destroy animations are fixed at 150 ms and have no switches.

## border

Server-side window border (`border` object). Env `MUTTER_BORDER` (`key=value,key=value`) overrides it.

| Key | Type | Default | Values / range |
|---|---|---|---|
| `thickness` | px | `2` | 0–256 |
| `radius` | px | `0` | 0–256, corner radius |
| `color` | color | `#88c0d0` | focused window |
| `color_unfocused` | color | `#4c566a` | unfocused windows |
| `scope` | string | `"all"` | `"all"` (every eligible Wayland window), `"ssd"` (only windows that negotiated server-side decoration) |
| `resize_handles` | bool | `true` | edge/corner resize areas with resize cursors, over the border (at least 6 px), or the outermost pixel when no border is drawn |
| `drag_height` | px | `10` | 0–256, strip below the top edge that drags the window; double-click toggles maximize |

Values may be given as JSON strings, numbers or booleans.

## ssd and titlebar

Top-level `ssd` (bool, not set by default) switches server-side decoration:

| `ssd` | Apps using `xdg-decoration` are told | Titlebar |
|---|---|---|
| `true` | server-side; an explicit request for client-side is honoured | yes |
| `false` | client-side, so they draw their own | no, and no border or drag strip either; edges still resize (1 px) |
| not set | server-side | no (border only) |

`MUTTER_XDG_DECORATION`, when set, overrides what apps are told. The `titlebar` object styles the bar. The bar shows the title and window buttons ([XDG-DECORATION.md](XDG-DECORATION.md#plan-titlebars)). Changes apply to open windows. Corners follow `border.radius`.

| Key | Type | Default | Values / range |
|---|---|---|---|
| `height` | integer, px | `30` | 8–128 |
| `floating`, `tiled`, `maximized` | bool | `true` | which window states get a bar |
| `color`, `color_unfocused` | color | `#3b4252`, `#2e3440` | `#rrggbb` or `#rrggbbaa` |
| `shading` | string | `"solid"` | `"solid"`, `"vertical"`, `"horizontal"`, as for `background` |
| `color2`, `color2_unfocused` | color | same as `color` | gradient end, when `shading` is not solid |
| `text_color`, `text_color_unfocused` | color | `#eceff4`, `#9aa4b8` | title and button glyphs |
| `font` | string | `"Sans Bold 10"` | title font |
| `gtk_colors` | bool | `false` | take the bar colours from the GTK stylesheet, see below |
| `buttons` | string | `":minimize,maximize,close"` | left of the `:` goes left, right of it right; names `minimize`, `maximize`, `close`; `""` for none |

Stacked tiles (with tab bars) and fullscreen windows never get a titlebar.

With `gtk_colors`, the `@define-color` values of `gtk-3.0/gtk.css` and then `gtk-4.0/gtk.css` in the config directory (4.0 wins), including `@import`ed files, give `color` (`headerbar_bg_color`), `color_unfocused` (`headerbar_backdrop_color`) and `text_color` (`headerbar_fg_color`), with the GTK 3 `theme_*` names as fallback. The unfocused text is dimmed. A colour key set in `titlebar` wins over the theme. Functions such as `shade()` or `mix()` are not evaluated and leave the default. Changes to `.css` files in those two directories apply live; a stylesheet linked from elsewhere is only re-read with the next reload.

Drag the bar (or touch it) to move. Buttons act on release, so slide off to cancel. Double, middle and right click follow `org.gnome.desktop.wm.preferences` `action-{double,middle,right}-click-titlebar` (toggle maximize, minimize and lower; there is no window menu), and `maximize_on_double_click: false` turns the double click off. Buttons the window cannot use are hidden.

### GSettings keybindings are ignored

When the config has a `bindings` array, every key in
`org.gnome.desktop.wm.keybindings`, `org.gnome.mutter.keybindings` and
`org.gnome.mutter.wayland.keybindings` is emptied, so only `bindings` is
active (`switch-to-session-*` VT switching is kept). This only happens with
`GSETTINGS_BACKEND=memory` (set by `mutterland.desktop` and `test-run.sh`):
writes then stay in the Mutter process and dconf is never touched. Without it
the plugin logs a warning and leaves GSettings alone. Side effect: all other
Mutter GSettings also fall back to schema defaults.

## window behavior

Top-level keys. Unset keys keep the GSettings behaviour.

| Key | Type | Default | Values |
|---|---|---|---|
| `focus_follows_mouse` | bool | unset | `true` = sloppy, `false` = click |
| `focus_mode` | string | unset | `"click"`, `"sloppy"`, `"mouse"`; if both are set, `focus_mode` wins |
| `raise_on_click` | bool | unset | |
| `maximize_on_double_click` | bool | `true` | double-click on the border drag strip |

## protocols

Optional Wayland globals, each a boolean under `protocols`:

| key | protocol | default |
|---|---|---|
| `output_management` | `zwlr_output_manager_v1` (display settings; apply uses a temporary config, test uses verify) | `true` |
| `gamma` | `zwlr_gamma_control_manager_v1` (night-light tools; takes over via the color device's calibration mode, restored when the client exits) | `true` |
| `output_power` | `zwlr_output_power_manager_v1` (DPMS: `dms dpms`, `wlopm`). Mutter has one global power-save mode, so the display only blanks once every active output was asked to be off | `true` |
| `background_effect` | `ext_background_effect_manager_v1` (backdrop blur of a client-chosen region; the blur effect sits ahead of the window border effect on the window actor) | `true` |
| `data_control` | `ext_data_control_manager_v1` (clipboard managers, `wl-clipboard --watch`). Any client that binds it can read the clipboard, so it is **off** by default | `false` |
| `screencopy` | `zwlr_screencopy_manager_v1` v3 (`grim`, `dms screenshot`; `wl_shm` buffers only, output and region capture, optional cursor). Any client that binds it can read everything on screen, so it is **off** by default. Copies fail while the session is locked | `false` |

## session_lock

`session_lock.command` (string, shell-style words) is the locker started when logind asks the session to lock (`loginctl lock-session`) or before sleep, e.g. `{ "session_lock": { "command": "swaylock -f" } }`. `MUTTER_SESSION_LOCK_COMMAND` overrides it. Without either, logind lock requests only set the locked hint. The compositor side of locking (`ext_session_lock_v1`) is always available; see [SESSION-LOCK.md](SESSION-LOCK.md).

## idle_inhibit

| key | type | default | notes |
|---|---|---|---|
| `ignore_layer_shell` | bool | `true` | ignore idle inhibitors (`zwp_idle_inhibit_manager_v1`) set on layer-shell surfaces |

Layer surfaces, such as a shell's bar, usually inhibit only to mirror state that is tracked elsewhere, and can keep the session from ever idling. Each ignored inhibitor is logged once, with the surface's namespace (`Ignoring idle inhibitor from ...`). Inhibitors on normal windows are not affected. To honour layer surfaces too: `{ "idle_inhibit": { "ignore_layer_shell": false } }`. A value that is not a JSON boolean (such as `"false"` in quotes) is warned about and ignored.

## ipc
Control/query interface for shells, bars and scripts; see [IPC.md](IPC.md). `dbus`, `socket`, `i3`, `niri` and `wayland` are read at startup (restart to change); `allow_exec` is also re-read by the `ReloadConfig` IPC method.

| key | type | default | notes |
|---|---|---|---|
| `dbus` | bool | `true` | own `org.mutterland.Compositor` on the session bus |
| `socket` | bool | `false` | newline-delimited JSON on `$XDG_RUNTIME_DIR/mutterland-$WAYLAND_DISPLAY.sock` (mode 0600, same uid only); exported to launched clients as `MUTTERLAND_SOCKET` |
| `import_env` | bool | `true` | with `socket`: push `MUTTERLAND_SOCKET` into the systemd user and D-Bus activation environments (`dbus-update-activation-environment --systemd`) so services and activated apps find it. Skipped when `MUTTER_IPC_SOCKET` is set. Set `false` for nested/dev runs on a live session |
| `allow_exec` | bool | `false` | permit the `exec` command via `Dispatch`; other commands are always allowed |
| `i3` | bool | `false` | serve a subset of the i3/sway IPC protocol so workspace bars work (waybar `sway/workspaces`, `sway/window`; polybar `i3`, see [IPC.md](IPC.md)). Exports `SWAYSOCK` and `I3SOCK`, which makes other tools believe they are on sway/i3, hence off by default. Imported into the session under the `import_env` rule. Read at startup only |
| `niri` | bool | `false` | serve a subset of niri's IPC so shells written for niri, such as DankMaterialShell, work (see [IPC.md](IPC.md#niri-compatibility-socket-ipcniri)). Exports `NIRI_SOCKET`, which makes other tools believe they are on niri, hence off by default. Imported into the session under the `import_env` rule |
| `wayland` | bool | `false` | publish `ext-foreign-toplevel-list-v1`, `wlr-foreign-toplevel-management-v1` (taskbars; clients can also activate/close/minimize/maximize/fullscreen windows) and `ext-workspace-v1` to **all** Wayland clients (stock bars/pagers). Exposes window titles and app ids to every client, hence off by default; works with `dbus` and `socket` both off. Read at startup only |

Any process on the session bus (or, with `socket`, any process of the same user) can call `Dispatch` (focus/close/move windows, switch workspaces). Set `"dbus": false` to disable.

## background

`background` is either a string (image path) or an object. `~` is expanded in paths.

| Key | Type | Default | Values |
|---|---|---|---|
| `image` | string | none | file path |
| `mode` | string | `"zoom"` | `zoom`/`fill`/`cover`, `scaled`/`fit`/`contain`, `stretched`/`stretch`, `centered`/`center`, `wallpaper`/`tile`, `spanned` |
| `color` | color | black | primary color (`#RRGGBB[AA]`, `#` required) |
| `color2` | color | black | second color for gradients |
| `shading` | string | `"solid"` | `"solid"`, `"vertical"`, `"horizontal"` |
| `vignette` | bool | `false` | |

When `background` is absent the GSettings background is used. Like `border`, `ssd` and `titlebar`, it hot-reloads; saving the file re-applies it without a restart.

## environment variables

| Variable | Values | Default |
|---|---|---|
| `MUTTER_BORDER` | `thickness=3,radius=10,color=#88c0d0,...` (same keys as [border](#border)) | unset |
| `MUTTER_XDG_DECORATION` | `server`, `client`, `off` (no global advertised) | `server`, or `client` with [`"ssd": false`](#ssd-and-titlebar) |
| `MUTTER_LAYER_SHELL` | `1` (all clients), `restricted` (compositor-launched clients only), `0` (off) | `1` |
| `MUTTER_SESSION_LOCK` | `on` (all clients see `ext_session_lock_manager_v1`), `restricted` (compositor-launched clients only), `off` (no global); see [SESSION-LOCK.md](SESSION-LOCK.md) | `on` |
| `MUTTER_SESSION_LOCK_COMMAND` | locker command run on logind `Lock` / before sleep (overrides config `session_lock.command`) | unset |
| `MUTTER_IDLE_NOTIFY` | `off` (no `ext_idle_notifier_v1` global; swayidle, DMS and similar idle managers then see no idle support) | advertised |
| `MUTTER_DEBUG_DISABLE_ANIMATIONS` | `1` | unset |
| `MUTTER_IPC_DBUS_NAME` | D-Bus name to own instead of `org.mutterland.Compositor` (tests, nested runs) | unset |
| `MUTTER_IPC_SOCKET` | socket path to use instead of the default (tests, nested runs) | unset |
| `MUTTER_LAYOUT_SCRIPT` | path to a layout test script (test harness only) | unset |

Invalid `MUTTER_XDG_DECORATION` / `MUTTER_LAYER_SHELL` / `MUTTER_SESSION_LOCK` values disable the protocol and log a warning.

## commands

Used by `bindings[].dispatch` and `gestures.swipes[].command`. Arguments follow the name, shell-quoted.

| Group | Commands |
|---|---|
| Run | `exec <program> [args…]` |
| Focus | `focusWindowLeft`, `focusWindowRight`, `focusWindowTop`, `focusWindowBottom` |
| Window state | `closeWindow`, `toggleMaximize`, `toggleFullscreen`, `minimizeWindow`, `toggleFloating` |
| Rearrange | `swapWindow{Left,Right,Top,Bottom}`, `moveWindow{Left,Right,Top,Bottom}`, `resizeWindow{Left,Right,Top,Bottom} [px]`, `toggleOrientation`, `rotateGroup [reverse]` |
| Scrolling | `setColumnWidth <0.1-1\|+d\|-d\|next\|previous>`, `maximizeColumn`, `expandColumn`, `centerColumn`, `centerVisibleColumns`, `consumeOrExpelWindow{Left,Right}`, `consumeIntoColumn`, `expelFromColumn`, `focusColumn{First,Last}`, `moveColumn{Left,Right}`, `moveColumnTo{First,Last}` ([SCROLLING.md](SCROLLING.md)) |
| Stacks | `toggleStack`, `stackWindow{Left,Right,Top,Bottom}`, `unstackWindow`, `focusTab next\|previous\|N`, `moveTab left\|right` ([STACKS.md](STACKS.md)) |
| Workspaces | `workspace <N>`, `workspaceNext`, `workspacePrevious`, `workspaceBackAndForth`, `moveWindowToWorkspace <N\|next\|previous> [follow]` |
| Monitors | `focusMonitor{Left,Right,Up,Down,Next,Previous}`, `moveWindowToMonitor{Left,Right,Up,Down,Next,Previous}`, `focusMonitor <connector\|index>`, `moveWindowToMonitor <connector\|index> [follow]`, `moveWorkspaceToMonitor <connector\|index>` |
| Config | `reloadConfig` (see [Reloading](#reloading)) |
| Layout mode | `layoutToggle`, `layoutSet <tiling\|scrolling\|floating>`, `setOption <name> <value>` |
| Debug / internal | `layoutDump`, `slideBegin`, `slideUpdate <px>`, `slideEnd` |

`workspace` indices are 1-based.

Notes on the rearrange commands (tiling workspaces):
- `moveWindow*` follows COSMIC: past a neighbouring window it swaps when the split has two children, and **groups** with it in a perpendicular split when there are three or more (`A|B|C`, focus C, move left → `A|[B/C]`). `toggleOrientation` then flips only the focused window's group. Use `swapWindow*` to always swap.
- `resizeWindow*` moves the named edge outward by `px` (default `layout.step`); a negative `px` moves it inward (shrink). An edge with no neighbour does nothing.
- Scrolling workspaces: `resizeWindowLeft/Right` change the width of the window's column by `px` of the view (clamped 0.1 to 1; `Up`/`Down` still resize inside the column). The other scrolling commands are described in [SCROLLING.md](SCROLLING.md#commands). Columns not fully in view are hidden (minimized) and slide in when the view pans to them.

## Source files

| Area | Files |
|---|---|
| Config loading, protocol toggles | `plugin-config.c` (`meta_plugin_config_protocol_enabled`) |
| Autostart, `environment` | `autostart.c` |
| layout, rules | `layout-manager.c` |
| bindings, commands | `keybindings.c`, `commands.c` |
| gestures | `gestures.c` |
| border | `window-border.c` |
| window behavior | `window-behavior.c` |
| ipc | `ipc-core.c` |
| background | `wallpaper.c` |

All in `src/compositor/mutterland/`. The sample config is [mutterland.json](mutterland.json).

## How to test

Copy the sample to a scratch `XDG_CONFIG_HOME` and start the headless compositor, as in the reproduce recipe in [DMS.md](DMS.md#how-to-test). Warnings about ignored keys appear on the compositor's stderr. The `agents/test-*.sh` scripts write their own minimal configs.

## Agent notes

- Every feature parses `config.json` on its own, so there is no central schema. When adding a key, document it here and, if useful, in the sample.
- `agents/mutterland.json` conventions: a key prefixed with `-` (`"-command"`, `"-background"`) is a disabled entry. It is ignored as an unknown key; for `autostart[]` entries the compositor warns `needs 'command', 'sh' or 'exec'`, which is harmless.
- The sample is valid JSON and uses only keys listed above. It sets gestures `fingers` to 3 (the code default is 4), and enables `data_control` and `screencopy` (default off). Its `background` path points at the author's home directory; edit it before use.
- `"command": ["dms run"]` is a classic mistake: argv is not shell-split, so use `["dms", "run"]`, `{"sh": "dms run"}` or `{"exec": "dms run"}`.
- `layout.dynamic_workspaces`, `new_window_monitor` and `monitors[]` are designed in LAYOUT.md but not read by the code.
