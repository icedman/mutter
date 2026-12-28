# XDG-DECORATION

`zxdg_decoration_manager_v1` server policy plus a shader-drawn window border (with resize handles and a drag strip) for Wayland toplevels. An optional titlebar with title and buttons ([plan](#plan-titlebars)); no shadow.

**Status:** implemented. Protocol negotiation verified headless with `foot`. Rendering of colour, thickness, radius, corner clipping, edge continuity and focus swap is verified headless at scale 1 by `agents/test-visual.sh` ([VISUAL-CHECKS.md](VISUAL-CHECKS.md)). HiDPI, the `off` policy, protocol-error paths, teardown ordering, resize handles and the drag strip have not been run-tested visually or systematically.

## Features

- Global `zxdg_decoration_manager_v1` (v1) with per-toplevel `zxdg_toplevel_decoration_v1`. The compositor decides; client preference is advisory.
- Border on eligible windows: outer rounded rect minus inner rounded rect, content clipped to the inner rounded rect, 1px anti-aliased edges, focused/unfocused colours.
- Eight transparent resize handles over the ring and a drag strip under the top edge (move; double-click toggles maximize).

### Policy (`ssd` in the config, `MUTTER_XDG_DECORATION`)

The config switch is described in [CONFIG.md](CONFIG.md#ssd-and-titlebar). The variable, when set, overrides what clients are told:

| Value | Global advertised | Reply to initial/set/unset | Border |
|---|---|---|---|
| `server` (default) | yes | `SERVER_SIDE` | per `scope` |
| `client` | yes | `CLIENT_SIDE` | per `scope` |
| `off` | no | n/a | per `scope` |

Unknown value: `g_warning` and fall back to `off`. Without `"ssd": true` there is no titlebar, so pointer move/close is only via the drag strip, keybindings or IPC. Users who want client-side decorations set `"ssd": false`.

### Protocol behavior

- `get_toplevel_decoration`: error `already_constructed` if the toplevel already has one; error `unconfigured_buffer` if a buffer is already attached; then sends `configure(mode)` (naturally followed by the first `xdg_surface.configure`).
- `set_mode`: must be 1 (client) or 2 (server) else `invalid_mode`; answered with the policy mode, except that `"ssd": true` honours a request for client-side. `unset_mode` likewise. `destroy` removes the object; the border stays (it is a window property).
- Errors are posted on the new decoration object (where the spec defines them), so the object is created before validation.
- Later `set_mode`/`unset_mode` re-send `configure(mode)` and force a fresh toplevel configure by re-applying the frame rect with `meta_window_move_resize_frame()`. Not shown to emit a new serial.
- A decoration for an already-destroyed toplevel is an inert object.

### Border

- Eligible: Wayland, `META_WINDOW_NORMAL`, not transient (windows with a titlebar are eligible even then), not fullscreen, and (when `scope=ssd`) negotiated server-side. Never on menus, popups, docks, layer-shell windows or X11 windows.
- Geometry: the ring overlays the outermost `thickness` px of the client's window geometry; no layout or size change.
- Rendering: `MetaBorderEffect`, a `ClutterOffscreenEffect` with a rounded-box SDF in a Cogl snippet (uniforms `size`, `thickness`, `radius`, `color`); inner radius is `max(radius - thickness, 0)`. Attached on `map`, detached on `destroy`; focus, fullscreen and size changes are synced; `thickness=0` attaches nothing. It rides on the window actor, so map/destroy/FLIP animations ([ANIMATION.md](ANIMATION.md)) apply.
- Handles: 8 reactive actors (edges `max(thickness, 6)` px, corners 2x) start resize grabs via `meta_window_begin_grab_op`; the `drag_height` strip starts a move; double-click (own 400 ms / 5 px detection) toggles maximize. No resize cursor (no plugin-level API).

## Config keys

- `border` object (`thickness`, `radius`, `color`, `color_unfocused`, `scope`, `resize_handles`, `drag_height`): [CONFIG.md](CONFIG.md#border). Precedence: defaults < config file < `MUTTER_BORDER` env (`thickness=2,radius=8,color=#88c0d0,...`). Re-read when the config changes, see [Live reload](#live-reload). Invalid keys or values are warned and ignored. Default `scope` is `all`.
- `maximize_on_double_click`, `focus_follows_mouse`, `focus_mode`, `raise_on_click`: [CONFIG.md](CONFIG.md#window-behavior).
- `ssd` and `titlebar`: [CONFIG.md](CONFIG.md#ssd-and-titlebar), also reloaded live. `MUTTER_XDG_DECORATION`: see [CONFIG.md](CONFIG.md#environment-variables).

## Source files

- `src/compositor/mutterland/xdg-decoration.{c,h}`: manager, per-toplevel objects, policy, `meta_xdg_decoration_window_is_ssd()`.
- `src/compositor/mutterland/titlebar.{c,h}`: bar actor, eligibility, config.
- `src/compositor/mutterland/window-border.{c,h}`: effect, eligibility, handles, `MUTTER_BORDER` and config parsing.
- `src/compositor/mutterland/default.c`: create/free, attach on `map`, detach on `destroy`.
- `src/meson.build`: `['xdg-decoration', 'unstable', 1, ]` in the protocol table.
- Core hooks: `meta_wayland_xdg_toplevel_resource_get_surface()` (`src/wayland/meta-wayland-xdg-shell.[ch]`), `meta_prefs_override_focus_mode()`, `meta_prefs_override_raise_on_click()` (`src/meta/prefs.h`; overrides are not persisted to GSettings).

## How to test

No dedicated script. Manual: nested run with `agents/test-run.sh`, then a client such as `foot` with `WAYLAND_DEBUG=client` to see `configure(2)` (server) or `configure(1)` (client); `wayland-info` lists the global. Visual checklist: colour/thickness/radius, clipped rounded corners, no seams at `MUTTER_DEBUG_DUMMY_MONITOR_SCALES=1.5`, focus colour flip, no border on fullscreen/popups/docks. Protocol-error and teardown cases (decoration twice, after first commit, `set_mode(99)`, toplevel destroyed first, client dies mid-negotiation) are untested.

## Known gaps

- `orphaned` error is not posted: the plugin cannot hook xdg_toplevel destruction. A client that destroys its toplevel but keeps the decoration alive leaves qdata on the longer-lived `wl_surface`; a new toplevel there would get `already_constructed` and `meta_xdg_decoration_window_is_ssd` could read stale state. Well-behaved clients destroy the decoration first, which steals the qdata (destructor uses `g_object_steal_qdata`; the destroy-notify only nulls `->surface`). Fix needs a core hook.
- Border scale assumes texture px per logical px from the resource scale. Not checked with fractional or 2x scaling.
- FBO per bordered window; the window cannot be direct-scanned-out while the effect is attached. A rect-actor fast path for `radius == 0` is not built.
- Overlay covers client edge pixels (shadow/corners of CSD clients under `scope=all`); no reserved frame extents.
- X11/Xwayland windows are not bordered.

## Live reload

`decoration-reload.c` watches `config.json` and listens for `ReloadConfig`, and applies `ssd`, `titlebar` and `border` to open windows. A missing or unparsable file changes nothing. Environment overrides still win. Toplevels whose decoration mode changes get `zxdg_toplevel_decoration_v1.configure` followed by `xdg_surface.configure` (`meta_window_wayland_reconfigure()`), keeping the frame size of floating windows. Window-behavior keys are not reloaded.

Clients decide how they redraw: Alacritty shows only the close button after switching to client-side decoration, though a freshly started one shows all three.

## Plan: titlebars

A titlebar with title and window controls for toplevels that negotiate server-side decoration. **Phases 1 and 2 are implemented** (space, flat or gradient bar, title, buttons, click actions), switched by `"ssd"` in the config; keys in [CONFIG.md](CONFIG.md#ssd-and-titlebar). Claims marked *(to verify)* have not been checked in source or by running.

### As built

- Buttons come from `titlebar.buttons`, not GSettings `button-layout`: that defaults to close only and cannot be changed with the in-memory settings backend of the session. Glyphs are rasterized in `titlebar.c`; no icon theme or font is needed for them.
- Colours are in `config.json`, using the `background` vocabulary (`color`, `color2`, `shading`). With `titlebar.gtk_colors`, the header bar colours of the GTK stylesheet are the base (`gtk-colors.c`).
- The border effect rounds titlebar and client together, also for dialogs and with `thickness = 0`.
- Core: `meta_window_set_decoration_height()`. Configurations stay in frame space; the height is subtracted only when sent to the client, and becomes "applied" when the client commits the acked configuration.
- Popups are positioned from `meta_window_get_client_content_rect()`, which excludes the titlebar (`meta-wayland-xdg-shell.c`, `meta-window-wayland.c`, `constraints.c`).
- Size hints are unchanged: the rect conversions add the height, leaving a height of 0 (unset) alone.
- Checked headless with `foot` and a throw-away client: configured sizes floating, maximized, fullscreen and tiled without drift; popup position; mode changes and destroy at runtime; remap; stacks.
- Also checked: scrolling peeks, pans and workspace slides with animations; injected pointer input (move, top and right edge resize, double-click, click to focus), with and without `ssd`; a fixed-size client; the layout, Wayland and stacking test suites (119 passed).
- Phase 2 checked with injected input: maximize, restore, minimize, close, sliding off a button, hover, long titles. Middle and right click actions were not verified.
- Not checked: touch, HiDPI and fractional scale, moving between monitors, edge tiling, screencast and window screenshots. No titlebar test script is in the tree yet.

### Decision: who draws the titlebar

**Draw it in the plugin with Clutter, in the labwc manner.** No GTK widgets or helper process.

- Colours come from `config.json`, or from the GTK stylesheet's `@define-color` values; other `gtk.css` rules never apply.
- labwc is the model for the approach only, not for its `themerc` format. Check licence compatibility before copying any labwc code.
- `src/frames` (X11 only, built on XIDs and X properties) stays as it is for Xwayland.

#### Who will see these titlebars

GTK4 and libadwaita apps normally draw their own header bar and do not ask for server-side decoration, so they are unaffected. The titlebars are for clients that use `xdg-decoration`, such as Qt apps and many terminals and players *(to verify per app)*.

### Geometry: reserving the space

The frame rect includes the titlebar, so layout, border and IPC need no geometry changes. Zero by default, so GNOME Shell is unaffected.

```
configured height = frame.height - titlebar
committed frame   = client geometry height + titlebar
buffer.height     = frame.height - titlebar + custom.top + custom.bottom
buffer.y          = frame.y + titlebar - custom.top
```

### Which windows

Separate from border eligibility.

| Window | Titlebar |
|---|---|
| Negotiated `SERVER_SIDE` | Yes |
| Did not negotiate (CSD), even with `border.scope = all` | Never, or the app gets two |
| Transient dialog with SSD | Yes (the border skips transients) |
| Popups, menus, docks, layer-shell | No |
| Fullscreen | No |
| In a stack with tab bars | No; the tab bar already shows titles |
| Tiled, floating, maximized | Each switchable in config |
| Xwayland | No; `mutter-x11-frames` handles these |

### Protocol policy

With `"ssd": true`:

- No preference or `unset_mode`: `SERVER_SIDE`.
- Explicit `set_mode(client_side)`: honour it. A client that asks for this usually draws its own bar, so forcing server risks two. Otherwise preference is ignored as before.
- A runtime mode or fullscreen change must not apply new extents at once: the client can still commit old-size buffers before it acks, and the frame would drift. The height travels with the sent configuration (`MetaWaylandWindowConfiguration`) and take effect when it is acked and committed, as `meta_window_wayland_is_acked_fullscreen()` does for fullscreen.
- Destroying the decoration object switches back to no server-side decoration at the next commit, so clear the extents and titlebar then. Done on the explicit destroy request only, not on disconnect.
- Before the first `xdg_surface.configure`, set the extents directly.
- `"ssd": false` draws no border either, and answers `CLIENT_SIDE`; `MUTTER_XDG_DECORATION`, when set, overrides that.
- `MUTTER_XDG_DECORATION=client|off` still means no titlebars.

### Drawing

One actor per decorated window, a child of the `MetaWindowActor`, positioned at `frame - buffer`, so map, destroy, FLIP, pans and slides carry it.

- Background fill, `ClutterText` title (ellipsized, centred unless the buttons are in the way), buttons on either side.
- Button glyphs are rasterized in `titlebar.c`. Set and order come from `titlebar.buttons`. Buttons the window cannot use are hidden.
- States: focused, unfocused, hover, pressed, maximized.

#### Border conflict (resolved in phase 1)

`MetaBorderEffect` assumed the offscreen texture origin follows the actor allocation. Anything drawn outside it (a titlebar above the origin, or the title bar and shadow subsurfaces of a client-side decorated window such as Alacritty) misplaced the ring and clipped the window. `update_uniforms()` now derives the offsets from the actor's paint volume. The rounded clip encloses titlebar and client together, which also gives the titlebar rounded top corners.

Also check *(to verify)*: picking of a child outside the parent's allocation, and whether window screenshots and screencasts include it.

### Input

- Dragging the bar (mouse or touch) moves the window; a press on it focuses and raises, whatever `focus_mode` and `raise_on_click` say.
- Buttons act on release inside the button. The maximize button focuses and raises on press.
- Double, middle and right click read `meta_prefs_get_action_{double,middle,right}_click_titlebar()` (with `GSETTINGS_BACKEND=memory`, the schema defaults). Toggle maximize, minimize and lower are handled. There is no window menu.
- On titlebar windows the `H_MOVE` drag strip is off; the top resize edge stays above the bar.

### Phases

| Phase | Work | Done when |
|---|---|---|
| 1. Geometry (done) | Core hook, flat bar, eligibility, protocol policy, border fix, move | Sizes are right in every window state, with no drift |
| 2. Controls (done) | Title, buttons, click actions, touch | Usable with the mouse alone |
| 3. Theming (done) | Live reload; GTK colour files | Editing the config repaints open windows |

### Titlebar tests

Headless, in the style of the existing Wayland test clients and `agents/test-*.sh`:

- Configure size equals frame minus titlebar; the first commit yields frame = geometry plus titlebar.
- Maximize, tile and place at screen edges: the frame stays inside the work area, the titlebar stays reachable.
- Repeated configure and commit, maximize and restore, fullscreen and back: no size drift.
- Min and max size hints honoured.
- `set_mode` both ways at runtime; decoration object destroyed with the window mapped.
- Client with shadows that still accepts SSD (non-zero `custom_frame_extents`).
- Scale 2 and 1.5, moving between monitors of different scale.
- Teardown: client killed, toplevel destroyed before decoration.
- Visual check added to `agents/test-visual.sh` ([VISUAL-CHECKS.md](VISUAL-CHECKS.md)).

### Open questions

1. Titlebars on tiled windows by default? The plan says yes, switchable.
2. Honour explicit client-side requests? The plan says yes.

## Agent notes

- **Placement.** The protocol lives in the in-tree plugin (like `layer-shell.c`) so GNOME Shell, which loads its own plugin, never advertises SSD without something drawing it. Mutter core only gained the small hooks listed above.
- **Why a core accessor was needed.** `libmutterland.so` cannot resolve the unexported `get_type` symbols of `META_WAYLAND_SURFACE_ROLE` / `META_IS_WAYLAND_XDG_TOPLEVEL`, so `meta_wayland_xdg_toplevel_resource_get_surface()` was exported.
- **qdata.** The decoration is stored as qdata on the toplevel's `MetaWaylandSurface` (not the xdg surface), copying the `meta-wayland-xdg-dialog.c` pattern. State is kept in a file-static policy; manager resources outlive the plugin object. The decoration is never a global.
- **Why an effect, not a sibling actor.** Content must be clipped to the inner rounded rect, otherwise square client corners poke through a rounded border.
- **Offscreen padding.** `ClutterOffscreenEffect` pads its texture (`_clutter_actor_box_enlarge_for_effects`): width +3 px with origin at -2 px for integer sizes. The shader offsets the ring accordingly and uses the real resource scale (not texture width / buffer width); uniforms refresh in `paint_target` because `create_pipeline` only runs on FBO realloc. Outer edge coverage is `clamp(0.5 - d, 0, 1)` so straight edges are fully opaque.
- **Decisions.** Border-only SSD was the earlier end state; the [titlebar plan](#plan-titlebars) replaces it. Default `scope` was changed from `ssd` to `all`. FBO cost accepted. Env config first, then `config.json` (adds a `json-glib` dependency to the plugin).
- **Rejected/deferred.** GSettings key. Reserving frame space in core and a titlebar were deferred and are now [planned](#plan-titlebars).
- **Verification (headless, `--virtual-monitor`, `foot`, `WAYLAND_DEBUG=client`).** Global advertised; `configure(2)` for `server`, `configure(1)` for `client`; `set_mode(2)` answered; clean destroy; invalid `MUTTER_BORDER` entries warned and ignored; tree builds. No screenshot was ever taken.
- **Teardown stress.** Model future tests on the layer-shell teardown stress style (commit `d3652f4fa8`).
- **Code comment cites.** `README.md` cites ANIMATION.md only; no source comment cites XDG-DECORATION.md section numbers.
