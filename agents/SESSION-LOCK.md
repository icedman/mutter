# Session lock and idle

`ext-session-lock-v1`, logind lock integration and `ext-idle-notify-v1`, implemented in the Mutterland plugin (`src/compositor/mutterland/`) with one small generic Mutter core hook.

**Status:** implemented and headless-tested for the protocol and input confinement (35 checks in `agents/test-session-lock.sh`). logind integration and several visual/hotplug paths are not run-tested (see Not covered by tests).

## Features

- Global `ext_session_lock_manager_v1` (v1), exposure set by `MUTTER_SESSION_LOCK`.
- Lock state machine: UNLOCKED, LOCKING, LOCKED, LOCKED-orphan (lock client gone, session stays locked and blank, a new `lock` takes over). A second `lock` while a live client holds the lock gets `finished`.
- Visual lockout: an opaque black lock group per monitor above everything, window groups hidden. `locked` is sent only after every stage view has painted the lock content. Monitor changes rebuild the blanks and reconfigure/close lock surfaces.
- Lock surfaces use the external-shell role (`MetaWaylandExternalShellRole`), stacked at layer TOP+2 above the blank group, with configure/ack/commit validation and the protocol errors `role`, `already_constructed`, `duplicate_output`, `invalid_unlock`, `invalid_destroy`, `commit_before_first_ack`, `null_buffer`, `dimensions_mismatch`, `invalid_serial`.
- Input confinement through a plugin event handler on the Wayland input handler stack: only lock surfaces get pointer, touch, tablet and keyboard focus. Compositor keybindings, commands, gestures, IPC (except `GetState`) and layer-shell focus are gated on `meta_session_lock_is_active()`. The D-Bus `Locked` property exposes the state read-only.
- Screen capture while locked: per-window screencast streams emit black frames (streams keep running) via the core hook `meta_compositor_set_capture_restricted()`; monitor/area/virtual streams capture the stage and see the lock overlay; `wlr-screencopy` copies fail ([SCREENSHOT.md](SCREENSHOT.md)).
- logind (`session-lock-logind.c`): `SetLockedHint` follows the lock state; logind `Lock` and `PrepareForSleep(true)` spawn the locker; a sleep delay inhibitor is released once `locked` was sent. logind `Unlock` is ignored on purpose.
- Idle: `ext_idle_notifier_v1` (`idle-notify.c`) backed by core `MetaIdleMonitor`, so idle-inhibit and session inhibitors apply. `swayidle -w timeout N '<locker>' resume '...'` works (tested headless with RemoteDesktop key injection).

## Config

