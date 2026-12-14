# XDG-DECORATION — simple border decoration for Mutter (in-tree)

Status: **v1 implemented on branch `xdg-decoration`** (protocol + border + env config; see §10 for what is verified and what is not). Branch context: `layer-shell` (see `agents/LAYER_SHELL.md`; this feature follows the same "protocol lives in the in-tree default plugin, core stays untouched where possible" approach).

Mutterland (`agents/MUTTERLAND.md`) is **reference only** — nothing here depends on it, builds on it, or reuses its code; its `xdgdecoration.c`/`effects.c` stubs are only a loose sketch of intent. Mutterland's layer-shell proxy approach is irrelevant and ignored.

Scope: a deliberately minimal decoration. **No titlebar, no buttons, no shadow.** A window is decorated by a **border** with three parameters:

| Parameter | Meaning | Default |
|---|---|---|
| `color` | RGBA border colour (focused / unfocused) | focused `#88c0d0`, unfocused `#4c566a` |
| `thickness` | border width, logical px (0 = none) | 2 |
| `radius` | outer corner radius, logical px (0 = square) | 0 |

Plus `xdg-decoration-unstable-v1`, so Wayland clients know the compositor draws the decoration and they should not.

---

## 1. Current state in this tree

- **No xdg-decoration anywhere**: nothing in `src/` references it. `src/meson.build` has the protocol table (`wayland_protocols`, ~line 1050–1095) and the system `wayland-protocols` package ships `unstable/xdg-decoration/xdg-decoration-unstable-v1.xml`.
- Wayland windows have **no server frame**: `MetaWindowWayland` frame rect == client window geometry; the only things outside it are CSD shadows/titlebars the client draws itself. (`window->decorated` / `mwm_decorated` in `window-private.h` are X11 frame concepts.)
- The in-tree default plugin (`src/compositor/plugins/default.c`) already hosts a Wayland global (`layer-shell.c`: `wl_global_create` + `meta_wayland_filter_manager` access filter + env-var exposure policy `MUTTER_LAYER_SHELL`), includes core-private headers (`wayland/meta-wayland-xdg-shell.h`, `wayland/meta-wayland-surface-private.h`, …) and is built with `mutter_includes`. That is the template.
- Precedent for a per-toplevel protocol object in core: `src/wayland/meta-wayland-xdg-dialog.c` — `wl_resource_get_user_data(toplevel_resource)` gives the `MetaWaylandXdgSurface`; the extension object is attached with `g_object_set_qdata_full` and cleared via the qdata destroy-notify. Copy this pattern verbatim.
- GNOME Shell loads its own plugin, not `default.c`, so if the feature lives in the default plugin it is naturally **invisible to GNOME Shell** (no one advertises SSD without something drawing it).

## 2. Placement decision

| Piece | Location | Why |
|---|---|---|
| Protocol (`zxdg_decoration_manager_v1`, `zxdg_toplevel_decoration_v1`) | **`src/compositor/plugins/xdg-decoration.c/.h`** (new, hosted by `default.c` like `layer-shell.c`) | Only advertise SSD where something draws it; zero core/shell impact |
| Border rendering | **`src/compositor/plugins/window-border.c/.h`** (new, `ClutterOffscreenEffect` on the `MetaWindowActor`) | Plugin-level visual policy, like the map/minimize effects already in `default.c` |
| Style config | env var now (§6), GSettings later | matches `MUTTER_LAYER_SHELL` precedent |
| Core change | none planned for v1; one optional item in §3.3 | keeps the diff reviewable |

Protocol XML wiring (the only `src/meson.build` change, same as other protocols):
```meson
  ['xdg-decoration', 'unstable', 1, ],
```
→ generates `xdg-decoration-unstable-v1-server-protocol.h`; the plugin already links `wayland_protocol_sources + wayland_protocol_server_headers` in `src/compositor/plugins/meson.build`. (`xdg-shell` is already in the table, so `xdg_toplevel_interface` resolves from libmutter's generated code — the duplicate-interface problem a plugin out-of-tree would have doesn't exist here.)

## 3. Protocol design

### 3.1 Objects

