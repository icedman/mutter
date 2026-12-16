# SESSION-LOCK — `ext-session-lock-v1` for Mutter (in-tree, plugin-hosted)

Status: **steps 1–7 of §7 done** (step 7: `agents/test-session-lock.sh` + `agents/tools/session-lock-client.c`, headless, 35 checks pass, now also input confinement via RemoteDesktop injection (victim window loses focus, gets no keys/clicks, keybinding and IPC Dispatch refused while locked, controls prove they work unlocked): policy off, lock/locked/unlock, surfaces per output, second lock -> finished, orphan takeover, invalid_unlock/duplicate_output/invalid_destroy, shutdown while locked; also fixed missing META_EXPORTs that kept the plugin from loading; NOT covered by tests: pixel contents, clipboard/DnD confinement, hotplug, logind, sandbox policy; known: exiting while locked logs ~5 clutter criticals (grab dismissed in the seat finalizer after devices are gone)) (step 6: plugin-side logind in `session-lock-logind.c` — `SetLockedHint` follows lock state; logind `Lock` signal and `PrepareForSleep(true)` spawn the locker from `$MUTTER_SESSION_LOCK_COMMAND` or config `session_lock.command`; sleep delay inhibitor released once `locked`; logind `Unlock` ignored on purpose; idle-inhibit not consulted since there is no plugin idle watch yet; untested against real logind) (global per `MUTTER_SESSION_LOCK` = `on`/`restricted`/`off`; lock state machine with orphan handling; black lock group per monitor, window groups hidden, `locked` sent after every stage view has painted it; lock surfaces via the external-shell role with configure/ack/commit validation, stacked at layer TOP+2 above a blank group; input confined via a plugin event handler; commands, IPC (except `GetState`), gestures, compositor keybindings and layer-shell focus gated on `meta_session_lock_is_active()`; D-Bus `Locked` property; builds clean, not runtime-tested). `restricted` reuses the layer-shell client capability since the tree has no sandbox detection. Step 5: monitors-changed rebuilds the blanks and reconfigures/closes surfaces; per-window screencast streams read window actors directly (verified in `meta-screen-cast-window-stream-src.c`), so a small generic core hook `meta_compositor_set_capture_restricted()` makes them emit black frames while locked (streams keep running); monitor/area/virtual streams capture the stage and see the lock overlay; mutter has no screenshot code of its own.  Known gaps in step 4: a popup/DnD handler attached on top of ours after locking is not cancelled (its keyboard focus bypasses the chain), no `Locked` property-changed signal, no clipboard test yet. Follows the same approach as `agents/LAYER_SHELL.md` and `agents/XDG-DECORATION.md`: the protocol lives in the in-tree default plugin and Mutter core only gains small, generic hooks where the plugin cannot do the job on its own.

Mutterland (`agents/MUTTERLAND.md`) is reference only. It has no lock feature; nothing here depends on it.

## 0. Placement decision

**Like layer-shell, this should ideally be implemented in the plugin**, not in core:

| Piece | Location | Why |
|---|---|---|
| Protocol (`ext_session_lock_manager_v1`, `ext_session_lock_v1`, `ext_session_lock_surface_v1`) | **`src/compositor/plugins/session-lock.c/.h`** (new, hosted by `default.c` like `layer-shell.c` / `xdg-decoration.c`) | Only advertise a lock where the compositor really enforces one; zero impact on GNOME Shell, which has its own screen shield and loads its own plugin |
| Surface role | `MetaWaylandExternalShellRole` (already exists, see `agents/LAYER_SHELL.md` §0) | Lock surfaces are another "external shell" role: the plugin owns the protocol, core owns the `MetaWindow`/surface plumbing |
| Visual lockout (hide everything else, blank outputs) | plugin: a top-level lock actor group over the stage | Visual policy, same class as the map/minimize effects in `default.c` |
| Input confinement | plugin, `meta_wayland_input_attach_event_handler` (§3.3) | The Wayland event-handler stack already provides exclusive focus; no core change |
| Lock state to logind (`LockedHint`) | plugin | Optional, see §5 |

Core changes should stay minimal and generic. Currently expected: none for input (§3.3); only the stack-layer override that layer-shell already needs (`agents/LAYER_SHELL.md` §1.8), plus optionally exposing the sleep signal (§3.5).

Protocol XML wiring (the only `src/meson.build` change, in the protocol table near `['ext-workspace', 'staging', 1, ]`):

```meson
  ['ext-session-lock', 'staging', 1, ],
```

