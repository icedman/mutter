# Layer-shell implementation — task checklist

Companion to [`LAYER_SHELL.md`](./LAYER_SHELL.md) (the design). This file is
the **work queue**. Section references like `LS§4` point into `LAYER_SHELL.md`.

## How to work this file (agent protocol)

1. **Read `agents/LAYER_SHELL.md` first** — at minimum §1–§3 plus the sections
   referenced by the phase you're about to do.
2. **Pick the next task**: the first unchecked `- [ ]` item in the lowest
   numbered phase that isn't finished. Do not skip ahead; later phases rely on
   earlier ones.
3. Implement it following mutter's style (GNU C style, 2-space indent,
   `g_autoptr`, `G_DECLARE_*`, `meta_topic (META_DEBUG_WAYLAND, ...)` for
   logging). Look at the cited existing code before writing new code.
4. A phase may take several tasks, but **the tree must build at the end of
   every phase** and should build after every task. Run the phase's **Gate**
   before checking the phase off.
5. Tick the box (`- [x]`) and add a one-line entry to the **Log** at the
   bottom (date, phase.task, files touched, anything surprising).
6. If the code disagrees with `LAYER_SHELL.md`, trust the code, fix the doc,
   and note it in the Log.
7. Don't commit or create branches unless the user asks.

### Standard gate (applies to every phase)

```sh
# build dir is already configured with --native-file fedora-system
# (pins pkg-config to system dirs; /usr/local has stale wayland files)
meson compile -C build                                # must succeed, no new warnings in touched files
meson test -C build --suite mutter/wayland            # baseline: 28/28 OK after Phase 3 (27 upstream + wayland-layer-shell)
```

If `build/` is ever wiped: `meson setup build --native-file fedora-system`.

Manual smoke environment. Headless, inside a private D-Bus session so it never
clashes with the running GNOME session. The uninstalled build needs the
**absolute** plugin path (a relative one gets prefixed with the install dir):

```sh
dbus-run-session -- sh -c 'timeout 10 build/src/mutter --headless --wayland --no-x11 \
    --virtual-monitor 1280x720 --wayland-display wayland-lsh \
    --mutter-plugin=/home/iceman/Developer/gnome/mutter/build/src/compositor/plugins/libdefault.so \
    >/tmp/lsh-mutter.log 2>&1 & sleep 4; \
  WAYLAND_DISPLAY=wayland-lsh WAYLAND_DEBUG=1 timeout 3 swaybg -c "#336699" 2>&1 | grep -E "zwlr|error"; \
  sleep 4; tail -5 /tmp/lsh-mutter.log'
```

For visual checks use `agents/run-devkit.sh [display-name]` (nested window via
the devkit viewer). Plain `mutter --devkit` does **not** work for this
uninstalled build: outside `dbus-run-session` it hangs waiting for the
ScreenCast/RemoteDesktop D-Bus names owned by the running gnome-shell, and
inside one it tries to launch `/usr/local/libexec/mutter-devkit`, which only
exists after `meson install`. The script starts `build/mdk/mutter-devkit`
itself.

Available clients: `swaybg` (background), `fuzzel` (overlay + exclusive kbd),
`gtk4-layer-shell` / `gtk-layer-shell` libs, `waybar` needs
`sudo dnf install waybar`.

---

## Phase 0 — Preparation ✅

- [x] Download protocol XML v5 → `src/wayland/protocol/wlr-layer-shell-unstable-v1.xml`
- [x] Register `['wlr-layer-shell-unstable-v1', 'private', ]` in `src/meson.build`
- [x] Verify generated `build/src/wlr-layer-shell-unstable-v1-*` files
- [x] Baseline `meson test -C build --suite mutter/wayland` = 27/27 OK

**Gate:** ✅ passed.

---

## Phase 1 — Global skeleton (LS§1, LS§5 "Objects / files") ✅

Goal: clients can bind `zwlr_layer_shell_v1`; nothing else works yet.

- [x] 1.1 Add `#define META_ZWLR_LAYER_SHELL_V1_VERSION 5` to `src/wayland/meta-wayland-versions.h`.
- [x] 1.2 Create `src/wayland/meta-wayland-layer-shell.h` declaring
      `void meta_wayland_layer_shell_init (MetaWaylandCompositor *compositor);`
