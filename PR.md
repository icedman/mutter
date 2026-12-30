# Upstreamable changes to Mutter core

Inventory of what the `mutterland` branch changes **outside** `src/compositor/mutterland/` (the plugin) and `agents/` (docs and test scripts), and how it could be split into patches for `gitlab.gnome.org/GNOME/mutter`.

- **Baseline:** tag `50.7` (the last upstream merge, `85828beb2b`). Compare with `git diff 50.7 -- . ':!src/compositor/mutterland' ':!agents' ':!PR.md'`.
- **Size:** 41 files, +2539/-52. About 830 added lines are C code and headers (26 files), 1359 are protocol XML, 332 are fork packaging and 18 are build files. About 1900 lines are in new files (the plugin shell facade, five protocol XML files and fork packaging).
- **Layer-shell:** the role, protocol XML and tests are in the plugin, not core (commit `820643d8f1`).
- **Caveat:** nothing here has been rebased onto upstream `main`. The base is GNOME 50.7 and upstream expects patches against `main`, so each patch needs a port. Upstream rejects "exports for an out-of-tree plugin" without an in-tree user. The patches below are ordered so that each one is useful alone, or ships with the in-tree consumer that justifies it.

## Summary

| # | Patch | Files | Upstream fit |
|---|---|---|---|
| 1 | Bug fixes found while running a tiling shell | `src/core/window.c`, `src/wayland/meta-wayland-xdg-shell.c`, `src/wayland/meta-wayland-idle-inhibit.c` | **Good.** Standalone, small. |
| 2 | xdg-popup without a parent (`xdg_surface.get_popup(parent=null)`) | `src/wayland/meta-wayland-xdg-shell.{c,h}` | **Good.** Needs an in-tree caller. |
| 3 | Shell-controlled window policy (struts, stack layer, focus) | `src/core/window.c`, `window-private.h` | Medium. Needs a consumer. |
| 4 | Pref overrides for focus mode and raise-on-click | `src/core/prefs.c`, `src/meta/prefs.h` | Low to medium. |
| 5 | Capture-restricted switch for window screencasts | `src/compositor/compositor.c`, `src/meta/compositor.h`, `src/backends/meta-screen-cast-window-stream-src.c` | Medium. Fits a session-lock story. |
| 6 | Plugin shell facade (lets a plugin implement a shell protocol) | `src/wayland/meta-wayland-plugin-shell.{c,h}`, `meta-wayland-client-private.h` | **Poor.** Exports for an out-of-tree plugin. |
| 7 | Other Wayland exports, hooks and helpers | `meta-wayland-input.h`, `meta-wayland-seat.h`, `meta-wayland-outputs.{c,h}`, `meta-wayland-region.h`, `meta-wayland-idle-inhibit.{c,h}`, `meta-wayland-xdg-shell.{c,h}` | Only with their consumers (plugin protocols). |
| 8 | Backend visibility exports used by the plugin | `src/backends/*.h`, `src/backends/meta-monitor-manager.c` | Do not upstream without an in-tree user. |
| 9 | Build: `json-glib`, protocol list, `subdir` | `meson.build`, `src/meson.build` | Plugin-specific. Do not upstream as is. |
| 10 | Fork packaging (not for upstream) | `data/mutterland/`, `mutterland.py`, `README.md`, `.gitignore` | Stays in the fork. |
| 11 | Unrelated drive-by | `mdk/mdk-monitor.c`, `clutter/clutter/clutter-stage-private.h` | Trivial; see below. |

## 1. Bug fixes (standalone)

Safe to send first. Each can be its own MR with a reproducer (but see the retry problem in the idle-inhibit item).

