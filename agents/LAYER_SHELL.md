# Layer-shell (`zwlr_layer_shell_v1` v5)

Native `wlr-layer-shell-unstable-v1` v5 so bars, docks, wallpapers, launchers and OSDs (DMS, waybar, gtk4-layer-shell clients) work. The protocol lives in the in-tree plugin; Mutter core only gained small generic hooks.

**Status:** implemented and covered by an automated test suite (`wayland-layer-shell`, 69 cases). Run it with `meson test -C build wayland-layer-shell`. Not run-tested by a human in a real session after the last popup/input changes: the manual `gtk4-layer-demo` retest (repeated clicks, dropdowns, outside-click dismissal) is still pending confirmation. Real pointer/keyboard input on layer surfaces and nested popups have no automated test.

## Features

- Global `zwlr_layer_shell_v1` registered by the mutterland plugin; all requests handled: `get_layer_surface`, `set_size`, `set_anchor`, `set_exclusive_zone`, `set_margin`, `set_keyboard_interactivity` (incl. `on_demand`, needs version >= 4), `set_layer`, `set_exclusive_edge` (v5), `get_popup`, `ack_configure`, `destroy`.
- Lifecycle: empty initial commit, configure, `ack_configure`, then buffer; null-buffer unmap requires the full cycle again to remap.
- Output selection: explicit `wl_output`, or the pointer's monitor (fallback primary) pinned at creation; monitor changes and removal handled.
- Arrangement engine (anchors, margins, stretch, centering, exclusive zones `> 0`, `0`, `-1`) per monitor and layer.
- Exclusive zones become Mutter work-area struts, so maximized/tiled windows avoid panels.
- Stacking: background, bottom, top, overlay mapped to Mutter stack layers. A fullscreen window covers the top layer of its monitor; only overlay stays above it.
- Keyboard interactivity `none` / `on_demand` / `exclusive`.
- A `wl_surface` can get a new layer surface after the old one is destroyed, once it has no buffer (DMS reopens popups this way).
- Popups: `get_popup` adopts an xdg popup (created with a NULL parent) onto a layer surface. A grab sent before `get_popup` is accepted (Quickshell does this).
- Exposure policy via `MUTTER_LAYER_SHELL`.

## Config keys