- [x] 1.3 Create `src/wayland/meta-wayland-layer-shell.c`: `wl_global_create`,
      `bind` handler, `zwlr_layer_shell_v1_interface` impl with `destroy` (v3).
      `get_layer_surface` stub: create the `zwlr_layer_surface_v1` resource
      with a no-op request table (only `destroy` does
      `wl_resource_destroy`) so clients don't hit "invalid object" errors.
      Real behaviour comes in Phase 2.
- [x] 1.4 Add both files to the wayland sources list in `src/meson.build`
      (next to `meta-wayland-xdg-shell.c`).
- [x] 1.5 Call `meta_wayland_layer_shell_init (compositor);` in
      `meta_wayland_compositor_new()` (`src/wayland/meta-wayland.c`, right after
      `meta_wayland_shell_init`).

**Gate:** standard gate + nested mutter shows the global:
`WAYLAND_DISPLAY=wayland-lsh WAYLAND_DEBUG=1 swaybg -c '#336699' 2>&1 | grep zwlr_layer_shell_v1`
(bind + `get_layer_surface` succeed; swaybg then waits forever for a
configure — expected until Phase 3).

---

## Phase 2 — Layer-surface role, requests and pending state (LS§2, LS§5 "Double-buffered state", "Requests & errors") ✅

Goal: `get_layer_surface` creates a role + `MetaWindow`; all `set_*` requests
validated and stored. Still no configure.

- [x] 2.1 Declare `MetaWaylandLayerSurface` as `G_DECLARE_FINAL_TYPE (…, META, WAYLAND_LAYER_SURFACE, MetaWaylandShellSurface)` in the header.
- [x] 2.2 Define a `MetaWaylandLayerSurfaceState` struct (`desired_width/height`,
      `anchor`, `exclusive_zone`, `margin{top,right,bottom,left}`,
      `keyboard_interactivity`, `layer`, `exclusive_edge`) and a `committed`
      bitmask enum; keep `pending` and `current` copies in the role.
- [x] 2.3 Implement `MetaWaylandShellSurfaceClass` vfuncs as minimal stubs so
      it compiles: `configure` (store serial only), `managed`, `ping` (no-op),
      `close` (send `zwlr_layer_surface_v1_send_closed`).
- [x] 2.4 `get_layer_surface`: errors `role` / `invalid_layer` /
      `already_constructed`; `meta_wayland_surface_assign_role()`; create the
      `zwlr_layer_surface_v1` resource; store namespace + layer.
- [x] 2.5 Resolve output → `MetaLogicalMonitor` (NULL → current monitor;
      pattern `meta-wayland-xdg-shell.c:505-514`). No monitor → send `closed`.
- [x] 2.6 Create the window: `meta_window_wayland_new()` +
      `meta_window_set_type()` (DOCK; DESKTOP for BACKGROUND) +
      `meta_wayland_shell_surface_set_window()`. Verify the type is applied
      before the window lands on workspaces so it becomes sticky
      (`window.c:1338`); fix ordering if not.
- [x] 2.7 Implement request handlers: `set_size`, `set_anchor` (`invalid_anchor`),
      `set_exclusive_zone`, `set_margin`, `set_keyboard_interactivity`
      (`invalid_keyboard_interactivity`, version-dependent), `set_layer` (v2),
      `set_exclusive_edge` (v5, `invalid_exclusive_edge`), `destroy`.
      `get_popup` and `ack_configure` = stubs for now.
- [x] 2.8 Resource destructor: destroy the window
      (`meta_wayland_shell_surface_destroy_window`) and drop references.

**Gate:** standard gate. Smoke: `swaybg` connects without protocol errors
(`WAYLAND_DEBUG=1` shows `get_layer_surface`, `set_*`, `commit`).

---

## Phase 3 — Commit, configure, ack, arrange, map (LS§4, LS§5 "Commit handling") ✅

Goal: surfaces appear on screen at the correct place/size. **First visible milestone.**

- [x] 3.1 Add `MetaWaylandLayerShell` (per compositor) holding the list of
      layer surfaces; helper to iterate surfaces of a logical monitor by layer.
      Store the pointer where the init function can reach it (e.g. qdata or a
      field in `MetaWaylandCompositor`).
- [x] 3.2 Role `apply_state`: copy pending → current per `committed` mask;
      validate `invalid_size` (w==0 w/o L+R, h==0 w/o T+B); handle "buffer
      before first ack" error; validate `exclusive_edge` is part of `anchor`
      (`invalid_exclusive_edge`; only the single-bit check is done in the
      request handler). Skip everything when `layer_surface->closed`.
      Clear `pending.committed` after copying.
