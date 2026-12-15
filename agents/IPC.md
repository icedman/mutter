# IPC (D-Bus + socket) control and state interface — design

Status: **phase 1 implemented** (event bus, `ipc-core`, D-Bus adapter; see §11). Sockets and the remaining typed methods are still design only. Two transports share one core: **D-Bus first (reference schema), JSON socket second** (§10). Both are runtime-switchable via the `ipc` config block. Replaces Mutterland's `dbus.c` (`com.dwl.DBus`, see `agents/MUTTERLAND.md` §2) with an interface that fits this tree's plugin (`src/compositor/plugins/`): the command dispatcher (`commands.c`), the per-monitor virtual-workspace model (`layout-manager.c`, `agents/LAYOUT.md`) and the JSON config (`agents/CONFIG.md`).

Purpose: let an external **shell** (bar, launcher, OSD, scripts, `busctl`) (a) *control* the compositor and (b) *observe* its state without polling.

---

## 1. What other compositors do

| Compositor | Control | State / events | Shell ↔ compositor transport |
|---|---|---|---|
| **niri** | `Request`/`Action` JSON, one line per message, reply `Ok`/`Err` | `EventStream` request turns the connection into a feed. It **starts with the full current state** (`WorkspacesChanged`, `WindowsChanged`), then sends deltas (`WindowOpenedOrChanged`, `WindowClosed`, `WindowFocusChanged`, `WorkspaceActivated`, `ConfigLoaded`, …). Clients need no separate query. | Unix socket `$NIRI_SOCKET`, JSON lines. No D-Bus for control. |
| **COSMIC** (`cosmic-comp`) | `cosmic-toplevel-management` (activate, close, move to workspace; compositor may ignore), workspace requests in `cosmic-workspace` | `cosmic-toplevel-info` (title, app_id, state), workspace protocol | **Wayland protocols only**; panel/applets are ordinary Wayland clients. Config is `cosmic-config` files, not D-Bus. |
| **wlroots family** (Sway, Wayfire, …) | `wlr-foreign-toplevel-management` (activate/close/maximize) | same protocol | Wayland protocol; Sway additionally has i3-style IPC socket. |
| **Standard (upstream)** | — (no standard control protocol) | `ext-foreign-toplevel-list-v1` (window list), `ext-workspace-v1` (list **and** control workspaces); waybar uses both. | Wayland. Known gap: no standard way to ask which windows are on which workspace. |
| **GNOME** | extension/shell JS, private D-Bus | `org.gnome.Shell.Introspect` (running apps, windows), `org.gnome.Mutter.DisplayConfig` (monitors, serial-guarded `ApplyMonitorsConfig`) | D-Bus. Since GNOME 41 private GNOME APIs are restricted to allowed callers. |

(Hyprland's `.socket.sock` + `.socket2.sock` split — commands vs. event feed — and Sway's subscribe model are the same snapshot+events idea; recalled from general knowledge, not re-checked.)

### Lessons applied

1. **Snapshot then deltas** (niri). Clients must be able to get a consistent initial picture and then stay in sync. niri documents that updates are "usually atomic, but not always" (a window may name a workspace already removed) — we fix that with a serial (§3.3).
2. **Stable, additive schema** (niri): never rename or remove fields; clients must ignore unknown keys. D-Bus `a{sv}` dictionaries give this for free.
3. **Requests are advisory** (COSMIC): the compositor may refuse; methods return errors, never block on animations.
4. **Two audiences, two transports**: generic bars (waybar etc.) want the standard Wayland protocols (`ext-foreign-toplevel-list`, `ext-workspace`); our own shell and scripts want rich state + control. D-Bus is the right transport for the latter here: introspection, `busctl`/`gdbus monitor` debugging, bus-name activation, per-user auth, and GDBus is already a Mutter dependency — a niri-style socket would add a custom parser and no discovery. The Wayland protocols are a **later, separate** track (§8); D-Bus must not depend on them.
5. **Don't duplicate Mutter**: monitor layout/config is already `org.gnome.Mutter.DisplayConfig`; we expose only the monitor *identity* needed to address workspaces (connector name), not a second display-config API.

---

## 2. What was wrong with `com.dwl.DBus`

Kept in this list so the new code doesn't repeat it.

- Window ids are **hex strings** parsed with `strtol`; every method does an O(n) list scan copy-pasted six times; "not found" silently returns success.
- `Count` skips *top-level* windows (inverted condition) so it counts the wrong set; `Message` is a demo property.
- `GetWindows` builds JSON by hand and emits a trailing/missing comma when the last window is skipped → invalid JSON.
- Calls `meta_workspace_activate` / `meta_window_change_workspace_by_index` directly. **In this tree managed windows are sticky and hidden by minimizing; Mutter workspaces are not the user-visible workspaces** (`layout-manager.h`), so these calls are wrong and must go through the layout manager.
- Calls `layout_workspace()` (feature-to-feature call), `g_print` per method, `malloc` without init, `g_free` on `const gchar *`, signal emission with no serial, `Exec`-equivalent power with no gate.
- One flat interface, no versioning, no errors beyond `UNKNOWN_METHOD`.

