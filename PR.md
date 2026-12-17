# Upstreamable changes to Mutter core

Inventory of what the `mutterland` branch changes **outside** `src/compositor/mutterland/` (the plugin) and `agents/` (docs and test scripts), and how it could be split into patches for `gitlab.gnome.org/GNOME/mutter`.

- **Baseline:** tag `50.6` (the last upstream merge, `db69fb6cb6`). Compare with `git diff 50.6 mutterland -- . ':!src/compositor/mutterland' ':!agents'`.
- **Size:** 47 files, +5462/-40, of which about 3700 lines are new files (layer-shell role, tests, protocol XML).
- **Caveat:** nothing here has been rebased onto upstream `main`. The base is GNOME 50.6 and upstream expects patches against `main`, so each patch needs a port. Upstream rejects "exports for an out-of-tree plugin" without an in-tree user. The patches below are ordered so that each one is useful alone, or ships with the in-tree consumer that justifies it.

## Summary

| # | Patch | Files | Upstream fit |
|---|---|---|---|
| 1 | Bug fixes found while running a tiling shell | `src/core/window.c`, `src/wayland/meta-wayland-xdg-shell.c` | **Good.** Standalone, small. |
| 2 | xdg-popup without a parent (`xdg_popup.get_popup(parent=null)`) | `src/wayland/meta-wayland-xdg-shell.{c,h}` | **Good.** Fixes a known TODO. |
| 3 | Shell-controlled window policy (struts, stack layer, focus) | `src/core/window.c`, `window-private.h` | Medium. Needs a consumer. |
| 4 | Pref overrides for focus mode and raise-on-click | `src/core/prefs.c`, `src/meta/prefs.h` | Low to medium. |
| 5 | Capture-restricted switch for window screencasts | `src/compositor/compositor.c`, `src/meta/compositor.h`, `src/backends/meta-screen-cast-window-stream-src.c` | Medium. Fits a session-lock story. |
| 6 | External shell surface role and `wlr-layer-shell` | `src/wayland/meta-wayland-external-shell-role.{c,h}`, tests, protocol XML | **Contentious.** GNOME has declined layer-shell before. |
| 7 | Wayland event-handler and helper exports | `meta-wayland-input.h`, `meta-wayland-seat.h`, `meta-wayland-outputs.{c,h}`, `meta-wayland-surface*.{c,h}`, `meta-wayland-region.h`, `meta-wayland-client-private.h` | Only with its consumers (6, plugin protocols). |
| 8 | Test-only visibility exports | `src/backends/*.h`, `src/backends/meta-monitor-manager.c` | Only with tests that use them. |
| 9 | Build: `json-glib`, protocol list, `subdir` | `meson.build`, `src/meson.build` | Plugin-specific. Do not upstream as is. |
| 10 | Fork packaging (not for upstream) | `data/mutterland/`, `mutterland.py`, `README.md`, `.gitignore` | Stays in the fork. |
| 11 | Unrelated drive-by | `mdk/mdk-monitor.c`, `clutter/clutter/clutter-stage-private.h` | Trivial; see below. |

## 1. Bug fixes (standalone)

Safe to send first. Each can be its own MR with a reproducer.

- **`window_would_mostly_be_covered_by_always_above_window()` divides by a zero window area** (`src/core/window.c`). It returns `FALSE` if the frame rect has no area. This is hit when a popup is shown again before its first configure.
- **`meta_window_calculate_bounds()` uses a logical monitor that is already gone** (`src/core/window.c`). During a monitor layout change the window can still point at a removed `MetaLogicalMonitor`. The patch checks that it is still in the manager's list and otherwise treats it as no monitor.
- **`on_parent_surface_unmapped()` in `meta-wayland-xdg-shell.c`** posts `NOT_THE_TOPMOST_POPUP` unconditionally and runs once per signal. It now disconnects after the first call. It also makes `xdg_popup.reposition`, `apply_state`, `post_apply_state` and `configure` tolerate a popup whose parent is gone (`NULL` parent surface or window).
- **Popup re-show with a reused `wl_surface`** (commit `3afb129ca0`). GTK keeps the `wl_surface` and creates a new `xdg_popup` on it for every menu show. The setup state must not depend on the surface's commit history.

## 2. xdg-popup with no parent

`xdg_surface.get_popup(parent=null)` is currently rejected with the message "Mutter does not yet support specifying parent surfaces via other protocols". Patch:

- Accepts a null parent in `xdg_surface_constructor_get_popup()`.
- Adds `meta_wayland_xdg_popup_set_parent_surface()` so another protocol (layer-shell's `get_popup`, `xdg_foreign`-style) can assign the parent before the first commit.
- Posts `INVALID_POPUP_PARENT` if the popup is committed without a parent.
- Dismisses the popup with `popup_done` (instead of a protocol error) when a shell-owned parent goes away.

This is required by the xdg-shell spec (null parent is allowed when another protocol supplies one). It is useful for any protocol that defines popups (for example `ext-` or `wlr-` shells), so it can be proposed without layer-shell.

## 3. Shell-controlled window policy

Core `MetaWindow` additions that let a shell decide what normally comes from window type or client properties.

| API | Purpose |
|---|---|
| `meta_window_set_struts()` | Replace struts for windows whose struts do not come from X11 properties (layer-shell exclusive zones). Compares old and new, invalidates work areas only on change. |
| `meta_window_set_stack_layer_override()` | Pick the `MetaStackLayer` of a window and restack it. `meta_window_get_default_layer()` honors it. |
| `meta_window_set_shell_focus_policy()` | Make a dock-like window unfocusable (and hand focus off) or focusable on click. Adds `focus_on_click`, checked in `meta_window_handle_ungrabbed_event()` in place of the hard-coded "never focus docks". |

New fields in `MetaWindow`: `has_stack_layer_override`, `stack_layer_override`, `focus_on_click`. The three functions are `META_EXPORT_TEST` and are called only from the plugin (`layer-shell.c`, `session-lock.c`), so upstream has no in-tree user for them.

Upstream concern: with no in-tree consumer these will be refused. They are only justified together with patch 6 or another in-tree shell-protocol implementation.

## 4. Pref overrides

`meta_prefs_override_focus_mode()` and `meta_prefs_override_raise_on_click()` (public, `META_EXPORT`) shadow the GSettings values without writing them, and queue the usual `META_PREF_*` change notification. A plugin with its own config (Mutterland's `config.json`) uses them to set focus-follows-mouse and raise-on-click.

Upstream concern: a plugin can already read GSettings. Expect pushback and prepare an alternative (for example a `MetaSettings` hook or documenting a GSettings backend override). Low priority.

## 5. Capture-restricted switch

- `meta_compositor_set_capture_restricted()` and `meta_compositor_is_capture_restricted()` (`META_EXPORT`, stored in `MetaCompositorPrivate`).
- `meta-screen-cast-window-stream-src.c` writes black frames (zeroed memory buffer or a cleared framebuffer) while it is set. Streams stay alive.

Why: a session lock covers the stage, but a per-window screencast reads window actors directly and would leak locked content. Stage-based captures already see the lock surface. Upstream's gnome-shell handles this elsewhere, so this fits best as part of a proposed session-lock feature or on its own with a screen-cast test (`src/tests/screen-cast-*`) as the consumer.

## 6. External shell role and `wlr-layer-shell`

The largest piece, and the most likely to be rejected in its current form.

- **New:** `src/wayland/meta-wayland-external-shell-role.{c,h}` (about 490 lines). A `MetaWaylandShellSurface` subclass with a vtable (`commit`, `map`, `unmap`, `destroy`, `configure`, `managed`, ...) that lets a plugin implement a shell protocol without Mutter core knowing the protocol. `META_WAYLAND_CLIENT_CAPS_LAYER_SHELL` in `meta-wayland-client-private.h` gates which clients may bind it.
- **New:** `src/wayland/protocol/wlr-layer-shell-unstable-v1.xml`, plus `src/tests/wayland-layer-shell-tests.c` (1040 lines) and `src/tests/wayland-test-clients/layer-shell.c` (1669 lines), registered in `src/tests/meson.build` and `wayland-test-clients/meson.build`.
- **Supporting:** `meta_wayland_xdg_shell_ping_client()` (layer-shell has no ping, so is-alive checks go through `xdg_wm_base`), `meta_wayland_xdg_toplevel_resource_get_surface()`.

Upstream position: GNOME has historically not wanted `wlr-layer-shell`. Options:

1. Submit patches 1, 2, 3, 5 on their own merits and keep 6 in the fork. (Recommended.)
2. Submit 6 as a draft MR for discussion only, with the exposure policy (`MUTTER_LAYER_SHELL`) off by default.
3. Propose only the generic `ExternalShellRole` as a plugin extension point. The protocol implementation is already in the plugin (`src/compositor/mutterland/layer-shell.c`), so core holds only the role, the XML and the tests; the XML could move to the plugin.

The test client and tests are the strongest part of this change and have value if layer-shell is ever accepted.

## 7. Wayland exports and helpers

These expose existing internals so a plugin can build protocols. Each is one or two lines.

| Symbol | Change |
|---|---|
| `meta_wayland_input_attach_event_handler`, `_detach_event_handler`, `meta_wayland_event_handler_chain_up_get_focus_surface`, `_chain_up_focus`, `meta_wayland_seat_get_input` | `META_EXPORT` (`session-lock.c` confines input with an event handler). |
| `meta_wayland_output_from_resource()` | **New.** wl_output resource to `MetaWaylandOutput` with an instance check. |
| `meta_wayland_surface_has_buffer`, `_has_ever_committed`, `_has_pending_buffer_attached`, `meta_wayland_surface_state_has_new_buffer` | **New** accessors, `META_EXPORT_TEST`. |
| `meta_wayland_surface_get_pending_state`, `_get_buffer`, `_get_toplevel`, `meta_wayland_region_peek_region` | `META_EXPORT_TEST`. |

Note the discrepancy to fix before sending: `META_EXPORT` symbols are in the public libmutter ABI. `meta_wayland_input_*` is declared in a private header but exported, which upstream does not do for `src/wayland/` today. Either keep these out of the series, or move the plugin API to a proper `src/meta/` header.

## 8. Test-only visibility

`META_EXPORT_TEST` additions in `meta-color-device.h` (calibration functions), `meta-logical-monitor-private.h` (`get_transform`), `meta-monitor-manager-private.h` (scale helpers, `get_layout_mode`, `is_config_applicable`), `meta-monitor-private.h` (`get_spec`), and `meta-monitor-manager.c` (`is_config_applicable` loses `static`). Only useful with a test that calls them; none is included in this tree outside the plugin's own tests. Drop from any upstream series.

## 9. Build changes

- `meson.build`: `json_glib_dep` for the plugin's config and IPC. Not needed by core.
- `src/meson.build`: adds `ext-background-effect`, `ext-data-control`, `ext-foreign-toplevel-list`, `ext-idle-notify`, `ext-session-lock`, `ext-workspace`, `xdg-decoration` (all from the system `wayland-protocols`, no XML in tree) and five `wlr-*` XML files as private protocols (`wlr-foreign-toplevel-management`, `wlr-gamma-control`, `wlr-layer-shell`, `wlr-output-management`, `wlr-screencopy`). All are only used by the plugin, except `wlr-layer-shell` (patch 6). Also `subdir('compositor/mutterland')` and the two external-shell sources.
- Protocol XML for the plugin protocols could live next to the plugin if they stay out of core.

## 10. Fork-only (do not upstream)

`data/mutterland/` (session script, systemd units, portal config), `mutterland.py` (install helper), `README.md` section, `.gitignore` (`*.wraplock`), and everything in `agents/`.

## 11. Drive-by changes

- `clutter/clutter/clutter-stage-private.h`: `CLUTTER_EXPORT` on `clutter_stage_get_views_for_rect()`. Used by the plugin's blur and screencopy code. Upstream will want an in-tree user.
- `mdk/mdk-monitor.c`: two `g_debug()` lines for button events. Harmless, only worth sending with other mdk work.

## Suggested submission order

1. Patch 1 (bug fixes), one MR per fix, each with a reproducer or a test in `src/tests/`.
2. Patch 2 (null-parent xdg-popup), with a test in `src/tests/wayland-xdg-shell-tests.c`.
3. Patch 5 (capture restriction), with a screen-cast test.
4. Open an issue to gauge interest in a plugin-extensible external shell role (patches 3, 6, 7) before sending code.
5. Keep 4, 8, 9, 10, 11 in the fork.

## Not verified

- No patch here has been built against current upstream `main`, and none has been run through upstream CI or `meson test` in this session. The base is `50.6`, which is on the `gnome-50` stable branch.
- Line counts and file lists come from `git diff --stat 50.6 mutterland`. The upstream-fit assessments are my judgment, not maintainer feedback.
- The claim that GNOME has declined `wlr-layer-shell` rests on general knowledge of upstream policy; check the issue tracker before citing it.