- **`zxdg_decoration_manager_v1`** — one global, version 1, created in `meta_xdg_decoration_new (MetaPlugin *)` (called from `default.c` `start`, freed with the plugin; mirror `meta_layer_shell_new/free`). Policy filter as for layer-shell (§6).
  - `destroy` — destroy the manager resource only (children survive).
  - `get_toplevel_decoration(id, toplevel)`:
    1. `xdg_surface = wl_resource_get_user_data (toplevel)` (must be a `MetaWaylandXdgToplevel`; `META_IS_WAYLAND_XDG_TOPLEVEL`).
    2. If the toplevel already has a decoration object (qdata) → protocol error `already_constructed` on the manager.
    3. If the surface already has a buffer attached/committed → error `unconfigured_buffer`.
    4. Create `zxdg_toplevel_decoration_v1` resource `id` (version = manager's), allocate `MetaXdgDecoration { resource, xdg_surface (weak), window state, requested_mode }`, attach with `g_object_set_qdata_full`.
    5. Send `configure(mode)` with the policy mode (see 3.2).
- **`zxdg_toplevel_decoration_v1`** — per-toplevel; **never a global** (the old Mutterland stub got this wrong).
  - `set_mode(mode)` — mode must be `1 client_side` or `2 server_side` else error `invalid_mode`; record `requested_mode` (informational), answer with the policy mode.
  - `unset_mode()` — same, requested mode = none.
  - `destroy` — decoration object goes away; **the border stays** (it is a window property, §4).
  - Event `configure(mode)`; per spec must be followed by `xdg_surface.configure`.
- Per-toplevel lifetime: the qdata destroy-notify (xdg-dialog pattern) nulls `decoration->xdg_surface` when the toplevel dies; the resource destructor frees `MetaXdgDecoration` and steals the qdata if the toplevel is still alive. `set_mode` after the toplevel is gone must be a harmless no-op.

### 3.2 Policy

Compositor decides; client preference is advisory.

| `MUTTER_XDG_DECORATION` | Global advertised | Reply to every set/unset/initial | Border |
|---|---|---|---|
| `server` (default) | yes | `SERVER_SIDE` | drawn on every Wayland toplevel (§4) |
| `client` | yes | `CLIENT_SIDE` | still drawn per `scope` (§4) |
| `off` | no | — | still drawn per `scope` |

### 3.3 Sending the follow-up `xdg_surface.configure`

- **Initial negotiation** (the common case): the object must be created before the first buffer attach; the first `xdg_surface.configure` is sent by Mutter after the client's initial commit, so the `configure(mode)` sent from `get_toplevel_decoration` is naturally followed by one. No extra work.
- **Later `set_mode`/`unset_mode`**: the mode normally doesn't change (fixed policy), so v1 simply re-sends `configure(mode)` and then forces a fresh toplevel configure. Candidate mechanism, to **verify when implementing**: re-apply the current frame rect via `meta_window_move_resize_frame (window, FALSE, x, y, w, h)` on the `MetaWindow` (`meta_wayland_surface_get_window (surface)`), which goes through `meta_window_wayland_configure` and emits a configure with a new serial. If that proves unreliable, add the single optional core accessor
  `void meta_wayland_xdg_toplevel_queue_configure (MetaWaylandXdgToplevel *)` in `meta-wayland-xdg-shell.[ch]` next to the existing `meta_wayland_xdg_toplevel_get_resource()`. That is the only core change this design may need.

### 3.4 What an SSD client will do (design consequence)

A client told `SERVER_SIDE` drops its own titlebar/shadow/rounded frame. Since our decoration is border-only, **there is no way to move/close/resize by pointer in SSD mode** (no titlebar to grab). That's intentional for the tiling-like use case; users who want pointer-driven windows set `MUTTER_XDG_DECORATION=client` (clients keep their CSD, only the optional border is added). This must be called out in the user-facing description.

## 4. Border behavior

### 4.1 Scope

`scope` selects which windows get a border: `ssd` (only windows that negotiated server-side — default) | `all` (every Wayland toplevel). Rationale: drawing our ring over a CSD client's own rounded corners/shadow looks broken, so by default the border is only for windows that agreed to be undecorated.

Always excluded: fullscreen windows, non-`META_WINDOW_NORMAL` types (menus, popups, tooltips, docks, layer-shell shell windows), transient dialogs, X11/Xwayland windows (they use X11 frame logic; out of scope v1).

### 4.2 Geometry (v1: overlay inside the frame rect)

Stock Mutter has no tiler and no concept of a server-side frame on Wayland windows, so the ring **overlays the outermost `thickness` px of the client's window geometry**. No layout/size changes, no core work. Known limitation: it covers client pixels (harmless for SSD clients with square edges; for `scope=all` + CSD it covers shadow/corner pixels). v2 option if wanted: reserve space with a core "server-side frame extents" notion (affects `meta_window_frame_rect_to_client_rect`, maximize, struts) — deliberately out of scope.

### 4.3 Shape and rendering

- Outer rounded rect with `radius`; ring = outer minus inner rounded rect (inner radius `max(radius - thickness, 0)`).
- **Content must be clipped** to the inner rounded rect, otherwise square client corners poke through a rounded border. This is why it's an effect on the window actor and not a sibling actor.
- Implementation: `MetaWindowBorderEffect`, a `ClutterOffscreenEffect` with a Cogl texture-lookup snippet using a rounded-box SDF (uniforms: `size`, `thickness`, `radius`, `color`), 1px anti-aliased edges:

```glsl
float sdRoundBox (vec2 p, vec2 half, float r)
{
  vec2 q = abs (p) - half + r;
  return length (max (q, 0.0)) + min (max (q.x, q.y), 0.0) - r;
}
/* p = tcoord * size - size/2 */
float outer = 1.0 - smoothstep (-1.0, 0.0, sdRoundBox (p, size * 0.5, radius));
float inner = 1.0 - smoothstep (-1.0, 0.0, sdRoundBox (p, size * 0.5 - thickness,
                                                       max (radius - thickness, 0.0)));
cogl_texel = mix (texture2D (cogl_sampler, tcoord) * inner, color, outer - inner) * outer;
```
- Attached to the actor named `"meta-window-border"`; on `size-changed`/`position-changed`-driven `allocation` change update `size`; on `notify::appears-focused` swap colour and `clutter_effect_queue_repaint`.
- Logical px → compositor scale via the actor/stage scale; edge AA width = 1 device px.
- **Cost (accepted for v1):** FBO per bordered window per repaint; the window can't be direct-scanned-out/unredirected while the effect is attached. Fast path to add later when `radius == 0`: four rect actors as children of the window actor (no FBO). Windows with `thickness == 0` get no effect at all.
- Works with the existing map/minimize/destroy actor animations in `default.c`, since the effect rides on the actor.

### 4.4 When it's attached

- Window mapped (default plugin `map` vfunc) → if eligible per §4.1, add effect.
- Decoration negotiated/destroyed later than map (client creates the decoration object only after mapping is a protocol violation, so this can't happen for `ssd`; for `scope=all` ignore) → no re-evaluation needed.
- Fullscreen toggles (`notify::fullscreen`) → remove/add effect.
- Style change (settings notify) → update all attached effects; `thickness` crossing 0 adds/removes.

## 5. Components and files

| File | Change |
|---|---|
| `src/compositor/plugins/xdg-decoration.c/.h` | new — `MetaXdgDecoration *meta_xdg_decoration_new (MetaPlugin *)`, `meta_xdg_decoration_free`, `gboolean meta_xdg_decoration_window_is_ssd (MetaWindow *)` (used by the border scope check, backed by the qdata/`MetaWindow` flag) |
| `src/compositor/plugins/window-border.c/.h` | new — effect + `meta_window_border_attach/detach/update_style (MetaWindowActor *, const MetaBorderStyle *)` |
| `src/compositor/plugins/default.c` | own `MetaXdgDecoration *` in `MetaDefaultPluginPrivate` next to `layer_shell` (field ~l.134, create ~l.516, free ~l.176); call border attach from `map`, detach from `destroy` |
| `src/compositor/plugins/meson.build` | add the two sources to `default_plugin` |
| `src/meson.build` | add `['xdg-decoration', 'unstable', 1, ]` to `wayland_protocols` |
| `src/wayland/meta-wayland-xdg-shell.[ch]` | *optional*: `meta_wayland_xdg_toplevel_queue_configure()` (§3.3) |

```c
typedef struct {
  float        thickness;       /* logical px */
  float        radius;          /* logical px */
  ClutterColor color;
  ClutterColor color_unfocused;
} MetaBorderStyle;
```

## 6. Configuration (v1: environment, like `MUTTER_LAYER_SHELL`)

| Variable | Values | Default |
|---|---|---|
| `MUTTER_XDG_DECORATION` | `server` \| `client` \| `off` | `server` |
| `MUTTER_BORDER` | comma list `thickness=2,radius=8,color=#88c0d0,color_unfocused=#4c566a,scope=ssd` | defaults from the table above |

Unknown values → `g_warning` and fall back to the safe option (`off` for the protocol, defaults for style), exactly like `get_policy()` in `layer-shell.c`. Moving to a GSettings key (e.g. `org.gnome.mutter` `border-style`, with change notification for live update) is a follow-up; schema live-reload is the only thing the env var can't give.

## 7. Implementation plan

1. **Border only** (no protocol): `window-border.c` with hard-coded style, attach on `map`; verify nested (`agents/test-run.sh`) with any client: square, rounded, focus swap, fullscreen exclusion, `MUTTER_DEBUG_DUMMY_MONITOR_SCALES=1.5`, resize, map/destroy animations.
2. Env parsing + `MetaBorderStyle`, `scope`.
3. Protocol: add XML to the table, `xdg-decoration.c` following the `xdg-dialog` pattern; policy filter; wire into `default.c`. Verify with `wayland-info` (global listed) and an SSD-aware client (e.g. `foot`, a libdecor client) dropping its titlebar.
4. §3.3 configure follow-up for repeated `set_mode`; decide on the core accessor.
5. Stress: reuse the layer-shell stress-test style from commit `d3652f4fa8` for teardown (client dies with decoration object alive, toplevel destroyed before decoration, set_mode after toplevel gone).

## 8. Test checklist

- Protocol errors: decoration created twice → `already_constructed`; created after first buffer commit → `unconfigured_buffer`; `set_mode(99)` → `invalid_mode`; manager destroyed before children; client disconnect mid-negotiation.
- Lifecycle: toplevel destroyed first; decoration destroyed first; window unmapped/remapped; two clients simultaneously.
- Visual: colour/thickness/radius correct; content clipped at rounded corners; no seams at fractional scale; focus colour flips; fullscreen/popups/docks/layer-surfaces have none; `thickness=0` attaches nothing.
- Policy: `MUTTER_XDG_DECORATION=off` → global absent; `client` → clients keep CSD and see `CLIENT_SIDE`; bogus value → warning + off.
- Regression: GNOME Shell session unaffected (plugin not loaded there); `meson test` still passes.

## 9. Open questions

- Is border-only SSD (no pointer move/close affordance, §3.4) the intended end state, or should a later phase add an optional minimal titlebar?
- Default `scope`: `ssd` (proposed) vs `all`.
- Env var vs GSettings for v1 — env var proposed to match layer-shell and stay out of schemas.
- Accept the FBO cost in v1, or build the `radius == 0` rect-actor fast path first?

## 10. Implementation status (branch `xdg-decoration`)

Done:
- `src/compositor/plugins/xdg-decoration.[ch]` — manager global (v1), per-toplevel decoration objects, policy via `MUTTER_XDG_DECORATION`, errors `already_constructed` / `unconfigured_buffer` / `invalid_mode`, inert object for an already-destroyed toplevel.
- `src/compositor/plugins/window-border.[ch]` — `MetaBorderEffect` (SDF shader), eligibility (Wayland, NORMAL, not transient, not fullscreen, `scope`), focus/fullscreen/size sync, `MUTTER_BORDER` parsing.
- `default.c` wiring (create/free, attach on `map`, detach on `destroy`); `meson.build` entries; `['xdg-decoration', 'unstable', 1]` protocol.

Deviations from the plan above:
- **One small core change was needed**: `meta_wayland_xdg_toplevel_resource_get_surface()` (exported, `meta-wayland-xdg-shell.[ch]`). The plugin can't use `META_WAYLAND_SURFACE_ROLE` / `META_IS_WAYLAND_XDG_TOPLEVEL` because `libdefault.so` can't resolve their (unexported) `get_type` symbols at load time.
- The decoration object is attached as qdata to the toplevel's **`MetaWaylandSurface`**, not the xdg surface (same lifetime handling).
- Protocol errors are posted on the new `zxdg_toplevel_decoration_v1` object (that's where the spec defines them), so the object is created before validation.
- For later `set_mode`/`unset_mode`, the follow-up configure uses the `meta_window_move_resize_frame()` re-apply from §3.3 (not the optional core accessor). Not yet shown to actually emit a new serial.
- Decoration state is kept in a file-static policy; manager resources outlive the plugin object.

Verified (headless, `--virtual-monitor`, `foot` as client, `WAYLAND_DEBUG=client`):
- global advertised; `get_toplevel_decoration` → `configure(2)` for `server`, `configure(1)` for `client`; `set_mode(2)` answered; clean destroy; invalid `MUTTER_BORDER` entries are warned and ignored; full tree builds.

**Not verified:** actual rendering (no screenshot taken: colour/thickness/radius, corner clipping, HiDPI scaling, focus swap), `off` policy, protocol-error paths, teardown ordering, behavior under GNOME Shell, `meson test`.

### Known gaps
- **`orphaned` error is not posted.** The plugin can't hook xdg_toplevel destruction. A client that destroys its toplevel but keeps the decoration object alive leaves qdata on the (longer-lived) `wl_surface`; a new toplevel on that surface would get `ALREADY_CONSTRUCTED`, and `meta_xdg_decoration_window_is_ssd` could read stale mode. Well-behaved clients destroy the decoration first, which steals the qdata (no double free; the destructor uses `g_object_steal_qdata`, the destroy-notify only nulls `->surface`). Fix would need a core hook on toplevel destruction.
- **Border scale assumption:** texture px per logical px = texture width / `buffer_rect.width`. If the offscreen texture covers a paint volume larger than `buffer_rect` (subsurfaces/popups), the ring may be mis-scaled or offset. Needs a visual check.
- Rendering has never been looked at; no screenshot was taken.

## 11. Decisions (user) and config
- Border-only SSD is the intended end state; optional drag-to-move may be added later.
- Default `scope` is now **`all`** (every eligible normal Wayland window gets the border, not only SSD-negotiated ones).
- Config: `~/.config/mutterland/config.json` (`$XDG_CONFIG_HOME/mutterland/config.json`), object `"border"`:
  `{"border": {"thickness": 3, "radius": 10, "color": "#88c0d0", "color_unfocused": "#4c566a", "scope": "all"}}`.
  Precedence: defaults < config file < `MUTTER_BORDER` env. Read once at plugin start (no live reload yet). Invalid keys/values are warned and ignored. Adds a `json-glib` dependency to the default plugin.
- The decoration policy (`MUTTER_XDG_DECORATION`) is still env-only.
- FBO cost accepted for v1.

## 12. Interaction, rendering notes and extra config
- **Offscreen padding:** `ClutterOffscreenEffect` pads its texture (`_clutter_actor_box_enlarge_for_effects`): width +3px with the origin at `-2px` for integer sizes. The shader offsets the ring by that and uses the real resource scale (not texture width / buffer width); uniforms are refreshed in `paint_target` (`create_pipeline` only runs on FBO realloc). Outer edge coverage is `clamp(0.5 - d, 0, 1)` so straight edges are fully opaque.
- **Handles:** 8 transparent reactive actors over the ring (edges `max(thickness, 6)` px, corners 2x) start resize grabs via `meta_window_begin_grab_op`; a `drag_height` strip (default 10px) under the top edge starts a move; double-click on it toggles maximize (own 400ms/5px detection). No resize cursor yet (no plugin-level API).
- **Config** (`~/.config/mutterland/config.json`): `"border"` object accepts `thickness, radius, color, color_unfocused, scope, resize_handles, drag_height`; top-level keys `focus_follows_mouse`, `focus_mode` (click|sloppy|mouse), `raise_on_click`, `maximize_on_double_click`. Unset keys keep GSettings behaviour.
- **Core changes:** `meta_wayland_xdg_toplevel_resource_get_surface()`, `meta_prefs_override_focus_mode()`, `meta_prefs_override_raise_on_click()` (not persisted to GSettings).