---

## 3. Design

### 3.1 Names

| | Value |
|---|---|
| Bus | session |
| Well-known name | `org.mutterland.Compositor` |
| Object path | `/org/mutterland/Compositor` |
| Interface | `org.mutterland.Compositor1` (version in the name; a breaking change makes `…2`, both may be served for a while) |

Renames `com.dwl.DBus` (open question from MUTTERLAND.md §7, resolved here: nobody depends on it). Name is requested with `G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE`; if lost, log once and keep running (D-Bus is optional, never fatal).

Single object, single interface. Per-window objects (ObjectManager style) were rejected: a tiler churns windows constantly and shells want one coherent snapshot, not N round trips.

### 3.2 Schema conventions

- **Window id**: `t` = `meta_window_get_id()`. Never reused within a session. (Replaces hex strings.)
- **Workspace address**: `(s output, u index)` — `output` is the **1-based monitor index as a decimal string** (`"1"`, `"2"`; the same numbering as `focusMonitor <N>`; Mutter's public API has no index→connector lookup, so connector names are not exposed yet), `index` **1-based**, matching the user-facing `workspace <N>` command. Empty output means "global" (see §11, layout off).
- **Structured values are `a{sv}`** (unknown keys ignored by clients, new keys added freely). Only trivially stable things are positional.
- Window dict keys (all optional except `id`):

| key | type | notes |
|---|---|---|
| `id` | `t` | |
| `title` | `s` | |
| `app_id` | `s` | `meta_window_get_wm_class()` for Wayland app_id |
| `pid` | `u` | |
| `output` | `s` | connector |
| `workspace` | `u` | 1-based, per `output` |
| `focused` `floating` `fullscreen` `maximized` `urgent` `minimized` | `b` | `floating` = out of the tiling tree |
| `geometry` | `(iiii)` | frame rect x,y,w,h |

- Workspace dict: `output s`, `index u`, `active b`, `mode s` (`tiling`/`floating`), `focused b`. There is no `windows` list: membership is derived from windows (this keeps references one-way, window → output/workspace, so a client has always heard of everything an event names).
- **Join rule**: a window is on workspace `W` iff `W.index == window.workspace` and either `W.output == ""` or `W.output == window.output`. (Layout off: windows carry output `"1"`, workspaces carry `""`.)
- Output dict: `name s`, `index u`, `geometry (iiii)`, `work_area (iiii)` (monitor minus struts; `meta_layout_manager_get_work_area`), `active_workspace u`, `focused b`.

### 3.3 State sync: serial instead of an event stream

D-Bus already multicasts signals, so there is no "stream request". The niri guarantee (no drift) is obtained with a monotonic **`Serial`** (`t`) that increments on every state change:

- Every signal carries the serial *after* the change.
- `GetState()` returns the serial it was computed at.

Client recipe: subscribe to signals → call `GetState()` → drop any queued signal with `serial <= state.serial` → apply the rest. No missed or double-applied update, and no "window references a deleted workspace" window: events within one compositor operation (e.g. move window to workspace = `WindowChanged` + `WorkspaceChanged`) are emitted back-to-back in the same main-loop iteration with consecutive serials, after the model is already consistent.

### 3.4 Interface (introspection XML sketch)

```xml
<node>
 <interface name="org.mutterland.Compositor1">

  <!-- Control -->
  <method name="Dispatch">                 <!-- same strings as bindings[].dispatch -->
    <arg type="s" name="command" direction="in"/>
  </method>
  <method name="FocusWindow">     <arg type="t" name="id" direction="in"/></method>
  <method name="CloseWindow">     <arg type="t" name="id" direction="in"/></method>
  <method name="MoveWindowToWorkspace">
    <arg type="t" name="id"/><arg type="s" name="output"/><arg type="u" name="index"/>
    <arg type="b" name="follow"/>          <!-- all direction="in" -->
  </method>
  <method name="SetWindowGeometry">        <!-- floating windows only, else Error.NotFloating -->
    <arg type="t" name="id" direction="in"/><arg type="(iiii)" name="rect" direction="in"/>
  </method>
  <method name="SetWindowFloating">
    <arg type="t" name="id" direction="in"/><arg type="b" name="floating" direction="in"/>
  </method>
  <method name="SwitchWorkspace">
    <arg type="s" name="output" direction="in"/><arg type="u" name="index" direction="in"/>
  </method>
  <method name="QuitApp">         <arg type="s" name="app_id" direction="in"/></method>
  <method name="ReloadConfig"/>

  <!-- State -->
  <method name="GetState">
    <arg type="t"          name="serial"     direction="out"/>
    <arg type="aa{sv}"     name="windows"    direction="out"/>
    <arg type="aa{sv}"     name="workspaces" direction="out"/>
    <arg type="aa{sv}"     name="outputs"    direction="out"/>
  </method>

  <!-- Events (serial first) -->
  <signal name="WindowOpened">       <arg type="t"/><arg type="a{sv}"/></signal>
  <signal name="WindowChanged">      <arg type="t"/><arg type="t" name="id"/><arg type="a{sv}" name="changed"/></signal> <!-- only changed keys -->
  <signal name="WindowClosed">       <arg type="t"/><arg type="t" name="id"/></signal>
  <signal name="FocusChanged">       <arg type="t"/><arg type="t" name="id"/></signal>                                   <!-- 0 = none -->
  <signal name="WorkspaceChanged">   <arg type="t"/><arg type="a{sv}" name="workspace"/></signal>                          <!-- created/removed(`removed`=true)/activated/mode -->
  <signal name="OutputsChanged">     <arg type="t"/><arg type="aa{sv}"/></signal>
  <signal name="ConfigReloaded">     <arg type="t"/><arg type="b" name="ok"/></signal>
  <signal name="Idle">               <arg type="t"/><arg type="b" name="idle"/></signal>

  <property name="Version"  type="u"  access="read"/>   <!-- schema revision of Compositor1 -->
  <property name="Serial"   type="t"  access="read"/>
  <property name="Features" type="as" access="read"/>   <!-- e.g. "layout","gestures","layer-shell","exec" -->
  <property name="ExecAllowed" type="b" access="read"/>
 </interface>
</node>
```

Notes:

- `Dispatch` is the single escape hatch and reuses `meta_commands_dispatch()`, so every new command (CONFIG.md "commands" table) is automatically reachable over D-Bus. Typed methods exist only where an **explicit window id** is needed, which the focus-relative command set cannot express.
- `Features` replaces compile-time guessing: shells adapt to what's enabled (layout off ⇒ no `SwitchWorkspace`).
- `PropertiesChanged` (standard) is emitted for `Serial`/`Features`; shells that only want "something changed" can watch it.
- The old `Message`/`Count`/`WorkspacesCount` properties are dropped (counts derivable from `GetState`).

### 3.5 Errors

Registered domain `org.mutterland.Error.*` via `g_dbus_error_register_error_domain`: `NotFound` (unknown window/output/workspace), `InvalidArgs`, `Disabled` (feature off, e.g. layout), `NotFloating`, `Denied` (exec gate), `Failed`. Methods **never** report success for a no-op.

### 3.6 Security

The session bus is already a per-user boundary, but `Dispatch "exec …"` is arbitrary code execution for anything that can reach the bus name (sandbox apps with `--talk-name`, malicious session processes). Therefore:

- `exec` via IPC (any transport) is **denied unless** `"ipc": { "allow_exec": true }`. All other commands are allowed. `meta_commands_dispatch` needs a `flags` argument (or a `meta_commands_dispatch_restricted`) so the gate lives in one place rather than string-matching in the D-Bus layer.
- Method arguments are validated (ids exist, ranges, no unbounded strings into logs). Properties are read-only.
- No private-API allow-listing à la GNOME ≥41 is attempted; document that Flatpak apps need explicit `--talk-name=org.mutterland.Compositor`.

---

## 4. Implementation plan in this tree

New: `src/compositor/plugins/ipc-core.{c,h}` + `ipc-dbus.{c,h}` (socket adds `ipc-socket.{c,h}` in phase 3; see §10). Same pattern as the other features: `MetaIpc *meta_ipc_new (MetaPlugin *)` / `_free` (instantiates the enabled transports), created in `default.c` `start()` next to `meta_layout_manager_new()`, freed in the same teardown path. Added to `meson.build` sources (json-glib is only needed by the socket transport and is already a dependency of the plugin; gio comes via glib_dep).

Config (`plugin-config.c`, read once at start like the others):

```json
"ipc": { "dbus": true, "socket": false, "allow_exec": false }
```

`allow_exec` is shared by all transports. Default for `dbus`: **on** (read-only state is harmless; control is gated per §3.6) — see open questions. `socket` defaults off until phase 3 lands.

### 4.1 Where events come from

The model today lives in `layout-manager.c` and `default.c`; there is no notification mechanism, and features must not call each other (`MUTTERLAND.md` §3.3). Add a tiny internal bus, `plugin-events.{c,h}`:

```c
typedef enum { META_PLUGIN_EVENT_WINDOW_OPENED, …_CHANGED, …_CLOSED, …_FOCUS,
               …_WORKSPACE, …_OUTPUTS, …_CONFIG, …_IDLE } MetaPluginEventType;
guint meta_plugin_events_connect (cb, data);     /* listener */
void  meta_plugin_events_emit    (type, MetaWindow *, const char *output, guint index);
```

Producers:

| Event | Source |
|---|---|
| opened/closed | `default.c` map / destroy hooks; `window-created`/`unmanaged` on the display |
| focus | `notify::focus-window` on the display (already used by `layout-manager.c:2288`) |
| changed | `notify::title`, `notify::urgent`, `notify::fullscreen`, `notify::minimized`, size/position-changed on windows the plugin tracks; floating/workspace/output changes from the layout manager |
| workspace / mode | layout manager (`workspace`, `move_window_to_workspace`, `set_mode`, `toggle_floating`, monitor moves) — emit **after** the tree is updated |
| outputs | `monitors-changed` |
| config | config reload (when implemented), idle watch |

D-Bus is just one subscriber (a Wayland-protocol bridge, §8, would be another). Coalesce `WindowChanged` for one window within an idle callback to avoid chatter during interactive resize; geometry changes are rate-limited (e.g. one per frame at most, none while a layout animation runs, one final after).

### 4.2 Handlers

- Resolve window by id through a `GHashTable<guint64, MetaWindow*>` built from `meta_display_list_all_windows()` once per call, via one helper `lookup_window()` returning `NotFound` — not copy-pasted loops.
- Workspace / monitor / mode methods call `meta_layout_manager_*` (with `index-1`); if `meta_layout_manager_get() == NULL` return `Disabled`. **Never** call `meta_workspace_activate` for user-visible workspaces.
- `SetWindowGeometry`: allowed only for windows outside the tiling tree (use `meta_layout_manager_get_float_rect`'s sibling, or check floating); otherwise `NotFloating`. This avoids fighting the tiler (the old `MoveWindow`/`ResizeWindow` would be undone on the next layout pass).
- `FocusWindow` = `meta_window_activate(w, meta_display_get_current_time_roundtrip())` (as `commands.c:120`), which also makes the layout manager spill workspaces correctly via its focus handler.
- `CloseWindow` = `meta_window_delete` (no forced raise/focus like the old code).
- `GetState` serialises with `GVariantBuilder` (no hand-built JSON); filter with the same "top-level" predicate the tiler uses (normal window, no transient parent, not skip-taskbar) so panels/layer-shell surfaces are not listed as windows. Layer-shell surfaces are exposed separately later if wanted.
- Logging via `g_debug` only.

### 4.3 Lifetime

`g_bus_own_name` on `G_BUS_TYPE_SESSION`; register the object in the bus-acquired callback; keep the registration id and unregister in `_free`; emit signals only when `connection != NULL`. Handlers run in the main context — no locking needed. Nested devkit runs (`agents/test-run.sh`) share the user's session bus with the real shell: if the name is taken, log and skip rather than fighting; allow `MUTTER_DBUS_NAME` override (suffix) for tests.

---

## 5. Old → new mapping

| `com.dwl.DBus.Interface` | `org.mutterland.Compositor1` |
|---|---|
| `FocusWindow(s hex)` | `FocusWindow(t)` |
| `CloseWindow(s)` | `CloseWindow(t)` |
| `MoveWindow(s,i,i)` / `ResizeWindow` | `SetWindowGeometry(t,(iiii))` (floating only) |
| `MoveWindowToWorkspace(s,i)` | `MoveWindowToWorkspace(t,s,u,b)` |
| `SwitchWorkspace(i)` | `SwitchWorkspace(s,u)` |
| `QuitApp(s)` | `QuitApp(s)` — now closes **all** windows of the app, returns `NotFound` if none |
| `GetWindows() → s(JSON)` | `GetState()` |
| `WindowFocused/Opened/Closed(s JSON)` | `FocusChanged / WindowOpened / WindowClosed` (+serial) |
| `Message`, `Count`, `WorkspacesCount` | removed |
| — | `Dispatch`, `SetWindowFloating`, `ReloadConfig`, `WorkspaceChanged`, `OutputsChanged`, `Features`, `Serial` |

---

## 6. Testing

- Add `agents/test-ipc.sh` (same style as `test-layout*.sh`): launch nested per `agents/test-run.sh` with a private bus (`dbus-run-session`) so it can't collide with the host shell; then
  - `gdbus introspect` matches the XML;
  - `gdbus monitor` + spawn/close a client → `WindowOpened`/`WindowClosed` with increasing serials;
  - `GetState` serial ≥ last signal serial; reconcile recipe reproduces `GetState`;
  - error cases: bad id → `NotFound`, `Dispatch "exec true"` → `Denied`, `SetWindowGeometry` on tiled → `NotFloating`, layout disabled → `Disabled`.
- Pure-GLib unit test for the `GVariant` serialisers (no compositor), registered like `layout-tests` in `meson.build`.

## 7. Phases

1. `plugin-events` + `ipc-core` + `ipc-dbus` with `GetState`, signals, `Dispatch`, `FocusWindow`, `CloseWindow`; `test-ipc.sh` (D-Bus half).
2. Remaining typed methods, error domain, `allow_exec` gate in the dispatcher, config block, `CONFIG.md` + `MUTTERLAND.md` updates.
3. JSON socket transport (§10).
4. Wayland-protocol bridge (§8), optional.

## 8. Later: standard Wayland protocols for stock bars

Independent of D-Bus, as further subscribers of `plugin-events`:

- `ext-foreign-toplevel-list-v1` (window list, no control) — lowest effort, covers waybar's taskbar and others; `wlr-foreign-toplevel-management` only if a target client needs it (it is what adds activate/close).
- `ext-workspace-v1` (list **and** control) mapped onto *per-monitor virtual workspaces*: one workspace group per output, matching the model; `activate` → `meta_layout_manager_workspace`.
- Native Wayland global creation follows the pattern of `layer-shell.c` / `xdg-decoration.c` (`wayland_server_dep`).

These expose less than D-Bus (no floating/mode/geometry control), by design.

## 9. Open questions

- `ipc.dbus` default on vs. off (the layout system is off by default; state is harmless but control changes behaviour).
- Socket path naming and whether to also honour `$NIRI_SOCKET`-style env discovery for existing tooling (not planned).
- Keep a compatibility shim exporting `com.dwl.DBus` for old scripts, or hard-break? (Recommended: hard-break; the surface is small and was never stable.)
- Should layer-shell surfaces / panels appear in `GetState` (as `kind: "layer"` windows) for shells that want to know about each other?
- Keybinding-originated "events" (`idle`, custom media keys in MUTTERLAND.md) — expose as `Idle` signal only, or a generic `Event(s name)` signal bindings can emit?

## 10. Socket transport (phase 3, built: see §12)

Why: works without a session bus (tty, minimal sessions), trivially scriptable (`socat`), simple always-open event feed, niri/Hyprland-style tooling. It is a thin adapter over the same core, **not** a second API.

**Architecture** — split so transports stay thin:

```
plugin-events ─┐
               ├─► ipc-core  (state model, serial, GetState, handlers, errors, exec gate)
               │      ├─► ipc-dbus.c    (GDBus; reference schema)
               │      └─► ipc-socket.c  (GSocketService + JSON)
```

`ipc-core` exposes handlers taking/returning `GVariant` (the §3 schema). `dbus-service.{c,h}` in §4 becomes `ipc-core` + `ipc-dbus`. Transports only marshal; they never touch the layout manager or Meta API.

**Socket**
- Path `$XDG_RUNTIME_DIR/mutterland-$WAYLAND_DISPLAY.sock`, mode 0600, created with `GSocketService` + `GUnixSocketAddress` (GIO only, no new deps). Unlinked on free; stale socket from a crashed instance is replaced.
- Peer check with `SO_PEERCRED`: uid must equal ours.
- Exported to clients the plugin launches (`exec`, autostart) as `MUTTERLAND_SOCKET`.
- Framing: newline-delimited JSON, one request per line.
  - Request: `{"id":1,"method":"FocusWindow","params":[42]}` — `method`/`params` are exactly the D-Bus method names and argument tuples.
  - Reply: `{"id":1,"ok":<value>}` or `{"id":1,"err":{"code":"NotFound","message":"…"}}` (codes = §3.5 names).
  - `{"method":"Subscribe"}` turns the connection into a feed: first an event with the full state (`{"event":"State","serial":N,…}`), then one JSON line per signal (`{"event":"WindowChanged","serial":N,…}`). Event names, payloads and serials are identical to the D-Bus signals, so the same client recipe applies and the snapshot needs no separate request (niri model).
- Conversion uses json-glib `json_gvariant_serialize()` / `json_gvariant_deserialize()` against the method's expected signature, so the GVariant schema is the single source of truth. `a{sv}` maps to JSON objects; `(iiii)` to 4-arrays.
- Unknown keys/events are ignored by clients; unknown methods → `InvalidArgs`-style error, connection stays open. Request lines are length-capped (e.g. 64 KiB); a slow subscriber is dropped when its write queue passes a cap rather than stalling the compositor.

**Drift prevention:** one shared scenario test (`agents/test-ipc.sh`) runs the same operations over `gdbus` and `socat` and diffs the resulting state and event sequences.

---

## 11. Phase 1 as built

Files: `plugin-events.{c,h}`, `ipc-core.{c,h}`, `ipc-dbus.{c,h}`; additive changes in `layout-manager.{c,h}` (read-only getters, `LAYOUT_CHANGED` emits), `commands.{c,h}` (`meta_commands_dispatch_full` + `META_COMMAND_FLAG_NO_EXEC`), `default.c` (create/free), `meson.build`. Test: `agents/test-ipc.sh [layout|nolayout]` (headless, private bus; asserts serial monotonicity, GetState/last-signal serial equality, error names, `floating`/`layout` presence, no unannounced ids, no CRITICALs; exits non-zero on failure; `ANIM=1` keeps animations on). Known unrelated: with layout off and animations off, stock `default.c` `switch_workspace` logs CRITICALs.

Deviations from the sketch above, all deliberate:

- **Events are produced by diffing, not emitted at each source.** `plugin-events` carries only a payload-less `LAYOUT_CHANGED`; the core also watches Mutter signals (`window-created`, per-window `notify`/`position-changed`/`size-changed`/`unmanaged`, `notify::focus-window`, `workareas-changed`, `monitors-changed`, workspace manager add/remove/active). Any of them marks the core dirty; an idle callback recomputes a snapshot and diffs it against the last one, emitting `OutputsChanged`, `WorkspaceChanged`, `WindowOpened`/`WindowChanged` (changed keys only), `FocusChanged`, `WindowClosed` with consecutive serials. Missing an emit point can therefore not cause drift, only delay.
- **`GetState` flushes first**, so its serial equals the serial of the last emitted event and the client recipe in §3.3 is exact.
- **Event order within a flush:** outputs, added/changed workspaces, opened/changed windows, focus, closed windows, removed workspaces. Events only reference things announced earlier (windows → output/workspace, never back), and a workspace outlives its windows. `FocusChanged` with id `0` means no focus. `WorkspaceChanged` carries the full workspace dict, `WindowChanged` only the changed keys.
- **Signal volume** (layout on, animations on and off): opening two tiled windows, a workspace switch each way and closing one produced ~25 signals in both runs, so animations don't flood. The geometry rate limit sketched in §4.1 is **not built**; interactive resize can still emit one geometry change per idle flush.
- Per-window watching is limited to the serialised properties (`title`, `wm-class`, `fullscreen`, maximize, `minimized`, `urgent`, `skip-taskbar`, `window-type`, `main-monitor`) plus `position/size/workspace-changed`.
- **Serial is not change-notified** (`PropertiesChanged` would double the traffic); every signal carries it.
- **Layout off** (the default): `workspace`/`output` come from Mutter's global workspaces and the window's monitor; workspace entries have `output ""` and `mode "floating"`; the `floating` key is omitted; `Features` lacks `"layout"`. Windows not (yet) owned by the layout manager also omit `floating`, so it may appear in a later `WindowChanged`.
- **Implemented methods:** `GetState`, `Dispatch`, `FocusWindow`, `CloseWindow`, `QuitApp` (phase 1); `SwitchWorkspace(s output, u index)`, `MoveWindowToWorkspace(t id, s output, u index, b follow)`, `SetWindowGeometry(t id, (iiii))`, `SetWindowFloating(t id, b)`, `ReloadConfig()` (phase 2). `output ""` means "the focused monitor" (switch) or "the window's current monitor" (move); indices are 1-based. Without the layout system, switch/move act on Mutter's global workspaces, `SetWindowFloating` returns `Disabled`, and `SetWindowGeometry` works on any window. With layout on, `SetWindowGeometry` on a tiled window returns `NotFloating`; it also leaves fullscreen/maximized first. Errors: unknown window/output/workspace → `NotFound`, index 0 or non-positive size → `InvalidArgs`. The `exec` gate (`ipc.allow_exec`, default off) ships with `Dispatch`.
- **`ReloadConfig`** has no global hot-reload to trigger (only the `background` section reloads, via its file monitor). It re-reads `ipc.allow_exec` and emits the plugin event `CONFIG_RELOADED`, which makes the wallpaper reapply immediately, then signals `ConfigReloaded(serial, ok)`. `ok` is false if there is no usable config file; previous values are kept in that case. Bindings, layout and gestures still need a restart.
- Not yet: the `Idle` signal, signal-level removal of virtual workspaces (only Mutter-workspace removal is detected), the geometry rate limit, `connector` key on outputs.
- **IPC is on by default** (`ipc.dbus` defaults to `true`; this resolves the §9 question provisionally). A session therefore owns `org.mutterland.Compositor` and accepts `Dispatch` from any session-bus client, minus `exec` (`ipc.allow_exec`). Documented in CONFIG.md.
- **Output ids** are the 1-based monitor index as a string. This will not change to a connector name (that would break clients); a separate `connector` key will be added later and `output` stays as is. Indices reshuffle when monitors are plugged/unplugged, so the coming `SwitchWorkspace(output, …)` must be called with a fresh `GetState`/`OutputsChanged` in hand.
- `MUTTER_IPC_DBUS_NAME` overrides the bus name (tests / nested runs next to a real session).
- Known limitation: `GetState`/property reads call `flush()`; a transport listener must not call back into `meta_ipc_call` from inside an event callback.


## 12. Phase 3 as built (socket transport)

`ipc-socket.{c,h}`, ~400 lines, GIO only. Enabled with `"ipc": {"socket": true}` (independent of `dbus`; either, both, or — if both are off — no IPC object at all). Test: `agents/test-ipc.sh` runs the socket next to D-Bus and checks that the **socket feed carries exactly the same event names and serials as the D-Bus signals** (the drift check), plus the error codes.

Wire format as designed in §10, with these specifics:

- Request `{"id":<any>,"method":"Name","params":[…]}`; `params` is the D-Bus argument tuple as a JSON array and is converted with `json_gvariant_deserialize()` against the method's signature (`meta_ipc_method_signature()` in the core). `id` is optional and echoed back verbatim.
- Reply `{"id":…,"ok":<result tuple as array>}` (`[]` for methods without results; `GetState` → `[serial, windows, workspaces, outputs]`) or `{"id":…,"err":{"code":"NotFound","message":"…"}}`. Codes are the short names of §3.5 (`NotFound`, `InvalidArgs`, `Disabled`, `NotFloating`, `Denied`, `Failed`). Bad JSON, wrong argument types and unknown methods are `InvalidArgs`; the connection stays open.
- `{"method":"Subscribe"}` replies `ok: []`, then sends `{"event":"State","serial":N,"data":[windows,workspaces,outputs]}` followed by one line per signal: `{"event":"WindowChanged","serial":N,"data":[id,{changed…}]}`. `data` is the signal's arguments after the serial. `a{sv}` values become JSON objects (variant types are dropped; `uint64` ids are plain numbers, `(iiii)` is a 4-array).
- Plain requests may be mixed with a subscription on the same connection.
- Security: socket mode 0600 in `$XDG_RUNTIME_DIR` (0700), `SO_PEERCRED` uid must equal the compositor's, else the peer is dropped. A socket file at the path is replaced only if nothing answers on it (stale); if a live instance answers, the socket transport is disabled with a warning instead. The default name uses the compositor's own Wayland display name (not the environment, which may be a parent session's when nested). A compositor killed by SIGTERM may leave the file behind; the next start replaces it.
  Also: the path is `unlink`ed on shutdown. Same `exec` gate as D-Bus.
- Robustness: request lines are capped at 64 KiB (connection closed beyond that); each client has a 1 MiB output queue and is dropped (with a warning) if it falls behind, so a stuck subscriber cannot stall the compositor or grow memory. A half-closed peer (`echo … | socat`) gets its reply, and a subscriber stays subscribed.
- `MUTTER_IPC_SOCKET` overrides the path; the path is exported as `MUTTERLAND_SOCKET` to processes the compositor launches.

Checked by hand (not part of `test-ipc.sh`): default path naming, `{"dbus":false,"socket":true}` (bus name not owned, socket works), a second instance refusing a live socket. Not covered: the oversize-line and slow-subscriber drops, the uid check (needs a second user), stale-socket replacement.

---

Sources consulted: niri IPC docs and `niri-ipc` crate (`Event` enum) — <https://niri-wm.github.io/niri/IPC.html>, <https://docs.rs/niri-ipc/latest/niri_ipc/enum.Event.html>; COSMIC protocols (`cosmic-toplevel-info/management`) — <https://wayland.app/protocols/cosmic-toplevel-info-unstable-v1>, <https://wayland.app/protocols/cosmic-toplevel-management-unstable-v1>, <https://deepwiki.com/pop-os/cosmic-comp/7-wayland-integration>; <https://wayland.app/protocols/ext-workspace-v1>, <https://wayland.app/protocols/ext-foreign-toplevel-list-v1>, <https://wayland.app/protocols/wlr-foreign-toplevel-management-unstable-v1>, <https://gitlab.freedesktop.org/wayland/wayland-protocols/-/issues/193>; GNOME `org.gnome.Shell.Introspect` / `org.gnome.Mutter.DisplayConfig` XML at sources.debian.org. Findings come from search summaries, not a full read of each spec.

## 13. Phase 4 as built (Wayland protocol bridge)

Config: `ipc.wayland` (default **false**; startup only). Publishing the window
list to every Wayland client exposes titles and app ids, so it is opt-in. The
IPC core is created when only `wayland` is on.

Both adapters consume the core like any other transport: a baseline from
`GetState`, then `meta_ipc_add_listener` events. Sources:
`ipc-wayland-toplevel.c`, `ipc-wayland-workspace.c`, API in `ipc-wayland.h`.

- **ext-foreign-toplevel-list-v1** (v1). One handle per (list, window);
  `identifier` is `mutterland-<window id>`; `title`/`app_id` changes send both
  plus `done`; `WindowClosed` sends `closed`; `stop` sends `finished`.
  No control requests exist in this protocol; use D-Bus/socket for that.
- **wlr-foreign-toplevel-management-unstable-v1** (v3, XML copied from
  wlroots into `src/wayland/protocol/`, private like layer-shell). What
  `wlr/taskbar` in waybar and most docks use. `title`, `app_id`, `output_enter`
  (the client's `wl_output` of the window's monitor, re-synced on
  `OutputsChanged`), `state` (maximized, minimized, activated, fullscreen),
  `done`, `closed`. Requests: `activate` and `close` go through the core's
  `FocusWindow`/`CloseWindow`; `set/unset_minimized|maximized|fullscreen` call
  Mutter directly, like the keybinding commands. `set_rectangle` is accepted
  and ignored. Exactly one window is activated at a time. In layout mode,
  minimizing a window on an *inactive* virtual workspace is not seen as a user
  minimize (the layout already hides it by minimizing).
- **ext-workspace-v1** (v1). One group per output (layout off: one group for
  everything); workspace `id` is `"<output>/<index>"`, `name` is the index,
  `coordinates` is `[index-1]`, `state` has `active`, capability is `activate`
  only. `activate` is queued and applied on `commit` through the core's
  `SwitchWorkspace`; `deactivate`, `assign`, `remove`, `create_workspace` are
  ignored. Groups get `output_enter` for the client's `wl_output`s and are
  re-synced on `OutputsChanged`.
- **Limitations:** a `wl_output` bound after the manager is not announced to
  the group until the next workspace/output event; changing `ipc.wayland`
  needs a restart.
- **`done` is atomic.** A switch is two core events (old off, new on); the
  adapter applies them to its model and sends one update per idle, so a
  client never renders zero or two active workspaces on an output.
- **Layout off:** `activate` works (Mutter workspaces, one group). With
  animations disabled it hits the stock `default.c` `actor_animate` CRITICAL,
  so the nolayout test keeps animations on.
- **Untested:** the bridges' `_free()` paths. Mutter does not dispose the
  plugin on SIGTERM, so the shutdown check only proves a clean exit.
- **Tests:** `agents/test-ipc-wayland.sh [layout|nolayout]` builds
  `agents/tools/ipc-wayland-client.c` and checks initial state, live
  open/rename/close, activate, `done` atomicity, a killed client and shutdown
  with a connected client. It re-execs itself under a private
  `dbus-run-session`, never the caller's bus.

## 14. i3/sway compatibility socket (as built)

`ipc.i3: true` serves the i3/sway binary protocol (`i3-ipc` magic, native-endian
length and type) on `$XDG_RUNTIME_DIR/mutterland-i3-<display>.sock`
(`MUTTER_IPC_I3_SOCKET` overrides; 0600, same-uid only, 64 KiB payload cap). It
is a transport over the same core: `ipc-i3.c` keeps a model fed by core events.
`SWAYSOCK` and `I3SOCK` are exported to launched clients and, with
`import_env`, to the systemd/D-Bus activation environment (skipped when a
`MUTTER_IPC_*SOCKET` override is set).

- **Served:** `get_workspaces`, `get_outputs`, `get_tree`, `get_version`,
  `subscribe` (`workspace`, `window`, `output`), `run_command`; stubs for
  marks, bar config, binding modes/state, config, inputs, seats, tick, sync.
  Unknown types get an empty-array reply.
- **Outputs** are named by connector (`Meta-0`, `DP-1`, ...), the same name
  clients see as `wl_output.name`; waybar matches on it.
- **Workspaces** are named by their number (`"1"`..`"n"`). In layout mode each
  output has its own set, so names repeat across outputs; bars that filter by
  output (waybar default, polybar `pin-workspaces`) are fine, `all-outputs`
  shows duplicates. A bar click can't name its output, so `workspace N` applies to
  the monitor under the pointer (where the clicked bar is), not the focused
  window's monitor. `workspace next/prev` use the focused monitor.
  Without the layout system, all workspaces are listed under the first output.
- **Tree:** root, outputs, workspaces, windows (tiled in `nodes`, floating in
  `floating_nodes`). Synthetic ids (root/output/workspace) are in the top of the
  int32 range because waybar reads ids with `asInt`.
- **`run_command`:** `workspace [--no-auto-back-and-forth] [number] N`,
  `workspace next|prev[_on_output]`, `[con_id=N] focus|kill`, `focus
  left|right|up|down`, `fullscreen`, `floating`, `move container to workspace
  N`, `exec` (needs `allow_exec`), `reload`; `;` chains. Anything else:
  `{"success":false,"error":...}`.
- **waybar quirk:** it compares the subscribe reply byte for byte with
  `{"success": true}` (a space after the colon), so that one is not
  generated by the JSON writer.
- **polybar:** finds its socket only by running `i3 --get-socketpath`, not from
  the environment. Put `agents/tools/i3` (a small shim printing `$I3SOCK`) in
  `PATH`. Polybar is X11-only, so it runs under Xwayland. Run headless under
  autostart it found the socket and read workspaces/outputs without errors;
  what it draws, and clicking, were not checked.
- **Tests:** `agents/test-ipc-i3.sh` (private bus, two monitors, Python client):
  framing, outputs/workspaces/tree, window and workspace events (one focus event
  per switch), commands, `exec` denial, oversize and bad-magic disconnects.
  Real waybar (`sway/workspaces`, `sway/window`) was run headless against it
  without errors (it needed the exact subscribe reply and int32 ids); no screenshot (no screencopy headless), so button rendering
  itself is unverified.
- **Not done:** `mode` events, marks, `binding`/`shutdown`/`tick` events,
  `workspace back_and_forth`, named workspaces.