No config-file keys. One environment variable, documented in [CONFIG.md](CONFIG.md#environment-variables) (table row `MUTTER_LAYER_SHELL`; see the Protocols section in [CONFIG.md](CONFIG.md#protocols) as well):

| Value | Effect |
|---|---|
| unset or `1` | Global advertised to every client (default) |
| `restricted` | Global registered with the Wayland filter manager; only clients with `META_WAYLAND_CLIENT_CAPS_LAYER_SHELL` (compositor-launched) see it |
| `0` | Global not created (`meta_layer_shell_new()` returns NULL) |
| anything else | Warning, treated as `0` |

## Source files

Plugin (`src/compositor/mutterland/`):
- `layer-shell.c`, `layer-shell.h` (created from `default.c` via `meta_layer_shell_new()`)
- `external-shell-role.c/.h`: `MetaWaylandExternalShellRole` (assign, create/destroy window, role callbacks for commit/map/unmap/configure/ping/close, `ack_configure`, `pong`); also used by `session-lock.c`
- `surface-state.h`: surface state queries read from the private structs
- `protocol/wlr-layer-shell-unstable-v1.xml` (private protocol)
- `tests/`: test runner and client
- `meson.build`

Core:
- `src/wayland/meta-wayland-plugin-shell.c/.h`: exported `meta_wayland_plugin_*` wrappers the role and layer-shell need
- `src/wayland/meta-wayland-xdg-shell.c/.h`: `meta_wayland_xdg_popup_set_parent_surface()`, `meta_wayland_xdg_shell_ping_client()` (reached through the wrappers)
- `src/wayland/meta-wayland-outputs.h`: `meta_wayland_output_from_resource()`, `meta_wayland_output_get_monitor()`
- `src/wayland/meta-wayland-idle-inhibit.c/.h`: `meta_wayland_idle_inhibit_set_ignore_func()`
- `src/wayland/meta-wayland-client-private.h`: `META_WAYLAND_CLIENT_CAPS_LAYER_SHELL`
- `src/core/window-private.h`: `meta_window_set_struts()`, `meta_window_set_stack_layer_override()`, `meta_window_set_shell_focus_policy()`

## How to test

- Automated: `meson test -C build wayland-layer-shell`. Runner `src/compositor/mutterland/tests/layer-shell-tests.c` (loads the plugin's layer-shell on top of the test shell), client `src/compositor/mutterland/tests/wayland-test-clients/layer-shell.c`. The suite is not part of the installed tests. Cases cover: lifecycle, invalid requests (every error enum), geometry (`geometry-*`), outputs (`output-*`), work areas (`work-area-*`), stacking (`stacking-*`), focus (`focus-*`), popups (`popup-*`), exposure policy (`policy-*`) and hardening (`hardening/*`).
- Manual, nested: `agents/test-run.sh test-layer-shell-display`, then `WAYLAND_DISPLAY=test-layer-shell-display gtk4-layer-demo` (unset `GDK_DEBUG` first; see Agent notes). Check repeated clicks, dropdowns, keyboard.
- Trace a real-session input failure: `TRACE=1 agents/test-run.sh <display>`, reproduce, inspect `/tmp/mutter-devkit-trace.log`.

## Compliance tracker

| Area | Status | Notes |
|---|---|---|
| Global advertised | done | Gated by `MUTTER_LAYER_SHELL` |
| Role/window creation | done | Windows typed `DOCK` (`DESKTOP` for background), created `placed = TRUE` |
| `already_constructed` | tested | Rejects committed or buffer-attached `wl_surface` |
| Initial empty commit / buffer only after ack | tested | Violations give `invalid_surface_state` |
| Configure serial tracking | tested | Unknown serial rejected; ack consumes that serial and older |
| Null-buffer unmap/remap | tested | Resets configure state |
| Double-buffered state | tested | Size/anchor/exclusive-edge checked on commit; bitfield/enum checked at request time |
| Size/anchor validation (`invalid_size`) | tested | Width 0 needs left+right, height 0 needs top+bottom |
| `invalid_anchor`, `invalid_keyboard_interactivity`, `invalid_exclusive_edge`, `invalid_layer` | tested | |
| Exclusive-edge v5 | tested | Single bit, must be anchored, inferred when unambiguous (`get_effective_exclusive_edge()`) |
| Output selection and hotplug/removal | tested | See Reference |
| Arrangement (margins, anchors, stretch, centering, multi-surface) | tested | See Reference |
| Exclusive zones / work-area struts | tested | Top, right, multiple, margin, zone `-1`, unmap, destroy |
| Stacking layers | tested | `stacking-layers`, `stacking-set-layer`, `stacking-fullscreen` (single monitor) |
| Skip taskbar/pager, undecorated, sticky, not movable/resizable | tested | Follows from DOCK/DESKTOP typing; asserted in tests |
| Keyboard `none` / `on_demand` / `exclusive` | tested | `focus-*` cases |
| Popups: parent validation, placement, dismissal | partial | `popup-valid`, `popup-parent-unmapped`, `popup-already-parented` |
| Popup explicit grabs, outside-click dismissal, nested popups | not tested | Uses Mutter's generic popup grab |
| Access control | done | Env-gated; `policy-off`, `policy-restricted` |
| Hardening (destroy ordering, abrupt exit, stress) | tested | See Reference |

## Reference

### Output handling
- A surface stores the monitor's connector, not a `MetaMonitor` (monitor objects are replaced on reconfiguration); the logical monitor is looked up on every configure/arrange.
- No `wl_output`: the pointer's monitor (fallback primary) is pinned at creation. If it disappears the surface moves to a new default and is reconfigured.
- Explicit output: if it disappears (or was already gone at `get_layer_surface`), `closed` is sent and the window destroyed; the client must destroy the layer surface.
- On every `monitors-changed`, mapped surfaces are reconfigured and re-arranged.

### Arrangement (`arrange_all()` in `layer-shell.c`)
Runs on every commit/map/unmap/destroy and `monitors-changed`.
- Eligible surfaces (state committed, not closed) are grouped by target monitor, sorted by creation order.
- Per monitor: `full` = monitor geometry, `usable` = full. Pass 1: surfaces with `exclusive_zone > 0`; pass 2: the rest. Within a pass, layers go overlay, top, bottom, background. Zone `-1` uses `full` as bounds, others use `usable`. Only mapped surfaces shrink `usable` (edge from `get_effective_exclusive_edge()` plus the margin on that edge).
- Box rules follow sway/wlroots: stretch when size 0 with opposite anchors, margins only on anchored edges, centering otherwise.
- Initial configure and pre-map size changes are sent by the pass. Once mapped, the pass moves/resizes the window and the window machinery asks the role for the configure (`role_configure`); the client's ack completes its serial.
- The plugin re-arranges once more from a `META_LATER_BEFORE_REDRAW` later after a map, since moving a window before Mutter shows it has no effect.

### Struts
The plugin sets one strut per mapped exclusive surface covering the band from the monitor edge to the new usable edge (margin-inclusive, includes earlier zones) via `meta_window_set_struts()`, and clears it on unmap, close and destroy. Layer windows are DOCK/DESKTOP typed so they are not constrained by their own strut. Maximize of a normal window is not tested directly (it uses the same work area).

### Stacking
`meta_window_set_stack_layer_override()`: background = `META_LAYER_DESKTOP`, bottom = `META_LAYER_BOTTOM`, top = `META_LAYER_TOP`, overlay = `META_LAYER_TOP + 1`. While a monitor is in fullscreen (`meta_display_get_monitor_in_fullscreen()`), its `top` surfaces drop to `META_LAYER_BOTTOM`, as in sway; `overlay` stays above. `in-fullscreen-changed` triggers a re-arrange. `set_layer` on a mapped surface restacks on commit. Within a layer, surfaces keep their order: `meta_window_raise()` and `meta_window_lower()` ignore overridden windows, so a click does not lift one surface over another (Noctalia's bar depends on this, see [NOCTALIA.md](NOCTALIA.md#known-issues)).

### Keyboard focus policy
`meta_window_set_shell_focus_policy(window, focusable, focus_on_click)` sets `window->input`, lets dock-type windows take focus on click, and releases focus when a window becomes unfocusable.
- `none`: unfocusable.
- `on_demand`: focusable and click-to-focus, never focused automatically.
- `exclusive` on top/overlay: focused on map/commit and re-focused whenever focus moves elsewhere (`notify::focus-window`); highest layer, then newest surface wins.
- `exclusive` on bottom/background behaves like `on_demand`.
- A `top` surface covered by a fullscreen window is unfocusable, including `exclusive` ones; focus returns when fullscreen ends.
- Unmapped surfaces are unfocusable, so closing an exclusive surface returns focus to the default window.
- An exclusive surface blocks the user from focusing normal windows by click (focus is taken back). This matches the protocol; note it for shell UX.

### Popups
- `meta_wayland_xdg_popup_set_parent_surface()` (called through `meta_wayland_plugin_popup_set_parent_surface()`) rejects a popup that already has a parent or was already committed (layer surface gets `invalid_surface_state`); wrong-interface resources are rejected by libwayland.
- Mutter accepts xdg popups with an initially NULL parent so layer-shell can adopt them; layer-parented popups are treated as external-parent popups (skip xdg-toplevel parent-overlap validation, null-parent paths guarded). Non-grab popups get `window->input = external_parent`.
- External-shell roles emit the surface `unmapped` signal when their buffer is removed (the window stays alive). A popup with an external parent is dismissed with `popup_done` rather than the client getting `not_the_topmost_popup`; the handler is disconnected after firing (this fixed a teardown crash).
- Placement relative to the layer window geometry is covered by `popup-valid`.

### Ping/pong
Layer surfaces must answer Mutter's is-alive ping or pointer focus is withdrawn (see Agent notes). `role_ping` pings through the client's bound `xdg_wm_base` (`meta_wayland_plugin_ping_client()`; the existing `xdg_wm_base.pong` handler completes it) and falls back to an immediate `meta_wayland_external_shell_role_pong()` if the client never bound it. Roles without a `ping` vtable entry now pong immediately.

### Related behaviour
- External role `apply_state` calls `meta_wayland_plugin_surface_finish_configure()` for commits carrying an ack, like xdg-shell (without it windows stayed 0x0).
- `meta_wayland_external_shell_role_ack_configure()` records the client's ack in pending state.
- `meta_window_calculate_bounds()` ignores a main logical monitor no longer in the layout (crashed when a monitor holding a resized layer window was removed).

### Hardening
Tests `hardening/surface-destroyed-first`, `hardening/abrupt-exit` (client vanishes holding a zone and exclusive keyboard focus) and `hardening/stress` (60 surfaces, all layers, varied map/unmap/destroy orders). If the `wl_surface` is destroyed before the layer surface, the layer-surface resource stays alive and inert (requests ignored, as the protocol specifies) instead of being destroyed, which used to kill the client on the next request. Remaining surfaces are re-arranged from a later, not from inside surface disposal (which crashed when focus moved mid-destroy).

## Known gaps

- Fullscreen stacking is not tested with several monitors.
- `get_popup` on an inert layer surface creates no `xdg_popup` resource.
- No automated pointer test of explicit popup grabs, outside-click dismissal or nested popups.
- Client-driven size changes after map are ignored (the compositor decides sizes); negative box sizes clamp to 0 rather than closing the surface.
- Scale/transform handling for layer surfaces has not been reviewed.
- Whether the shell's Alt-Tab hides layer surfaces is not verified (relies on skip_taskbar).
- `restricted` policy has no positive test (the harness cannot launch clients with caps) and no sandbox/security-context detection exists; a portal story is left for later.
- Manual `gtk4-layer-demo` retest pending (see Status).

## Agent notes

- **Upstream position (why this is a fork).** Mutter will not ship `zwlr_layer_shell_v1`. Upstream request [mutter#973](https://gitlab.gnome.org/GNOME/mutter/-/work_items/973) was closed by maintainer Jonas Ådahl on 2019-12-14: "For mutter, we don't want to support arbitrary third party panels etc, as that is not how GNOME is designed to work, so it's not the right place for this either." He added that libmutter users can implement their own Wayland protocols so a compositor can let users plug in whatever panel or notification provider they want. That is the route taken here: the protocol lives in the plugin, and the generic hooks in core are carried as fork patches (so this is not a drop-in plugin for stock Mutter). Do not propose these hooks upstream as "layer-shell support"; if upstreaming is ever tried, frame them as generic external-shell hooks.
- **Design rationale.** Protocol logic stays in the plugin; the external shell role is in the plugin too, and core gets only generic hooks (the plugin shell wrappers, struts, stack-layer override, focus policy, output lookup) so they are useful beyond layer-shell. An earlier in-core implementation (commit `95c0f8f677`, on `gnome-50`) was deliberately not followed.
- **Pointer/focus wedge (root cause).** Symptom: clicks work for a few seconds, then stop; an open popup can never be dismissed. Cause: layer surfaces never answered the ping. `MetaWaylandExternalShellRole` forwarded pings to a missing `vtable->ping`, so they were dropped; after `check-alive-timeout` (5000 ms) `meta_display_ping_timeout()` marked the window dead and `meta_wayland_pointer_focus_surface()` refused it focus (`wl_pointer.leave`, never another `enter`). Fix as in Reference (ping via `xdg_wm_base`, as wlroots compositors do).
- **Discarded workarounds** (all reverted once the cause was found): marking layer windows dock-like for pointer behavior (broke keyboard/Tab focus, since Mutter does not click-focus dock windows; DOCK typing is now used for other reasons and paired with `meta_window_set_shell_focus_policy()`), skip-taskbar/no-move-resize tweaks, speculative window-property changes in `layer-shell.c`. An early report that the wedge also happened without the plugin was a misattribution: the real-session trace showed the client was `gtk4-layer-demo` (layer surface `W0`/`W4` plus dropdown popups `W1`..`W9`).
- **How it was diagnosed (2026-11-18).** Real-session trace: damage regions showed the dropdown opening/closing until popup `W9` was never dismissed; the `display` debug topic then showed `Ping ... on window W0 timed out` exactly 5000 ms after the first ping, followed by `wl_pointer.leave` without `enter`. The devkit viewer was ruled out (it forwarded all 327 motions and 62 button events and Mutter's EIS server dispatched exactly the same counts; automated A/B across host type, Xwayland, viewer resize and fractional scale passed). Headless repro (untracked `build/input-repro/driver-layer.py`, drives `gtk4-layer-demo` via `org.gnome.Mutter.RemoteDesktop`) wedged deterministically at click 9 before the fix; after: 0 ping timeouts, pings answered in ~1 ms, 30/30 clicks with 15 popups opened and dismissed; the immediate-pong fallback verified over 20 clicks. Regression app `driver-popup.py` (plain xdg-toplevel GTK4 dropdown): 10/10 clicks after outside-click, Escape, keyboard and pointer dismissal.
- **Pitfalls.** Inherited `GDK_DEBUG=gl-no-fractional` makes this GTK build exit before connecting: unset `GDK_DEBUG` when testing `gtk4-layer-demo`. The user's session uses `focus-mode 'sloppy'`, which nested Mutter also reads (focus follows pointer entry, not clicks). With GNOME Shell as the outer host, the first click into the devkit viewer never reaches it (host quirk, not ours). The `set_layer` invalid-layer error is posted on the layer-surface resource (same as wlroots), so its code collides with `invalid_size` in the surface enum. A symbol exported for the plugin must also be exported from libmutter: check with `ldd -r build/src/compositor/mutterland/libmutterland.so | grep 'undefined symbol'` using build-tree `LD_LIBRARY_PATH`.
- **Rejected / alternative API shapes considered.** A per-window strut provider callback instead of `meta_window_set_struts()`; a `MetaPluginStackLayer` enum instead of the raw stack-layer override; a richer focus-policy struct (accepts pointer focus, may raise on click, MRU participation) instead of the two-flag `meta_window_set_shell_focus_policy()`. The simpler forms were enough.
- **Verification dates.** Lifecycle/validation/output/geometry/work-area/stacking/focus/popup/policy/hardening phases were built one at a time, each with test cases added to `wayland-layer-shell`; the checklist in the old tracker lagged the code (exclusive zones, struts, stacking and keyboard rows read "missing" while implemented and tested). Build-level validation 2026-11-18.
- **Prior art.** wlroots/sway/labwc for geometry and exclusive-zone rules.
- **Exposure.** `MUTTER_LAYER_SHELL=restricted` relies on compositor-launched clients being granted the cap; the test harness cannot grant caps.