The system `wayland-protocols` package ships `staging/ext-session-lock/ext-session-lock-v1.xml`. The plugin already links `wayland_protocol_sources + wayland_protocol_server_headers`.

## 1. Current state in this tree

- **Not supported.** Nothing in `src/`, `meson.build` or the protocol tables references `session-lock` / `session_lock`.
- Related pieces that exist:
  - Idle: `MetaIdleMonitor` / `MetaIdleManager` (`src/backends/meta-idle-*.c`), D-Bus `org.gnome.Mutter.IdleMonitor`, and the `idle-inhibit` protocol.
  - Sleep: `prepare_for_sleep_cb` in `src/backends/meta-backend.c` subscribes to logind `PrepareForSleep` but only resets idle time on resume. No signal to plugins, no delay inhibitor.
  - Lock: none. No screensaver interface, no logind `Lock`/`Unlock` handling, no `LockedHint`.
- The default plugin already hosts Wayland globals with an exposure-policy env var (`MUTTER_LAYER_SHELL`, `layer-shell.c` ~line 1478) using `meta_wayland_filter_manager_add_global`. Use the same pattern.

## 2. Protocol summary (what must be implemented)

- `ext_session_lock_manager_v1` (global, v1): `destroy`, `lock(id)`.
- `ext_session_lock_v1`:
  - `lock` request creates it; compositor answers with exactly one of:
    - `locked` — once the session is *actually* locked (see below), or
    - `finished` — lock denied (e.g. already locked by another client). May also be sent later, even after `locked`, as compositor policy; never more than once per object.
  - `get_lock_surface(id, surface, output)` — assign the lock-surface role. Errors: `role` (surface already has a role), `already_constructed` (surface has a buffer attached/committed), `duplicate_output` (output already has a lock surface).
  - `unlock_and_destroy` — unlock the session. Error `invalid_unlock` if `locked` was never sent.
  - `destroy` — only valid **before** `locked` was sent (abandons the lock attempt). After `locked`, it is error `invalid_destroy`; the client must use `unlock_and_destroy`.
  - The session stays locked if the lock client **dies** (disconnects) without `unlock_and_destroy` — that is not a request, it is a compositor policy (see below).
- `ext_session_lock_surface_v1`:
  - `configure(serial, width, height)` — size is the full output size; client must `ack_configure(serial)`.
  - Must not be mapped before the first `ack_configure` + buffer commit. Errors (verified against `ext-session-lock-v1.xml`): `commit_before_first_ack`, `null_buffer`, `dimensions_mismatch`, `invalid_serial`.
- Semantics the compositor must guarantee:
  - **`locked` only after** every output currently showing the compositor's locked state has had a lock surface committed and rendered (or the compositor is displaying an opaque blank), so no client content can leak after `locked`.
  - While locked: no other client surface is visible and none receives keyboard/pointer/touch input except the lock surfaces. Applies to existing, new and later-mapped surfaces, popups, subsurfaces, layer-shell surfaces and the cursor-visible content.
  - **If the lock client disconnects without `unlock_and_destroy`, the session stays locked.** A new client may `lock` again and take over (the old lock object receives nothing further; new lock must succeed only if the prior client is gone).
  - Hotplugged outputs while locked: blank them immediately, send `configure` to the lock client once it has a surface for that output.

## 3. Design

### 3.1 Plugin state machine

```
UNLOCKED --lock()--> LOCKING --(all outputs covered)--> LOCKED(locked sent)
   ^                    |                                     |
   |                    +--client dies / destroy--------------+--client dies/destroy--> LOCKED (orphan, blank, wait for new lock())
   +-------------------- unlock_and_destroy ------------------+
```

- Only one active lock object; a second `lock` while LOCKING/LOCKED-with-live-client → `finished` to the new one.
- LOCKED-orphan (client died) accepts a new `lock`, which replaces it.
- `destroy` while LOCKING abandons the attempt and returns to UNLOCKED (or to LOCKED-orphan if a previous lock was orphaned).

### 3.2 Visual lockout (plugin)

- On lock: create a "lock group" actor above everything in the stage (above the top window group / layer-shell overlay layer) with an opaque black actor per monitor; rebuild on `monitors-changed`.
- Lock surfaces' window actors are placed inside/above it per output. Everything else is covered. Prefer *also* hiding the underlying actors (`clutter_actor_hide` on the window group) so nothing is composited/ scanned out under the lock and screencasts do not leak content.
- Keep painting the black group even with no lock client (orphan state).
- Consider disabling screen cast / remote-desktop sessions and screenshots while locked (see §6 open questions).

