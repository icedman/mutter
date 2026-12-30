# IPC: D-Bus, JSON socket, i3 socket and Wayland protocols

Control and state interface so an external shell (bar, launcher, OSD, scripts, `busctl`) can control the compositor and observe its state without polling. Five transports share one core.

**Status:** implemented. D-Bus (default on), JSON socket, i3/sway socket, niri socket and the Wayland-protocol bridge all exist in `src/compositor/mutterland/` and have headless test scripts. Not covered by tests or not run: see [Known gaps](#known-gaps). The `Idle` signal and the geometry rate limit were designed but are not built.

## Transports

| Transport | Config | Default | Source |
|---|---|---|---|
| D-Bus `org.mutterland.Compositor` (schema reference) | `ipc.dbus` | on | `ipc-dbus.c` |
| Newline-delimited JSON on a Unix socket | `ipc.socket` | off | `ipc-socket.c` |
| i3/sway binary IPC socket (waybar, polybar) | `ipc.i3` | off | `ipc-i3.c` |
| niri IPC socket (DankMaterialShell and other niri clients) | `ipc.niri` | off | `ipc-niri.c` |
| `ext-foreign-toplevel-list-v1`, `wlr-foreign-toplevel-management-v1`, `ext-workspace-v1` | `ipc.wayland` | off | `ipc-wayland-toplevel.c`, `ipc-wayland-wlr.c`, `ipc-wayland-workspace.c`, `ipc-wayland.h` |

All keys are read once at startup. See [CONFIG.md#ipc](CONFIG.md#ipc) for the key table (`dbus`, `socket`, `import_env`, `allow_exec`, `i3`, `niri`, `wayland`) and [CONFIG.md#environment-variables](CONFIG.md#environment-variables) for `MUTTER_IPC_DBUS_NAME` and `MUTTER_IPC_SOCKET`. `allow_exec` is also re-read by `ReloadConfig`. The core is created if any transport is enabled (including only `wayland`); with all off there is no IPC object.

Architecture:

```
plugin-events ─┐
               ├─► ipc-core  (state model, serial, GetState, handlers, errors, exec gate)
               │      ├─► ipc-dbus.c
               │      ├─► ipc-socket.c
               │      ├─► ipc-i3.c
               │      ├─► ipc-niri.c
               │      └─► ipc-wayland-*.c
```

`ipc-core` exposes handlers taking and returning `GVariant`s (the schema below). Transports only marshal; they never touch the layout manager or Meta API directly (the Wayland adapters call Mutter for minimize/maximize/fullscreen requests, like the keybinding commands). Core created and freed in `default.c` next to the layout manager.

## Schema (D-Bus `org.mutterland.Compositor1`)

Bus: session. Name `org.mutterland.Compositor` (requested with `DO_NOT_QUEUE`; if lost, log and keep running, D-Bus is never fatal). Object `/org/mutterland/Compositor`, one interface, one object (per-window objects rejected). The version is in the interface name; `Version` property is the schema revision.

### Conventions

- **Window id**: `t`, `meta_window_get_id()`, never reused in a session.
- **Workspace address**: `(s output, u index)`. `output` is the 1-based monitor index as a decimal string (same numbering as `focusMonitor <N>`), `index` is 1-based like the `workspace <N>` command. Empty output means "global" (layout off) in state, "focused monitor" for `SwitchWorkspace` or "the window's current monitor" for `MoveWindowToWorkspace`.
- Structured values are `a{sv}`; clients must ignore unknown keys; keys are only added, never renamed.
- **Window dict**: `id t`, `title s`, `app_id s` (wm_class), `pid u`, `output s`, `workspace u`, `focused`, `floating`, `fullscreen`, `maximized`, `urgent`, `minimized` (`b`), `geometry (iiii)` (frame rect x,y,w,h), `column u`, `row u` (1-based place in the tree for ordering; 0 when floating; omitted when the layout does not own the window; scrolling: column and row in it, tiling: leaf number and 1). `floating` means out of the tiling tree and is omitted when layout is off or the layout manager does not own the window yet (it may appear in a later `WindowChanged`).
- **Workspace dict**: `output s`, `index u`, `active b`, `mode s` (`tiling`/`floating`), `focused b`; `removed b` (true) in a removal event. No `windows` list: membership is derived by the **join rule**: window is on workspace `W` iff `W.index == window.workspace` and (`W.output == ""` or `W.output == window.output`).
- **Output dict**: `id s` (monitor index string, same as the window `output`), `index u`, `name s` (connector, e.g. `DP-1`; falls back to `id`), `geometry (iiii)`, `work_area (iiii)` (monitor minus struts), `active_workspace u`, `focused b`, `scale d`, `transform u` (`wl_output` numbering), `make s`, `model s`, `serial s`, `physical_size (ii)` (mm), `mode (iid)` (width, height, Hz; omitted if none). `id` is kept stable; use `name` for connector. Monitor indices reshuffle on hotplug, so call `SwitchWorkspace` with a fresh `GetState`/`OutputsChanged` in hand.
- Windows listed are "top-level" ones (normal, no transient parent, not skip-taskbar), so panels and layer-shell surfaces are not listed.

### State sync

A monotonic `Serial` (`t`) increments on every state change. Every signal carries the serial after the change; `GetState()` returns the serial it was computed at (and flushes pending changes first, so it equals the last emitted serial). Client recipe: subscribe to signals, call `GetState()`, drop queued signals with `serial <= state.serial`, apply the rest. Serial is not change-notified via `PropertiesChanged` (would double traffic).

### Methods

| Method | Signature | Notes |
|---|---|---|
| `GetState` | `() -> (t serial, aa{sv} windows, aa{sv} workspaces, aa{sv} outputs)` | |
| `Dispatch` | `(s)` | same strings as `bindings[].dispatch` (see [CONFIG.md#commands](CONFIG.md#commands)); runs `meta_commands_dispatch_full` with `META_COMMAND_FLAG_NO_EXEC` unless `allow_exec` |
| `FocusWindow` | `(t)` | `meta_window_activate`, so the layout manager's focus handler spills workspaces correctly |
| `CloseWindow` | `(t)` | `meta_window_delete` |
| `QuitApp` | `(s app_id)` | closes all windows of the app, `NotFound` if none |
| `SwitchWorkspace` | `(s output, u index)` | via layout manager; without layout acts on Mutter global workspaces |
| `MoveWindowToWorkspace` | `(t id, s output, u index, b follow)` | same |
| `SetWindowGeometry` | `(t id, (iiii))` | tiled window with layout on: `NotFloating`; leaves fullscreen/maximized first; without layout works on any window |
| `SetWindowFloating` | `(t id, b)` | `Disabled` without layout |
| `ReloadConfig` | `()` | re-reads `ipc.allow_exec`, emits plugin event `CONFIG_RELOADED`, then `ConfigReloaded`. The layout options, rules, bindings, animations and wallpaper reapply all-or-nothing ([CONFIG.md](CONFIG.md#reloading)); gestures, border and protocols still need a restart. `ok` reflects only the IPC part (false if no usable config file); a rejected layout or binding reload is reported in the log, not in `ok` |

Two more methods exist in the core for the compatibility sockets and the JSON socket, not on D-Bus: `SetMonitorPower(b)` (all monitors; input wakes them again; allowed while locked) and `Quit()` (ends the session; no confirmation).

Typed methods exist only where an explicit window id is needed; everything focus-relative goes through `Dispatch`, so new commands are reachable automatically.

### Signals (serial first)

`WindowOpened(t, a{sv})`, `WindowChanged(t, t id, a{sv} changed-keys-only)`, `WindowClosed(t, t id)`, `FocusChanged(t, t id)` (0 = none), `WorkspaceChanged(t, a{sv})` (full dict; created/removed/activated/mode), `OutputsChanged(t, aa{sv})`, `ConfigReloaded(t, b ok)`.

Properties (read-only): `Version u`, `Serial t`, `Features as` (`state`, `dispatch`, plus `layout` if the layout manager is on, `exec` if `allow_exec`), `ExecAllowed b`, `Locked b`.

### Errors

Domain `org.mutterland.Error.*`: `NotFound` (unknown window/output/workspace), `InvalidArgs` (index 0, non-positive size, bad JSON/types on the socket), `Disabled` (feature off), `NotFloating`, `Denied` (exec gate; also everything except `GetState` and `SetMonitorPower` while the session is locked, see [SESSION-LOCK.md](SESSION-LOCK.md)), `Failed`. Methods never report success for a no-op.

### Layout off (default)

`workspace`/`output` come from Mutter's global workspaces and the window's monitor; workspace entries have `output ""` and `mode "floating"`; `floating` is omitted; `Features` lacks `layout`; `SetWindowFloating` returns `Disabled`.

### Security

`exec` via IPC (any transport) is denied unless `ipc.allow_exec`; all other commands are allowed, so with `dbus` on any session-bus client can focus/close/move windows (set `"dbus": false` to disable). The gate lives in one place (`META_COMMAND_FLAG_NO_EXEC` in `commands.c`). Flatpak apps need explicit `--talk-name=org.mutterland.Compositor`. No GNOME-style private-API allow-listing.

## How events are produced

`plugin-events` carries only payload-less `LAYOUT_CHANGED` and `CONFIG_RELOADED` events. The core additionally watches Mutter signals (`window-created`, per-window `notify`/`position-changed`/`size-changed`/`workspace-changed`/`unmanaged`, `notify::focus-window`, `workareas-changed`, `monitors-changed`, workspace manager add/remove/active). Any of them marks the core dirty; an idle callback recomputes a snapshot and diffs it against the last, emitting events with consecutive serials. A missed emit point can only delay, not cause drift.

Order within a flush: outputs, added/changed workspaces, opened/changed windows, focus, closed windows, removed workspaces. Events only reference things announced earlier (window -> output/workspace, never back). Watched window properties: `title`, `wm-class`, `fullscreen`, maximize, `minimized`, `urgent`, `skip-taskbar`, `window-type`, `main-monitor`.

Handlers resolve windows through one `lookup_window` helper (hash by id). A transport listener must not call `meta_ipc_call` from inside an event callback (`GetState`/property reads call `flush()`).

## JSON socket (`ipc.socket`)

- Path `$XDG_RUNTIME_DIR/mutterland-$WAYLAND_DISPLAY.sock` (the compositor's own display name, not the environment's), `MUTTER_IPC_SOCKET` overrides. Mode 0600; `SO_PEERCRED` uid must equal the compositor's else the peer is dropped. Exported as `MUTTERLAND_SOCKET` to launched clients and, with `import_env`, to the systemd/D-Bus activation environment.
- Stale socket file is replaced only if nothing answers on it; if a live instance answers, the socket transport is disabled with a warning. Unlinked on shutdown (a SIGTERM kill may leave it; next start replaces it).
- Request: `{"id":<any>,"method":"Name","params":[...]}`; method names and `params` (argument tuple as array) are exactly the D-Bus ones, converted with `json_gvariant_deserialize()` against `meta_ipc_method_signature()`. `id` optional, echoed.
- Reply: `{"id":..,"ok":[result tuple]}` (`[]` if none; `GetState` -> `[serial, windows, workspaces, outputs]`) or `{"id":..,"err":{"code":"NotFound","message":".."}}`. Bad JSON, wrong types and unknown methods are `InvalidArgs`; the connection stays open.
- `{"method":"Subscribe"}` replies `ok: []`, then `{"event":"State","serial":N,"data":[windows,workspaces,outputs]}`, then one line per signal `{"event":"WindowChanged","serial":N,"data":[id,{..}]}` (`data` = signal args after the serial). Event names and serials are identical to the D-Bus signals. Plain requests may be mixed with a subscription.
- Limits: request lines 64 KiB (connection closed beyond); 1 MiB output queue per client, slow subscribers are dropped with a warning. A half-closed peer (`echo ... | socat`) still gets its reply.

## Wayland protocol bridge (`ipc.wayland`)

Opt-in because it exposes titles and app ids to every Wayland client. Adapters take a baseline from `GetState` then `meta_ipc_add_listener` events. A wl_output bound after the manager is announced only at the next workspace/output event.

- **ext-foreign-toplevel-list-v1** (v1): one handle per (list, window), `identifier` = `mutterland-<window id>`, `title`/`app_id` changes send both plus `done`, `WindowClosed` -> `closed`, `stop` -> `finished`. No control requests.
- **wlr-foreign-toplevel-management-unstable-v1** (v3; XML copied from wlroots into `src/wayland/protocol/`, private like layer-shell): what waybar `wlr/taskbar` and most docks use. Sends `title`, `app_id`, `output_enter` (re-synced on `OutputsChanged`), `state` (maximized, minimized, activated, fullscreen), `done`, `closed`. `activate`/`close` go through the core's `FocusWindow`/`CloseWindow`; `set/unset_minimized|maximized|fullscreen` call Mutter directly; `set_rectangle` accepted and ignored. Exactly one window activated at a time. With layout on, minimizing a window on an inactive virtual workspace is not treated as a user minimize (the layout hides it by minimizing).
- **ext-workspace-v1** (v1): one group per output (layout off: one group). Workspace `id` = `"<output>/<index>"`, `name` = index, `coordinates` = `[index-1]`, `state` has `active`, capability `activate` only. `activate` is queued and applied on `commit` via `SwitchWorkspace`; `deactivate`, `assign`, `remove`, `create_workspace` are ignored. Groups get `output_enter` for the client's `wl_output`s.
- `done` is atomic: a switch is two core events (old off, new on); the adapter sends one update per idle so a client never sees zero or two active workspaces on an output.

Layout off: `activate` works on Mutter workspaces, but with animations disabled it hits the stock `default.c` `actor_animate` CRITICAL, so the nolayout test keeps animations on.

## Using the compatibility sockets

`ipc.i3` and `ipc.niri` make mutterland work with tools written for those compositors. A tool finds us **only through the socket variable** (`SWAYSOCK`/`I3SOCK`, `NIRI_SOCKET`): the process name and `XDG_CURRENT_DESKTOP` are not changed. Both are off by default and independent:

```json
"ipc": { "i3": true, "niri": true }
```

A tool that checks several variables picks its own order: DankMaterialShell takes `NIRI_SOCKET` before `SWAYSOCK`. Restart the session after changing either key.

## i3/sway compatibility socket (`ipc.i3`)

Serves the i3/sway binary protocol (`i3-ipc` magic, native-endian length and type) on `$XDG_RUNTIME_DIR/mutterland-i3-<display>.sock` (`MUTTER_IPC_I3_SOCKET` overrides; 0600, same uid, 64 KiB payload cap). `ipc-i3.c` keeps a model fed by core events. `SWAYSOCK` and `I3SOCK` are exported to launched clients and, with `import_env`, to the activation environment (skipped when a `MUTTER_IPC_*SOCKET` override is set). Off by default because exporting them makes other tools think they run on sway/i3.

- **Served:** `get_workspaces`, `get_outputs`, `get_tree`, `get_version`, `subscribe` (`workspace`, `window`, `output`), `run_command`; stubs for marks, bar config, binding modes/state, config, inputs, seats, tick, sync. Unknown types get an empty-array reply.
- **Outputs** are named by connector (`Meta-0`, `DP-1`, ...), the same as `wl_output.name`; waybar matches on it.
- **Workspaces** are named `"1"`..`"n"`. In layout mode each output has its own set, so names repeat across outputs: bars that filter by output (waybar default, polybar `pin-workspaces`) are fine, `all-outputs` shows duplicates. `workspace N` applies to the monitor under the pointer (a bar click cannot name its output); `workspace next/prev` use the focused monitor. Without layout all workspaces are listed under the first output.
- **Tree:** root, outputs, workspaces, windows (tiled in `nodes`, floating in `floating_nodes`). Synthetic ids (root/output/workspace) are in the top of the int32 range because waybar reads ids with `asInt`.
- **`run_command`:** `workspace [--no-auto-back-and-forth] [number] N`, `workspace next|prev[_on_output]`, `[con_id=N] focus|kill`, `focus left|right|up|down`, `fullscreen`, `floating`, `move container to workspace N`, `exec` (needs `allow_exec`), `reload`, `exit` (ends the session), `output * dpms on|off` (all monitors only); `;` chains. Anything else: `{"success":false,"error":...}`.
- **polybar** finds its socket only by running `i3 --get-socketpath`: put `agents/tools/i3` (shim printing `$I3SOCK`) in `PATH`. Polybar is X11-only (runs under Xwayland).

## niri compatibility socket (`ipc.niri`)

Serves a subset of niri's IPC (types of `niri-ipc` 26.04) on `$XDG_RUNTIME_DIR/mutterland-niri-<display>.sock` (`MUTTER_IPC_NIRI_SOCKET` overrides; 0600, same uid, 64 KiB line cap). One JSON request per line, `{"Ok":..}` or `{"Err":".."}`; several requests per connection. `NIRI_SOCKET` is exported to launched clients and, with `import_env`, to the activation environment (skipped when `MUTTER_IPC_SOCKET` or `MUTTER_IPC_NIRI_SOCKET` is set).

- **Requests:** `Version` (`26.04 (mutterland)`), `Outputs`, `Workspaces`, `Windows`, `FocusedWindow`, `FocusedOutput`, `OverviewState` (always closed), `EventStream`.
- **Events:** `WorkspacesChanged` (full list, so a switch is one update), `WindowOpenedOrChanged`, `WindowClosed`, `WindowFocusChanged`; a new stream starts with `WorkspacesChanged`, `WindowsChanged`, `OverviewOpenedOrClosed`, `ConfigLoaded`.
- **`ConfigLoaded`** (never failed) is also sent after `ReloadConfig` and after any change in `$XDG_CONFIG_HOME/niri/dms/`: we read none of those files, but DMS waits for the acknowledgement before writing its layout again.
- **Session start:** under `mutterland.service` the socket variables are imported before systemd is told we are ready, so services of `graphical-session.target` (a shell's user service) see them.
- **Actions:** `FocusWindow`, `CloseWindow`, `FocusWorkspace` (by `Id` or `Index`; also moves focus to its output) and `MoveWindowToWorkspace`, `FocusWorkspaceUp`/`Down`, `FocusColumnLeft`/`Right`, `FocusWindowUp`/`Down`, `FocusMonitor`, `FullscreenWindow` (focuses the window first), `ToggleWindowFloating`, `PowerOffMonitors`, `PowerOnMonitors`, `Quit`. Anything else is an `Err`.
- **Mapping:** workspace `id` is `output * 1000 + index` (`index` alone with layout off), `idx` the index, `output` the connector; `active_window_id` is the window last focused there; `pos_in_scrolling_layout` comes from `column`/`row`. With layout off the workspaces are all listed on the first output and every window is floating.
- **Not provided:** overview, screencasts, keyboard layouts, layer list, workspace names and reordering, output configuration (`niri msg output`), screenshot actions, `Spawn`.

**DankMaterialShell** treats us as niri. It then writes its own niri config under `~/.config/niri/dms/`, which mutterland does not read: its layout, input, animation and window-rule settings have no effect here, but a real niri session would use them. Its display settings switch to `niri msg output`, which is refused, so changing outputs from DMS stops working (without `ipc.niri` it uses `wlr-output-management`). `dms screenshot window` does not work either way.

## Source files

`src/compositor/mutterland/`: `plugin-events.{c,h}`, `ipc-core.{c,h}`, `ipc-dbus.{c,h}`, `ipc-socket.{c,h}`, `ipc-i3.{c,h}`, `ipc-niri.{c,h}`, `ipc-wayland.h`, `ipc-wayland-toplevel.c`, `ipc-wayland-wlr.c`, `ipc-wayland-workspace.c`; additive hooks in `layout-manager.{c,h}` (read-only getters, `LAYOUT_CHANGED` emits), `commands.{c,h}` (`meta_commands_dispatch_full`, `META_COMMAND_FLAG_NO_EXEC`), `default.c` (create/free), `plugin-config.c` (`ipc` block), `meson.build`. Protocol XML under `src/wayland/protocol/`.

## How to test

| Script | Covers |
|---|---|
| `agents/test-ipc.sh [layout\|nolayout] [logfile]` | headless, private bus. D-Bus: serial monotonicity, `GetState` serial equals last signal serial, error names, `floating`/`layout` presence, no unannounced ids, no CRITICALs (non-zero exit on failure; `ANIM=1` keeps animations on). Also runs the socket next to D-Bus and checks the socket feed has exactly the same event names and serials (drift check) plus error codes |
| `agents/test-ipc-wayland.sh [layout\|nolayout]` | builds `agents/tools/ipc-wayland-client.c`; initial state, live open/rename/close, activate, `done` atomicity, killed client, shutdown with a connected client. Re-execs under a private `dbus-run-session` |
| `agents/test-ipc-niri.sh [layout\|nolayout]` | private bus, two monitors, Python client `agents/tools/ipc-niri-test.py` with the real `niri msg` as parser: requests, events, actions, refusals, i3 `dpms` and `exit`. Needs `foot` and `niri` |
| `agents/test-ipc-i3.sh` | private bus, two monitors, Python client `agents/tools/ipc-i3-test.py`: framing, outputs/workspaces/tree, window and workspace events (one focus event per switch), commands, `exec` denial, oversize and bad-magic disconnects |

Checked by hand, not in scripts: default socket path naming, `{"dbus":false,"socket":true}` (bus name not owned, socket works), second instance refusing a live socket. Real waybar (`sway/workspaces`, `sway/window`) ran headless against the i3 socket without errors.

## Known gaps

- Not implemented: `Idle` signal; signal-level removal of virtual workspaces (only Mutter-workspace removal is detected); the geometry rate limit (interactive resize can emit one geometry change per idle flush; opening two windows, two workspace switches and a close gave ~25 signals, with or without animations); layer-shell surfaces are not listed in `GetState`; i3: `mode` events, marks, `binding`/`shutdown`/`tick` events, `workspace back_and_forth`, named workspaces.
- Untested: oversize-line and slow-subscriber drops, the socket uid check (needs a second user), stale-socket replacement, the Wayland bridges' `_free()` paths (Mutter does not dispose the plugin on SIGTERM, so the shutdown test proves only a clean exit), polybar rendering and clicks (it found the socket and read workspaces/outputs headless), waybar button rendering (no screencopy headless when tested; not re-checked, see [SCREENSHOT.md](SCREENSHOT.md)).
- niri socket: run headless with Noctalia 3.7.5 ([NOCTALIA.md](NOCTALIA.md)), not tried with DankMaterialShell; blanking behind a lock screen and waking on input are untested; only the `tiling`/`scrolling` defaults and layout off are covered.
- No Wayland-protocol control of floating/mode/geometry, by design.
- Changing any `ipc.*` transport key needs a restart. With layout off and animations off, stock `default.c` `switch_workspace` logs CRITICALs (unrelated to IPC).

## Agent notes

- **Why D-Bus first, plus a socket:** D-Bus gives introspection, `busctl`/`gdbus monitor` debugging, activation and per-user auth, and GDBus is already a Mutter dependency. The socket works without a session bus (tty, minimal sessions) and is trivially scriptable. Both are thin over one core so there is one schema (the GVariant one; json-glib converts). Stock Wayland protocols are a separate subscriber track for generic bars; D-Bus never depends on them.
- **Prior art (brief):** niri's snapshot-then-deltas event stream (we use `Serial` instead on D-Bus, and `Subscribe` emits a `State` event first on the socket); COSMIC's Wayland-only control; GNOME's `org.gnome.Shell.Introspect` / `DisplayConfig` (not duplicated: only monitor identity is exposed here). Hyprland/sway command+event split recalled from general knowledge, not re-checked.
- **Rejected:** per-window D-Bus objects (churn, N round trips); emitting events at every source (replaced by diffing, so drift is impossible); hex-string window ids; calling `meta_workspace_activate` for user-visible workspaces (managed windows are sticky and hidden by minimizing, Mutter workspaces are not the user-visible ones; always go through the layout manager); a compatibility shim for the retired prototype's D-Bus API (nobody depends on it).
- **Layer rules:** features must not call each other; `plugin-events` is the only cross-feature notification. Add a Wayland or D-Bus feature as another listener, not as a call into the layout manager.
- **Output id vs name:** `output` stays the monitor-index string because changing it would break clients; connector is the separate `name` key (originally planned as `connector`). i3 and `wl_output.name` use the connector.
- **IPC on by default** (`ipc.dbus` true): provisional decision; state is harmless, control is gated by `allow_exec` for `exec` only.
- **SetWindowGeometry on tiled windows** is refused because the tiler would undo it on the next layout pass.
- **Shared test pitfall:** nested runs share the user's session bus with the real shell; tests use a private `dbus-run-session` and `MUTTER_IPC_DBUS_NAME`/`MUTTER_IPC_SOCKET` overrides. The `test-ipc-wayland.sh` re-exec exists so it can never touch the caller's bus.
- **waybar quirks (found by running it):** compares the subscribe reply byte for byte with `{"success": true}` (space after the colon), so that reply is not produced by the JSON writer; reads ids as int32 (`asInt`), hence synthetic ids in the top of the int32 range.
- **Source comments cite old section numbers** (`IPC.md §3`, `§3.4`, `§4.1`, `§8`, `§10`, `§13`, `§14`); the content is now under the headings "Schema", "How events are produced", "Wayland protocol bridge", "JSON socket" and "i3/sway compatibility socket".
- Sources used for prior art (search summaries, not full spec reads): niri IPC docs and `niri-ipc` crate; COSMIC `cosmic-toplevel-info/management`; wayland.app pages for `ext-workspace-v1`, `ext-foreign-toplevel-list-v1`, `wlr-foreign-toplevel-management`; GNOME Shell Introspect / DisplayConfig XML.