- [x] 3.3 Implement `arrange (logical_monitor)` exactly as LS§4 pseudo-code
      (exclusive pass then non-exclusive, OVERLAY→BACKGROUND), computing each
      surface rect; skip surfaces that never committed. No struts yet — just
      keep `usable` locally.
- [x] 3.4 Apply the rect with `meta_window_move_resize()` (LS§4 "Placement into
      mutter"); don't go through `meta_window_emit_configure`. Check whether
      constraints alter DOCK rects; if so add a layer-surface early-out in
      `constraints.c`.
- [x] 3.5 `configure` vfunc: `zwlr_layer_surface_v1_send_configure (serial, w, h)`
      in protocol coordinates; remember pending serials.
- [x] 3.6 `ack_configure`: unknown serial → error; set
      `pending->has_acked_configure_serial` / `acked_configure_serial`
      (same as `xdg_surface.ack_configure`).
- [x] 3.7 Initial commit (no buffer) → always run arrange so a configure is sent.
- [x] 3.8 `post_apply_state`: on buffer commit call
      `meta_window_wayland_finish_move_resize()` with geometry from
      `meta_wayland_shell_surface_calculate_geometry()`; rearrange the monitor
      only when `committed != 0` or mapped state changed.
- [x] 3.9 Test infra: add `src/tests/wayland-test-clients/layer-shell.c`
      (bind `zwlr_layer_shell_v1` in the client — extend
      `wayland-test-client-utils.{c,h}` with a `layer_shell` field), register it
      in `wayland-test-clients/meson.build`, add
      `src/tests/wayland-layer-shell-tests.c` + entry in `src/tests/meson.build`
      (pattern: `wayland-xdg-toplevel-tag`). First test: top-anchored 0×30
      surface gets configured to monitor width × 30 and maps at y=0.

**Gate:** standard gate (now 28 tests) — ✅ passed. Smoke: `swaybg -c '#336699'` fills the
nested output; resizing the devkit window re-sizes it only after Phase 6.

---

## Phase 4 — Stacking (LS§6 "Stacking")

- [ ] 4.1 Add optional `get_stack_layer` (or equivalent) to
      `MetaWaylandShellSurfaceClass`; default unset.
- [ ] 4.2 `meta_window_wayland_calculate_layer()` defers to the role when
      provided, else `meta_window_get_default_layer()`.
- [ ] 4.3 Map BACKGROUND→`META_LAYER_DESKTOP`, BOTTOM→`META_LAYER_BOTTOM`,
      TOP→`META_LAYER_DOCK` (→`BOTTOM` if `monitor->in_fullscreen`),
      OVERLAY→`META_LAYER_OVERRIDE_REDIRECT`.
- [ ] 4.4 On `set_layer` commit: `meta_window_update_layer()` + re-sort.
- [ ] 4.5 Test: background below a normal window, overlay above a fullscreen
      window, top below fullscreen.

**Gate:** standard gate. Smoke: `swaybg` stays behind `foot`
(`WAYLAND_DISPLAY=wayland-lsh foot`).

---

## Phase 5 — Exclusive zone via mutter struts (LS§3)

- [ ] 5.1 Add optional `GSList * (*get_struts) (MetaWaylandShellSurface *)` to
      `MetaWaylandShellSurfaceClass` + a public wrapper.
- [ ] 5.2 Implement `meta_window_wayland_update_struts()` (register as
      `window_class->update_struts`): fetch role struts, compare with
      `window->struts` like `window-x11.c:1690-1705`, swap list, return changed.
- [ ] 5.3 In `arrange`, resolve the exclusive edge (anchor-derived, or v5
      `exclusive_edge`) and build one `MetaStrut` per exclusive surface using
      the LS§3.2 formulas (full monitor width/height, from monitor edge to new
      usable edge). Store on the role; call `meta_window_update_struts()`.
- [ ] 5.4 Clear struts on unmap / destroy and call `meta_window_update_struts()`.
- [ ] 5.5 Handle `exclusive_zone == -1` (full bounds, no strut) and `0`
      (usable bounds, no strut).
- [ ] 5.6 Tests: (a) a 30px TOP exclusive surface → maximized normal window's
      y == 30; (b) two stacked TOP panels don't overlap and work area shrinks
      by both; (c) zone removed on destroy restores the work area.

**Gate:** standard gate. Smoke: `MUTTER_DEBUG=workarea` shows the reduced work
area; with `waybar` (if installed) maximized windows start below it.

---

## Phase 6 — Monitors and scaling (LS§3.3, LS§5 "Output removal")

- [ ] 6.1 Connect to `MetaMonitorManager::monitors-changed-internal`; rearrange
      every monitor.
- [ ] 6.2 Surfaces whose logical monitor vanished: send `closed`, unmanage
      window, ignore later commits.
- [ ] 6.3 Convert sizes/margins/zones between protocol and stage coordinates
      when `meta_backend_is_stage_views_scaled()` is FALSE (use the
      `protocol_to_stage` helpers).
- [ ] 6.4 Tests: virtual monitor resize → panel width follows; monitor removal
      → `closed` received; scale 2 with physical layout.

**Gate:** standard gate. Smoke: resize the devkit window / use
`--virtual-monitor 1280x720` then change mode; background follows.

---

## Phase 7 — Unmap / reset / destroy hardening (LS§5)

- [ ] 7.1 NULL-buffer commit: unmap → clear struts → rearrange others → reset
      role (pattern: `meta_wayland_xdg_toplevel_reset`, `xdg-shell.c:1113`).
- [ ] 7.2 "Unmapping" guard: never send configure to a surface being unmapped.
- [ ] 7.3 Remap after reset requires a fresh initial commit and gets a new configure.
- [ ] 7.4 Client crash / `wl_surface` destroyed before layer surface: no
      leaks, no crash (`G_DEBUG=fatal-criticals`).
- [ ] 7.5 Tests for 7.1–7.4.

**Gate:** standard gate; run nested mutter with `G_DEBUG=fatal-criticals`,
kill `swaybg` with `kill -9` — mutter survives.

---

## Phase 8 — Keyboard interactivity (LS§6 "Keyboard interactivity")

- [ ] 8.1 NONE → `window->input = FALSE`.
- [ ] 8.2 ON_DEMAND → focusable; add layer-surface exception to the
      "don't focus docks on click" rule (`window.c:7734`).
- [ ] 8.3 EXCLUSIVE on TOP/OVERLAY → focus on map; block focus changes to
      other windows in `meta_display_set_input_focus()` / `meta_window_focus()`
      while it is mapped (allow its own popups and higher exclusive layers).
- [ ] 8.4 Interactivity changed on commit (EXCLUSIVE → other) releases the lock.
- [ ] 8.5 On unmap/destroy: focus next exclusive layer surface, else
      `meta_workspace_focus_default_window()`; no dangling pointers.
- [ ] 8.6 Verify layer windows: no super+drag move/resize, no window menu, not
      in Alt-Tab, no minimize.
- [ ] 8.7 Tests: exclusive surface receives keys; clicking a normal window
      doesn't steal focus; focus restored after destroy.

**Gate:** standard gate (`mutter:wayland-keyboard` must stay green). Smoke:
`fuzzel` takes keyboard immediately; Esc closes it and focus returns.

---

## Phase 9 — Popups (LS§7)

- [ ] 9.1 `xdg_surface_constructor_get_popup`
      (`meta-wayland-xdg-shell.c:2316`): accept NULL parent; defer setup.
- [ ] 9.2 Add `meta_wayland_xdg_popup_set_parent()` to
      `meta-wayland-xdg-shell.{c,h}`; reject if already committed.
- [ ] 9.3 Relax parent role check to "parent has a `MetaWindow`".
- [ ] 9.4 Commit of a popup still without parent → `invalid_popup_parent`.
- [ ] 9.5 Implement `zwlr_layer_surface_v1.get_popup` using 9.2.
- [ ] 9.6 Ensure popups of BACKGROUND/BOTTOM surfaces stack above normal windows.
- [ ] 9.7 Tests: popup from a TOP panel is placed & constrained; grab popup
      gets keyboard; existing `mutter:wayland-xdg-shell` still green.

**Gate:** standard gate (pay attention to `wayland-xdg-shell`). Smoke: a
gtk4-layer-shell popover or `waybar` menu opens.

---

## Phase 10 — Access control (LS§1 item 4)

- [ ] 10.1 Decide policy with the user (env var, debug flag, or always on).
      Default proposal: enabled only when `MUTTER_ENABLE_LAYER_SHELL=1`.
- [ ] 10.2 Register the global with `meta_wayland_filter_manager_add_global()`
      (pattern: `meta-wayland-x11-interop.c:119`).
- [ ] 10.3 Make the layer-shell tests set the env var (meson test `env:`).
- [ ] 10.4 Extend/mirror `mutter:wayland-global-filter` to check hiding.

**Gate:** standard gate.

---

## Phase 11 — Polish & handoff

- [ ] 11.1 Style: `sudo dnf install uncrustify`, then `./check-style.py -d`
      on the changes; fix reported issues.
- [ ] 11.2 Review all `meta_topic` logging; no `g_warning` on client errors
      (use protocol errors instead).
- [ ] 11.3 Full test run: `meson test -C build` (not just the wayland suite);
      compare against a pre-change run.
- [ ] 11.4 Update `LAYER_SHELL.md` with deviations and known limitations
      (e.g. gnome-shell top bar overlap, LS§3.3).
- [ ] 11.5 Summarize for the user: what works, what's left, suggested commit split
      (one commit per phase).

**Gate:** standard gate + full `meson test -C build`.

---

## Log

| Date | Task | Notes |
|---|---|---|
| 2026-10-04 | 0.* | XML v5 added, meson registered, headers generate; wayland suite baseline 27/27 OK. |
| 2026-10-04 | 1.1–1.5 | `meta-wayland-versions.h` (+v5 define), new `meta-wayland-layer-shell.{c,h}` (global, bind, shell `destroy`, stub layer-surface resource with no-op requests), `src/meson.build` (sources, placed alphabetically after `meta-wayland-keyboard.h` rather than next to xdg-shell), `meta-wayland.c` (include + init after `meta_wayland_shell_init`). Gate: build clean, no warnings; wayland 27/27 OK; headless smoke: `swaybg` binds `zwlr_layer_shell_v1` v5, `get_layer_surface` + `set_*` without errors. Smoke needed absolute `--mutter-plugin` path; smoke command in header updated. |
| 2026-10-04 | 2.1–2.8 | `meta-wayland-layer-shell.{c,h}`: `MetaWaylandLayerSurface` (final, subclass of `MetaWaylandShellSurface`), pending/current `MetaWaylandLayerSurfaceState` + `committed` mask, all request handlers with protocol errors, output→logical monitor (weak ptr; NULL → current, else primary), window = `MetaWindowWayland` typed DOCK/DESKTOP. Surprises: (a) stickiness is decided at window construction (`window.c:1338`) so `meta_window_set_type()` afterwards is not enough → explicit `meta_window_stick()`; (b) roles are reused on re-assignment (`meta-wayland-surface.c:254`) → `assigned` vfunc resets state; (c) layer-shell has no ping, but `MetaWindowWayland` can ping → ping vfunc pongs immediately (safe: ping is registered before the vfunc runs, `display.c:1647-1662`); (d) exclusive-edge ⊂ anchor check moved to commit (3.2). Window title = namespace. Gate: build clean; wayland 27/27; headless smoke with `G_DEBUG=fatal-criticals`: role created, commit applied, client exit → no criticals. |
| 2026-10-04 | 3.1–3.9 | `meta-wayland-layer-shell.c`: per-compositor `MetaWaylandLayerShell` (qdata on compositor, surfaces in creation order), `commit_state` validation (`invalid_size`, exclusive edge ⊂ anchor, buffer-before-ack → `invalid_surface_state`) + pending→current copy, wlroots-equivalent arrange (exclusive pass first, OVERLAY→BACKGROUND, `-1` uses full area, apply_exclusive per edge), placement via `meta_window_move_resize` so MetaWindowWayland sends configures (position carried in the configuration), ack validated with `meta_window_wayland_peek_configuration`, map via `meta_window_wayland_finish_move_resize` + position re-sync. Tests: client `wayland-test-clients/layer-shell.c` (modes top-panel / corner-margin / stacked-panels), server `src/tests/wayland-layer-shell-tests.c`, `layer_shell` bound in `wayland-test-client-utils.{c,h}`. Surprises: (a) parent role class has no `post_apply_state` → must NULL-check chain-up (segfault found in smoke run); (b) no `constraints.c` change needed (see LS§4); (c) exclusive zone shrinks usable area once initialized, not only when mapped (wlroots semantics; LS§4 updated); (d) server must wait for the client sync point *before* looking up windows, because `wait_for_sync_point` misses already-emitted points. Known gaps left for later phases: NULL-buffer reset (7), no rearrange when the role is finalized with the wl_surface (7), stacking still default DOCK/DESKTOP layers (4). Gate: build clean; new test 3/3 subtests OK and 10/10 repeated; wayland suite 28/28 (one run had a single TIMEOUT that did not reproduce in 3 reruns — probably `wayland-xdg-toplevel-suspended`, which runs ~29s vs. 30s default timeout); headless smoke: swaybg gets `configure(1,1280,720)`, acks, maps at 1280x720. |