### 3.3 Input confinement (plugin, via the Wayland event-handler stack)

**Investigated; no new core hook needed.** Findings:

- `meta_plugin_begin_modal()` **does not exist** in this tree (no `begin_modal` in `src/meta/`), so it is not an option.
- A plain `clutter_stage_grab()` on a plugin actor is **wrong for this**: `meta_wayland_event_handler_invalidate_focus()` (`src/wayland/meta-wayland-input.c:112`) gives a Wayland client focus only if the stage is ungrabbed or grabbed by Wayland input's own grab. A Clutter grab on a plugin actor would set the Wayland focus surface to NULL for **every** client, including the lock client, which would then get no input.
- The right mechanism is already there: `meta_wayland_input_attach_event_handler (input, iface, grab = TRUE, user_data)` (`meta-wayland-input.h`). It is how popups, DnD, pointer-constraints and xwayland keyboard grabs work. The plugin is built with `mutter_includes` and already uses core-private Wayland headers (`layer-shell.c`), so `session-lock.c` can attach its own handler:
  - `get_focus_surface` returns only a lock surface (the one for the focus's output / under the pointer); never anything else. This covers pointer, touch and tablet focus.
  - `focus`, `motion`, `press`, `release`, `key`, `other` forward to the lock surface and swallow everything else.
  - It must be the current (first) handler: "only the first handler can focus other than a NULL surface". Attach it at `locked`/LOCKING, detach at unlock. Popups/DnD attached later would sit above it; reject/cancel them while locked (`meta_wayland_input_is_current_handler` check).
- Keyboard focus: also focus the lock window (`meta_window_focus`) and call `meta_wayland_seat_set_input_focus()` / `meta_display_set_input_focus` as needed; re-assert when focus changes (listen to `notify::focus-window`).
- Compositor keybindings: `MetaPluginClass::keybinding_filter` (`meta-plugin.h:170`) returns TRUE when the plugin handled the binding, so the plugin swallows all bindings while locked. Accelerators grabbed through `meta_display_grab_accelerator` (Mutterland-style `keybindings.c`) must check the shared locked flag, as must `commands.c`, `gestures.c` and the IPC `exec` path. Provide one accessor, e.g. `meta_session_lock_is_locked (plugin)`; route via the `plugin-events` hooks rather than direct cross-file calls where practical.
- **Clipboard/selection and DnD: must respect the handler stack (decided).** While locked, selection offers and DnD go only to the lock client, and no other client can read or set the selection or start/receive a drag. Implementation: selection focus follows keyboard focus, so confining keyboard focus (above) is the mechanism. Also cancel any drag in progress at lock time, and refuse new DnD/popup handlers (`meta_wayland_input_is_current_handler`). Add a test: a client sets the selection, the session locks, and a second client's `wl_data_device` gets no `selection` event for it, nor access to it.
- Ownership: lock surfaces are identified by role (external-shell role), so "is this a lock surface" is a role check.

**Fallback** only if the handler stack proves insufficient (e.g. some focus path bypasses it): add one generic core helper, a seat-level "focus restriction". Keep it out unless needed.

### 3.4 Surface role

Use `MetaWaylandExternalShellRole`: assign at `get_lock_surface`, create a `MetaWindow` (stack layer = lock), size = output size, no decorations, no workspace (on all workspaces), no struts. Role callbacks (commit/map/unmap/configure/close) implement the checks in §2. Stack layer: a dedicated top layer above overlay — reuse the core stack-layer override API that layer-shell needs (`agents/LAYER_SHELL.md` §1.8); do not add a second mechanism.

### 3.5 Idle / sleep / logind integration (optional, phase 2)

None of this is required by the protocol, but it is what makes "lock" useful:

- **Idle notification**: `ext-idle-notify-v1` is advertised by `idle-notify.c` (plugin), backed by core `MetaIdleMonitor` (so idle-inhibit and session inhibitors apply; the v2 `get_input_idle_notification` ignores them). `MUTTER_IDLE_NOTIFY=off` hides it. `swayidle -w timeout N '<locker>' resume '…'` works against it (tested headless with RemoteDesktop key injection).
- **Lock on idle**: not in the protocol. The locker client (swaylock, hyprlock, gtklock, or a Mutterland `exec` binding) is started by a plugin idle watch (`MetaIdleMonitor` is available) or by an external idle daemon.
- **Lock before sleep**: take a logind *delay* inhibitor, on `PrepareForSleep(true)` start the locker, release the inhibitor once `locked` is sent. **Decision:** do it plugin-side with its own system-bus subscription to logind (`PrepareForSleep`) and `Inhibit("sleep", ..., "delay")`. This needs no core change. Exposing the core `prepare_for_sleep_cb` to plugins can be revisited later if more than one consumer wants it.
- **logind `Lock`/`Unlock` signals** (`loginctl lock-session`): plugin subscribes on the system bus and spawns the configured locker.
- **`LockedHint`**: plugin calls `org.freedesktop.login1.Session.SetLockedHint(b)` on `locked` / unlock so other programs see the session state.
- Respect `idle-inhibit` (already supported) when deciding to auto-lock.

## 4. Exposure policy / config

- Env var `MUTTER_SESSION_LOCK` (mirror `MUTTER_LAYER_SHELL`): `on` (default for the default plugin) / `off` (global not advertised). Unknown value → `g_warning` and fall back to the default.
- Not advertised to sandboxed clients: use the same filter as layer-shell so an arbitrary client cannot lock/blank the session. Only privileged-trust clients (not Flatpak/sandboxed) get the global.
- GNOME Shell does not load the default plugin, so it is unaffected by construction.

## 5. Security checklist (must hold before declaring "done")

- [ ] `locked` is never sent before every output is covered.
- [ ] No window, popup, subsurface, layer-shell surface, cursor image or overlay is visible while locked (screenshots/screencasts/direct scanout included).
- [ ] Selection/clipboard and DnD are confined to the lock client (§3.3).
- [ ] Screencast/remote-desktop sessions are not blocked but only ever show the lock overlay.
- [ ] No input reaches non-lock clients while locked; no keybinding / IPC / D-Bus action can spawn processes, change focus or switch workspaces.
- [ ] Lock client crash or `destroy` without unlock leaves the session locked and blank; a new client can lock again.
- [ ] Output hotplug/unplug/mode change while locked never reveals content.
- [ ] Sandboxed clients cannot bind the global.
- [ ] `unlock_and_destroy` before `locked` is a protocol error, and does not unlock.
- [ ] Plugin teardown / compositor shutdown while locked does not unlock a live session.

## 6. Decisions on the former open questions

1. **Input confinement mechanism: plugin event handler, no core change** (§3.3). `meta_plugin_begin_modal` is gone and a Clutter stage grab would blind the lock client; the Wayland event-handler stack is the supported mechanism. Core fallback only if a focus path bypasses it.
2. **Screencast / remote desktop / screenshots while locked: not blocked (decided).** Sessions keep running and must not be torn down or errored. They capture what is on the stage, which is the lock overlay (black/lock surface), so no unlocked content leaks. Implementation point to find: the lock group sits above the window group, so stage-based captures include it; verify monitor/window-source streams (`meta-screen-cast-*-stream-src.c`) do not read the window actors directly. If they do, make them check the locked flag.
3. **IPC: do not add a `lock` action; expose read-only state.** Locking is done by external lockers (spawned with `exec`, by idle daemons, or by logind `Lock`). IPC gains only a `locked` boolean/event so bars can show it. While locked, IPC commands that act (`exec`, focus, workspace, …) are refused (§3.3).
4. **VT switching while locked: allowed** (standard behaviour; the logind session itself is the boundary). Plugin policy may not disable it.
5. **Sleep hook: plugin-side logind subscription** (§3.5), no core change.

Remaining to verify during implementation (requirements are decided, only the check is open): screencast sources must read the stage with the lock overlay on top rather than window actors directly (§6.2), otherwise they need a locked-flag check that substitutes black instead of stopping the stream.

## 7. Implementation order

1. Add `['ext-session-lock', 'staging', 1, ]` to the protocol table; add `session-lock.c/.h` to the plugin `meson.build`; register the global with env-var policy (no behaviour yet, answer `finished`).
2. Lock state machine, blank lock group per monitor, `locked`/`finished`, orphan-lock handling.
3. `get_lock_surface` via external-shell role; configure/ack/commit validation; stacking above everything.
4. Input confinement via a plugin event handler (§3.3); gate plugin keybindings/commands/gestures/IPC on the locked flag.
5. Output hotplug handling; screencast/screenshot blanking.
6. logind: `LockedHint`, `Lock`/`Unlock` signals, delay inhibitor on sleep (phase 2).
7. Tests: a minimal protocol client in `src/tests/` (or a `grim`/`swaylock` smoke run through `agents/test-run.sh` nested devkit) covering §5.