- **`window_would_mostly_be_covered_by_always_above_window()` divides by a zero window area** (`src/core/window.c`). It returns `FALSE` if the frame rect has no area. This is hit when a popup is shown again before its first configure.
- **`meta_window_calculate_bounds()` uses a logical monitor that is already gone** (`src/core/window.c`). During a monitor layout change the window can still point at a removed `MetaLogicalMonitor`. The patch checks that it is still in the manager's list and otherwise treats it as no monitor.
- **`on_parent_surface_unmapped()` in `meta-wayland-xdg-shell.c`** posts `NOT_THE_TOPMOST_POPUP` once per signal emission. It now disconnects after the first call. `xdg_popup.reposition`, `apply_state`, `post_apply_state` and `configure` also tolerate a popup whose parent is gone (`NULL` parent surface or window).
- **Idle inhibitors get stuck** (`src/wayland/meta-wayland-idle-inhibit.c`, commit `b7a7614860`). A failed `Inhibit`, `UnInhibit` or proxy creation left the inhibitor in a transient state. The patch resets the state, frees the leaked `session_proxy`, and re-evaluates when the surface or actor is destroyed.
  - **Fix before sending:** a failed `Inhibit` sets `UNINHIBITED` and calls `update_inhibition()`, which calls `Inhibit` again at once. With no `org.freedesktop.ScreenSaver` service this looks like an endless retry loop (found by reading the code, not reproduced).
  - Drop or demote the `g_message()` logging (it prints window titles) and leave the ignore hook (patch 7) out of this MR.

## 2. xdg-popup with no parent

`xdg_surface.get_popup(parent=null)` is currently rejected with the message "Mutter does not yet support specifying parent surfaces via other protocols". Patch:

- Accepts a null parent in `xdg_surface_constructor_get_popup()`.
- Adds `meta_wayland_xdg_popup_set_parent_surface()` so another protocol (layer-shell's `get_popup`) can assign the parent before the first commit. The plugin reaches it through `meta_wayland_plugin_popup_set_parent_surface()` (patch 6).
- Allows `xdg_popup.grab` before the parent is assigned (commit `5ded18697e`; Quickshell grabs first).
- Allows a fresh `xdg_popup` on a reused `wl_surface` to get a parent (commit `3afb129ca0`). GTK and others keep the `wl_surface` for every menu show.
- Posts `INVALID_POPUP_PARENT` if the popup is committed without a parent.
- Dismisses the popup with `popup_done` (instead of a protocol error) when a shell-owned parent goes away.
- For a shell-owned parent, gives a grabbing popup input focus (`window->input = TRUE`) and skips the check that the popup overlaps or touches its parent.

The xdg-shell spec allows a null parent when another protocol supplies one. A parent assigned this way is always treated as shell-owned, so the patch no longer depends on the external shell role. **It still has no in-tree caller:** `set_parent_surface()` is only used by the plugin, through patch 6. A standalone test can cover only the missing-parent error; the popup tests are in the plugin's layer-shell suite.

## 3. Shell-controlled window policy

Core `MetaWindow` additions that let a shell decide what normally comes from window type or client properties.

| API | Purpose |
|---|---|
| `meta_window_set_struts()` | Replace struts for windows whose struts do not come from X11 properties (layer-shell exclusive zones). Compares old and new, invalidates work areas only on change. |
| `meta_window_set_stack_layer_override()` | Pick the `MetaStackLayer` of a window and restack it. `meta_window_get_default_layer()` honors it. While set, `meta_window_raise()` and `meta_window_lower()` leave the window in place. |
| `meta_window_set_shell_focus_policy()` | Make a dock-like window unfocusable (and hand focus off) or focusable on click. Adds `focus_on_click`, checked in `meta_window_handle_ungrabbed_event()` in place of the hard-coded "never focus docks". |

New fields in `MetaWindow`: `has_stack_layer_override`, `stack_layer_override`, `focus_on_click`. The three functions are `META_EXPORT_TEST` and are called only from the plugin (`layer-shell.c`, `session-lock.c`), so upstream has no in-tree user for them.

Upstream concern: with no in-tree consumer these will be refused. They are only justified together with an in-tree shell-protocol implementation, which this tree no longer has in core.

## 4. Pref overrides

`meta_prefs_override_focus_mode()` and `meta_prefs_override_raise_on_click()` (public, `META_EXPORT`) shadow the GSettings values without writing them, and queue the usual `META_PREF_*` change notification. A plugin with its own config (Mutterland's `config.json`) uses them to set focus-follows-mouse and raise-on-click.

Upstream concern: a plugin can already read GSettings. Expect pushback and prepare an alternative (for example a `MetaSettings` hook or documenting a GSettings backend override). Low priority.

## 5. Capture-restricted switch

- `meta_compositor_set_capture_restricted()` and `meta_compositor_is_capture_restricted()` (`META_EXPORT`, stored in `MetaCompositorPrivate`).
- `meta-screen-cast-window-stream-src.c` writes black frames (zeroed memory buffer or a cleared framebuffer) while it is set. Streams stay alive.

Why: a session lock covers the stage, but a per-window screencast reads window actors directly and would leak locked content. Stage-based captures already see the lock surface. Upstream's gnome-shell handles this elsewhere, so this fits best as part of a proposed session-lock feature or on its own with a screen-cast test (`src/tests/screen-cast-*`) as the consumer.

## 6. Plugin shell facade

`wlr-layer-shell` and the surface role behind it now live in the plugin (`src/compositor/mutterland/`: `external-shell-role.{c,h}`, `layer-shell.c`, `protocol/`, `tests/`). `session-lock.c` uses the same role. Core keeps only what the plugin cannot do by itself.

`src/wayland/meta-wayland-plugin-shell.{c,h}` (145 + 74 lines) holds thin `META_EXPORT` wrappers around private functions:

| Wrapper (`meta_wayland_plugin_...`) | Use |
|---|---|
| `shell_surface_get_type` | Parent type of the plugin's role (`MetaWaylandShellSurface`). |
| `surface_assign_role`, `role_get_surface` | Assign the role and find its surface. |
| `shell_surface_create_window`, `shell_surface_destroy_window` | Window lifetime. |
| `surface_finish_configure`, `surface_notify_unmapped`, `surface_pong` | Commit, unmap and is-alive handling. |
| `surface_get_toplevel` | Match popups and subsurfaces to lock surfaces. |
| `popup_set_parent_surface`, `ping_client` | xdg-shell helpers (their code stays in `meta-wayland-xdg-shell.c`). |

Also in core: `META_WAYLAND_CLIENT_CAPS_LAYER_SHELL` in `meta-wayland-client-private.h`, which gates which clients see the global in restricted mode.

- The plugin reads surface state (buffer, commit history, pending state) straight from the private structs (`surface-state.h`), so `meta-wayland-surface*` has no changes against 50.7.
- The role's GType is static inside a loadable module, so the plugin now makes itself resident (`g_module_check_init()` in `default.c`).
- The layer-shell tests (69 cases) run with `meson test wayland-layer-shell` from the plugin directory. They are no longer part of the installed tests.
- **Known gap:** `MUTTER_LAYER_SHELL=restricted` appears to block every client, because no code grants the layer-shell capability (`meta-service-channel.c` grants only X11 interop).

Upstream position: keep this in the fork. Upstream is unlikely to take exports for an out-of-tree plugin. GNOME has also historically not wanted `wlr-layer-shell`; proposing it would mean moving the role and protocol back into core.

## 7. Other Wayland exports and helpers

Exports and hooks for the plugin that are still spread across private headers, outside the patch 6 facade. They could be gathered into it next.

| Symbol | Change |
|---|---|
| `meta_wayland_input_attach_event_handler`, `_detach_event_handler`, `meta_wayland_event_handler_chain_up_get_focus_surface`, `_chain_up_focus`, `meta_wayland_seat_get_input` | `META_EXPORT` (`session-lock.c` confines input with an event handler). |
| `meta_wayland_output_from_resource()` | **New**, `META_EXPORT_TEST`. wl_output resource to `MetaWaylandOutput` with an instance check. |
| `meta_wayland_output_get_monitor`, `meta_wayland_region_peek_region` | `META_EXPORT_TEST`. |
| `meta_wayland_xdg_toplevel_resource_get_surface()` | **New**, `META_EXPORT` (`xdg-decoration.c`). |
| `meta_wayland_outputs_readvertise()` | **New**, `META_EXPORT`. Re-announces the `wl_output` globals after the gamma manager exists, because DMS only records outputs announced after it. A client workaround; poor upstream fit. |
| `meta_wayland_idle_inhibit_set_ignore_func()` | **New**, `META_EXPORT`. Lets the plugin ignore inhibitors on some surfaces (`layer-shell.c`, for bars that keep the session from idling). |

Note: `META_EXPORT` symbols are in the public libmutter ABI, and upstream avoids exporting from private `src/wayland/` headers. This applies to these symbols and to the whole patch 6 facade.

## 8. Backend visibility exports

`META_EXPORT_TEST` additions in `meta-color-device.h` (calibration functions), `meta-logical-monitor-private.h` (`get_transform`), `meta-monitor-manager-private.h` (scale helpers, `get_layout_mode`, `is_config_applicable`), `meta-monitor-private.h` (`get_spec`), and `meta-monitor-manager.c` (`is_config_applicable` loses `static`). Despite the macro's name, the callers are the plugin: `gamma-control.c` (calibration) and `output-management.c` (the rest). Drop from any upstream series.

## 9. Build changes

- `meson.build`: `json_glib_dep` for the plugin's config and IPC. Not needed by core.
- `src/meson.build`: adds `ext-background-effect`, `ext-data-control`, `ext-foreign-toplevel-list`, `ext-idle-notify`, `ext-session-lock`, `ext-workspace`, `xdg-decoration` (all from the system `wayland-protocols`, no XML in tree) and five `wlr-*` XML files as private protocols (`wlr-foreign-toplevel-management`, `wlr-gamma-control`, `wlr-output-management`, `wlr-output-power-management`, `wlr-screencopy`), all used only by the plugin. Also `subdir('compositor/mutterland')`, its `tests` subdirectory, and the two facade sources.
- The five XML files (1359 lines) could move next to the plugin, as `wlr-layer-shell` did.

## 10. Fork-only (do not upstream)

`data/mutterland/` (session script, systemd units, portal config), `mutterland.py` (install helper), `README.md` section, `.gitignore` (`*.wraplock`), and everything in `agents/`.

## 11. Drive-by changes

- `clutter/clutter/clutter-stage-private.h`: `CLUTTER_EXPORT` on `clutter_stage_get_views_for_rect()`. Used by the plugin's session lock (`session-lock.c`). Upstream will want an in-tree user.
- `mdk/mdk-monitor.c`: two `g_debug()` lines for button events. Harmless, only worth sending with other mdk work.

## Suggested submission order

1. Patch 1 (bug fixes), one MR per fix (idle-inhibit after its retry problem is fixed), each with a reproducer or a test in `src/tests/`.
2. Patch 5 (capture restriction), with a screen-cast test.
3. Patch 2 (null-parent xdg-popup), once there is an in-tree protocol that assigns the parent, or as a discussion MR. Test in `src/tests/wayland-xdg-shell-tests.c`.
4. Keep 3, 4, 6, 7, 8, 9, 10, 11 in the fork.

## Not verified

- No patch here has been built against current upstream `main`, and none has been run through upstream CI. The base is `50.7`, which is on the `gnome-50` stable branch.
- With the move applied, the layer-shell (69 cases), xdg-shell, xdg-foreign, idle-inhibit and layout tests and `agents/test-session-lock.sh` passed. The full `meson test` suite was not run, nothing was installed, and it was not tried in a real session.
- Line counts come from `git diff --numstat 50.7`, excluding the plugin, `agents/` and this file. The upstream-fit assessments are my judgment, not maintainer feedback.
- The claim that GNOME has declined `wlr-layer-shell` rests on general knowledge of upstream policy; check the issue tracker before citing it.