| Setting | Where | Notes |
|---|---|---|
| `session_lock.command` | config, see [CONFIG.md](CONFIG.md#session_lock) | locker run on logind lock / before sleep, shell-style words |
| `MUTTER_SESSION_LOCK` | env, see [CONFIG.md](CONFIG.md#environment-variables) | `on` (default), `restricted`, `off`; unknown value warns and uses `on` |
| `MUTTER_SESSION_LOCK_COMMAND` | env | overrides `session_lock.command` |
| `MUTTER_IDLE_NOTIFY` | env | `off` hides the idle-notify global |

`restricted` reuses the layer-shell client capability (compositor-launched clients only), because the tree has no sandbox detection. Without a configured command, logind lock requests only set the locked hint.

## Source files

`session-lock.c/.h`, `session-lock-private.h`, `session-lock-logind.c`, `idle-notify.c/.h` in `src/compositor/mutterland/`; hosted by `default.c`. Protocol XML: `ext-session-lock` (staging) in the `src/meson.build` protocol table. Core hook: `meta_compositor_set_capture_restricted()`.

## How to test

`agents/test-session-lock.sh` (client: `agents/tools/session-lock-client.c`), headless, covers: policy off; lock/locked/unlock; surfaces per output; second lock gives `finished`; orphan takeover; `invalid_unlock`, `duplicate_output`, `invalid_destroy`; shutdown while locked; input confinement via RemoteDesktop injection (the victim window loses focus and gets no keys or clicks, a keybinding and IPC `Dispatch` are refused while locked, controls prove they work unlocked).

## Protocol reference (what the compositor must guarantee)

- `lock(id)` is answered with exactly one of `locked` (session really locked) or `finished` (denied). `finished` may also come later, once per object.
- `destroy` is valid only before `locked`; afterwards the client must use `unlock_and_destroy`. `unlock_and_destroy` before `locked` is `invalid_unlock` and does not unlock.
- `configure(serial, w, h)` gives the full output size; the surface must not map before the first `ack_configure` plus buffer commit.
- `locked` only after every output shows lock content or an opaque blank. While locked no other surface (existing, new, popup, subsurface, layer-shell, cursor content) is visible or receives input.
- Lock client exit without `unlock_and_destroy` keeps the session locked. Hotplugged outputs are blanked immediately.

## Security checklist

Properties that must hold. Items verified by the test script: `unlock_and_destroy` before `locked` rejected, orphan stays locked and a new client can lock, no input/keybinding/IPC reaches non-lock clients, shutdown while locked. The rest are by construction but unverified at runtime.

- `locked` never sent before every output is covered.
- No window, popup, subsurface, layer-shell surface, cursor image or overlay visible while locked (screenshots, screencasts, direct scanout included).
- Selection/clipboard and DnD confined to the lock client.
- Screencast/remote-desktop sessions are not torn down but only show black/the lock overlay.
- Output hotplug, unplug and mode change never reveal content.
- Sandboxed clients cannot bind the global (`restricted` approximates this).
- Plugin teardown or compositor shutdown while locked does not unlock a live session.

## Not covered by tests / known gaps

- Pixel contents of the lock overlay, clipboard/DnD confinement (no clipboard test yet), output hotplug, real logind behaviour (`SetLockedHint`, `Lock`, `PrepareForSleep`, inhibitor), the `restricted` sandbox policy.
- A popup or DnD handler attached on top of ours after locking is not cancelled (its keyboard focus bypasses the chain).
- No `Locked` property-changed signal on D-Bus.
- Exiting while locked logs about 5 clutter criticals (the grab is dismissed in the seat finalizer after the devices are gone).
- Idle-inhibit is not consulted for auto-lock, since there is no plugin-side idle watch; auto-lock relies on an external idle daemon.
- No IPC `lock` action by design; locking is done by external lockers, idle daemons or logind.
- VT switching while locked is allowed (the logind session is the boundary).

## Agent notes

- **Placement.** Same approach as [LAYER_SHELL.md](LAYER_SHELL.md) and [XDG-DECORATION.md](XDG-DECORATION.md): protocol in the plugin, core only gains generic hooks. GNOME Shell never loads this plugin, so it is unaffected. The only core change is the capture-restriction hook.
- **Input confinement, rejected alternatives.** `meta_plugin_begin_modal()` does not exist in this tree. A plain `clutter_stage_grab()` on a plugin actor is wrong: `meta_wayland_event_handler_invalidate_focus()` (`src/wayland/meta-wayland-input.c`) gives Wayland focus only if the stage is ungrabbed or grabbed by Wayland input itself, so a Clutter grab would blind the lock client too. Chosen: `meta_wayland_input_attach_event_handler (input, iface, grab = TRUE, ...)`, the mechanism popups, DnD, pointer-constraints and xwayland keyboard grabs use. `get_focus_surface` returns only a lock surface; `focus/motion/press/release/key/other` forward to it and swallow everything else. Only the first handler on the stack can focus a non-NULL surface, hence the popup/DnD gap above. Keyboard focus also set explicitly and re-asserted on `notify::focus-window`; selection focus follows keyboard focus, which is what confines the clipboard. Compositor keybindings: `MetaPluginClass::keybinding_filter` returns TRUE to swallow them. Fallback if a focus path bypasses the stack: a generic seat-level focus restriction in core (not needed so far).
- **Capture while locked (decided, step 5).** Screencasts and remote desktop are not blocked. Verified in `meta-screen-cast-window-stream-src.c` that per-window streams read window actors directly (hiding them is not enough), hence the hook that substitutes black frames without stopping the stream. Mutter has no screenshot code of its own.
- **logind decisions.** Plugin-side system-bus subscription, no core change: logind `PrepareForSleep` is already consumed in core `prepare_for_sleep_cb` (`src/backends/meta-backend.c`) but only to reset idle time, with no signal to plugins. Exposing it can be revisited if a second consumer appears. Sleep: take a delay inhibitor, start the locker on `PrepareForSleep(true)`, release once `locked`. logind `Unlock` ignored so an external signal cannot unlock.
- **Idle notify.** The v2 `get_input_idle_notification` ignores inhibitors; the core-backed notification honours them.
- **Build gotcha.** Step 7 testing found missing `META_EXPORT`s that kept the plugin from loading.
- **History.** Implemented in 7 steps: protocol table and global stub; state machine and blank groups; lock-surface role; input confinement and gating; hotplug and capture blanking; logind; tests. logind was never run against a real logind.
- **Verification of the protocol errors** was done against `ext-session-lock-v1.xml` from the system `wayland-protocols` package.
