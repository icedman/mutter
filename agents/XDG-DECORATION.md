# XDG-DECORATION

`zxdg_decoration_manager_v1` server policy plus a shader-drawn window border (with resize handles and a drag strip) for Wayland toplevels. No titlebar, buttons or shadow.

**Status:** implemented. Protocol negotiation verified headless with `foot`. Rendering of colour, thickness, radius, corner clipping, edge continuity and focus swap is verified headless at scale 1 by `agents/test-visual.sh` ([VISUAL-CHECKS.md](VISUAL-CHECKS.md)). HiDPI, the `off` policy, protocol-error paths, teardown ordering, resize handles and the drag strip have not been run-tested visually or systematically.

## Features

- Global `zxdg_decoration_manager_v1` (v1) with per-toplevel `zxdg_toplevel_decoration_v1`. The compositor decides; client preference is advisory.
- Border on eligible windows: outer rounded rect minus inner rounded rect, content clipped to the inner rounded rect, 1px anti-aliased edges, focused/unfocused colours.
- Eight transparent resize handles over the ring and a drag strip under the top edge (move; double-click toggles maximize).

### Policy (`MUTTER_XDG_DECORATION`, env only)

| Value | Global advertised | Reply to initial/set/unset | Border |
|---|---|---|---|
| `server` (default) | yes | `SERVER_SIDE` | per `scope` |
| `client` | yes | `CLIENT_SIDE` | per `scope` |
| `off` | no | n/a | per `scope` |

Unknown value: `g_warning` and fall back to `off`. In `server` mode there is no titlebar, so pointer move/close is only via the drag strip, keybindings or IPC. Users who want client-side decorations set `MUTTER_XDG_DECORATION=client`.

### Protocol behavior

- `get_toplevel_decoration`: error `already_constructed` if the toplevel already has one; error `unconfigured_buffer` if a buffer is already attached; then sends `configure(mode)` (naturally followed by the first `xdg_surface.configure`).
- `set_mode`: must be 1 (client) or 2 (server) else `invalid_mode`; answered with the policy mode. `unset_mode` likewise. `destroy` removes the object; the border stays (it is a window property).
- Errors are posted on the new decoration object (where the spec defines them), so the object is created before validation.
- Later `set_mode`/`unset_mode` re-send `configure(mode)` and force a fresh toplevel configure by re-applying the frame rect with `meta_window_move_resize_frame()`. Not shown to emit a new serial.
- A decoration for an already-destroyed toplevel is an inert object.

### Border

- Eligible: Wayland, `META_WINDOW_NORMAL`, not transient, not fullscreen, and (when `scope=ssd`) negotiated server-side. Never on menus, popups, docks, layer-shell windows or X11 windows.
- Geometry: the ring overlays the outermost `thickness` px of the client's window geometry; no layout or size change.
- Rendering: `MetaBorderEffect`, a `ClutterOffscreenEffect` with a rounded-box SDF in a Cogl snippet (uniforms `size`, `thickness`, `radius`, `color`); inner radius is `max(radius - thickness, 0)`. Attached on `map`, detached on `destroy`; focus, fullscreen and size changes are synced; `thickness=0` attaches nothing. It rides on the window actor, so map/destroy/FLIP animations ([ANIMATION.md](ANIMATION.md)) apply.
- Handles: 8 reactive actors (edges `max(thickness, 6)` px, corners 2x) start resize grabs via `meta_window_begin_grab_op`; the `drag_height` strip starts a move; double-click (own 400 ms / 5 px detection) toggles maximize. No resize cursor (no plugin-level API).

## Config keys

- `border` object (`thickness`, `radius`, `color`, `color_unfocused`, `scope`, `resize_handles`, `drag_height`): [CONFIG.md](CONFIG.md#border). Precedence: defaults < config file < `MUTTER_BORDER` env (`thickness=2,radius=8,color=#88c0d0,...`). Read once at plugin start (no live reload). Invalid keys or values are warned and ignored. Default `scope` is `all`.
- `maximize_on_double_click`, `focus_follows_mouse`, `focus_mode`, `raise_on_click`: [CONFIG.md](CONFIG.md#window-behavior).
- `MUTTER_XDG_DECORATION` is env only; see [CONFIG.md](CONFIG.md#environment-variables).

## Source files

- `src/compositor/mutterland/xdg-decoration.{c,h}`: manager, per-toplevel objects, policy, `meta_xdg_decoration_window_is_ssd()`.
- `src/compositor/mutterland/window-border.{c,h}`: effect, eligibility, handles, `MUTTER_BORDER` and config parsing.
- `src/compositor/mutterland/default.c`: create/free, attach on `map`, detach on `destroy`.
- `src/meson.build`: `['xdg-decoration', 'unstable', 1, ]` in the protocol table.
- Core hooks: `meta_wayland_xdg_toplevel_resource_get_surface()` (`src/wayland/meta-wayland-xdg-shell.[ch]`), `meta_prefs_override_focus_mode()`, `meta_prefs_override_raise_on_click()` (`src/meta/prefs.h`; overrides are not persisted to GSettings).

## How to test

No dedicated script. Manual: nested run with `agents/test-run.sh`, then a client such as `foot` with `WAYLAND_DEBUG=client` to see `configure(2)` (server) or `configure(1)` (client); `wayland-info` lists the global. Visual checklist: colour/thickness/radius, clipped rounded corners, no seams at `MUTTER_DEBUG_DUMMY_MONITOR_SCALES=1.5`, focus colour flip, no border on fullscreen/popups/docks. Protocol-error and teardown cases (decoration twice, after first commit, `set_mode(99)`, toplevel destroyed first, client dies mid-negotiation) are untested.

## Known gaps

- `orphaned` error is not posted: the plugin cannot hook xdg_toplevel destruction. A client that destroys its toplevel but keeps the decoration alive leaves qdata on the longer-lived `wl_surface`; a new toplevel there would get `already_constructed` and `meta_xdg_decoration_window_is_ssd` could read stale state. Well-behaved clients destroy the decoration first, which steals the qdata (destructor uses `g_object_steal_qdata`; the destroy-notify only nulls `->surface`). Fix needs a core hook.
- Border scale assumes texture px per logical px from the resource scale; with a paint volume larger than the buffer rect (subsurfaces/popups) the ring may be offset or mis-scaled. Needs a visual check.
- FBO per bordered window; the window cannot be direct-scanned-out while the effect is attached. A rect-actor fast path for `radius == 0` is not built.
- Overlay covers client edge pixels (shadow/corners of CSD clients under `scope=all`); no reserved frame extents.
- X11/Xwayland windows are not bordered.
- No resize cursor on handles.
- Decoration policy has no live reload.

## Agent notes

- **Placement.** The protocol lives in the in-tree plugin (like `layer-shell.c`) so GNOME Shell, which loads its own plugin, never advertises SSD without something drawing it. Mutter core only gained the small hooks listed above.
- **Why a core accessor was needed.** `libmutterland.so` cannot resolve the unexported `get_type` symbols of `META_WAYLAND_SURFACE_ROLE` / `META_IS_WAYLAND_XDG_TOPLEVEL`, so `meta_wayland_xdg_toplevel_resource_get_surface()` was exported.
- **qdata.** The decoration is stored as qdata on the toplevel's `MetaWaylandSurface` (not the xdg surface), copying the `meta-wayland-xdg-dialog.c` pattern. State is kept in a file-static policy; manager resources outlive the plugin object. The decoration is never a global.
- **Why an effect, not a sibling actor.** Content must be clipped to the inner rounded rect, otherwise square client corners poke through a rounded border.
- **Offscreen padding.** `ClutterOffscreenEffect` pads its texture (`_clutter_actor_box_enlarge_for_effects`): width +3 px with origin at -2 px for integer sizes. The shader offsets the ring accordingly and uses the real resource scale (not texture width / buffer width); uniforms refresh in `paint_target` because `create_pipeline` only runs on FBO realloc. Outer edge coverage is `clamp(0.5 - d, 0, 1)` so straight edges are fully opaque.
- **Decisions.** Border-only SSD is the intended end state (drag strip added later). Default `scope` was changed from `ssd` to `all`. FBO cost accepted. Env config first, then `config.json` (adds a `json-glib` dependency to the plugin).
- **Rejected/deferred.** Reserving frame space via a core server-side-frame-extents notion (would touch `meta_window_frame_rect_to_client_rect`, maximize, struts); GSettings key; optional minimal titlebar.
- **Verification (headless, `--virtual-monitor`, `foot`, `WAYLAND_DEBUG=client`).** Global advertised; `configure(2)` for `server`, `configure(1)` for `client`; `set_mode(2)` answered; clean destroy; invalid `MUTTER_BORDER` entries warned and ignored; tree builds. No screenshot was ever taken.
- **Teardown stress.** Model future tests on the layer-shell teardown stress style (commit `d3652f4fa8`).
- **Code comment cites.** `README.md` cites ANIMATION.md only; no source comment cites XDG-DECORATION.md section numbers.
