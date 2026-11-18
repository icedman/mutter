# wlr-layer-shell-unstable-v1 for Mutter — minimal core patch + plugin plan

Branch: `layer-shell` reset to `bc3494b67a9dc21b49c4fe66fad99ff875c17e98`.

Goal: keep Mutter as close to upstream as possible. Implement the layer-shell
protocol in a plugin/module, and patch Mutter only where the existing public
plugin API is insufficient.

Previous reference implementation: commit `95c0f8f677399edfe6ee65f6b13692e8d60db4f6`
(`Add wlr-layer-shell-unstabe-v1 protocol`) on `gnome-50`. Use it for guidance,
but do **not** copy the old shape blindly: that version was an in-core protocol
implementation.

Target protocol: `zwlr_layer_shell_v1` v5 eventually. For the first milestone,
v4-level behavior is enough; v5 mainly adds `set_exclusive_edge`.

---

## 0. Current strategy

We are not trying to land a full wlroots-compatible layer-shell implementation
inside Mutter core.

Instead:

1. Mutter gets a **small generic extension layer** for external Wayland shell
   roles / plugin-created managed Wayland windows.
2. A layer-shell plugin registers `zwlr_layer_shell_v1` and owns protocol state.
3. The plugin maps layer surfaces to existing Mutter concepts:
   - `BACKGROUND` → `META_WINDOW_DESKTOP`
   - `TOP` / `BOTTOM` → `META_WINDOW_DOCK`
   - `exclusive_zone` → Mutter work-area struts
   - anchor/margin/size → compositor-controlled move/resize
4. Advanced layer-shell behavior is postponed unless needed.

This gives partial/minimal compliance sufficient for common panels/backgrounds,
while keeping the Mutter delta focused and reviewable.

---

## 1. Scope: minimal compliance first

### Initially support

| Protocol feature | Minimal behavior |
|---|---|
| `zwlr_layer_shell_v1` global | Plugin registers it on Mutter's Wayland display. |
| `get_layer_surface` | Assign an external shell role to a `wl_surface`, create a managed `MetaWindowWayland`. |
| `set_size` | Store pending size; use requested or compositor-calculated size. |
| `set_anchor` | Use anchor bits for placement. |
| `set_margin` | Apply to placement and exclusive-zone calculation. |
| `set_exclusive_zone` | Convert positive zones into Mutter struts/work-area reservations. |
| `set_layer` | Change window type/stacking approximation; exact semantics can be limited. |
| initial empty commit | Send first `configure`. |
| `ack_configure` | Accept latest configure serial; enough for common clients. |
| map/unmap/destroy | Buffer attach maps; null buffer unmaps; destroy cleans state and struts. |
| output selection | Explicit `wl_output` if provided; otherwise current/primary monitor. |

### Initially defer or approximate

| Feature | First-pass decision |
|---|---|
| `OVERLAY` above fullscreen | Defer or approximate as `DOCK`; may need stack-layer hook later. |
| `keyboard_interactivity=exclusive` | Defer; do not steal/lock global keyboard focus initially. |
| `keyboard_interactivity=on_demand` | Approximate with normal pointer/touch input if possible. |
| `get_popup` | Defer; many panel/background cases do not need it initially. |
| strict protocol errors | Implement obvious validation; tighten later. |
| exact wlroots ordering | Defer; prioritize visible panels/backgrounds + work area. |
| access control policy | Start with env/debug gate, refine later. |

The first useful target is: `swaybg` and a simple top/bottom panel reserve work
area and display at the expected monitor edge.

---

## 2. Why a Mutter patch is still needed

A plugin can probably register a Wayland global using public/exported APIs:

```c
MetaDisplay *display = meta_plugin_get_display (plugin);
MetaContext *context = meta_display_get_context (display);
MetaWaylandCompositor *compositor = meta_context_get_wayland_compositor (context);
struct wl_display *wl_display =
  meta_wayland_compositor_get_wayland_display (compositor);

wl_global_create (wl_display, &zwlr_layer_shell_v1_interface, version,
                  plugin_state, bind_func);
```

But after a client calls:

```text
zwlr_layer_shell_v1.get_layer_surface(wl_surface, output, layer, namespace)
```

we must make Mutter understand that this `wl_surface` has a shell role and should
become a managed Wayland window. Today, that requires internal APIs such as:

- `meta_wayland_surface_assign_role()`
- `MetaWaylandShellSurface`
- `meta_wayland_shell_surface_set_window()`
- `meta_window_wayland_new()`
- shell-surface commit/configure/map lifecycle hooks

Those are not part of the normal `MetaPlugin` API. Mutter's struts solve only
`exclusive_zone -> work area`; they do not solve `wl_surface -> shell role ->
MetaWindowWayland`.

So the design needs a small core patch.

---

## 3. Minimal Mutter patch: desired generic API

Avoid adding layer-shell-specific code to Mutter core where possible. Add generic
extension points that a plugin can use.

### 3.1 External Wayland shell role API

Needed capability:

- claim a `MetaWaylandSurface` for a plugin-defined role
- receive surface commit/map/unmap callbacks
- send configure events through plugin code
- associate the role with a managed `MetaWindowWayland`

Possible shape, names TBD:

```c
typedef struct _MetaWaylandExternalShellRole MetaWaylandExternalShellRole;

typedef struct
{
  void (*commit)    (MetaWaylandExternalShellRole *role,
                     MetaWaylandSurfaceState      *pending);
  void (*map)       (MetaWaylandExternalShellRole *role);
  void (*unmap)     (MetaWaylandExternalShellRole *role);
  void (*destroy)   (MetaWaylandExternalShellRole *role);
  void (*configure) (MetaWaylandExternalShellRole *role,
                     MetaWaylandWindowConfiguration *configuration);
} MetaWaylandExternalShellRoleVTable;

MetaWaylandExternalShellRole *
meta_wayland_external_shell_role_assign (MetaWaylandSurface                 *surface,
                                         const MetaWaylandExternalShellRoleVTable *vtable,
                                         gpointer                            user_data,
                                         GDestroyNotify                      destroy);

MetaWindow *
meta_wayland_external_shell_role_create_window (MetaWaylandExternalShellRole *role,
                                                MetaWindowType                type);
```

This is conceptual. The actual implementation may instead expose a restricted
subclassing path for `MetaWaylandShellSurface`.

### 3.2 Managed Wayland window creation

The plugin needs to create a `MetaWindowWayland` for its role without directly
including private headers.

Minimum API should allow:

- create a Wayland-backed `MetaWindow`
- set `MetaWindowType` before/while managing if possible
- set title/namespace for debugging
- stick window to all workspaces
- move/resize it from compositor arrangement
- close/unmanage it on protocol destroy or output removal

Existing public APIs already cover some of this:

- `meta_window_set_type()` is exported
- `meta_window_stick()` is exported
- `meta_window_move_resize_frame()` is exported

But the creation/role attachment path is still internal.

### 3.3 Strut/work-area API

For minimal layer-shell, `exclusive_zone` should be implemented using Mutter's
existing work-area machinery.

Preferred: per-window struts owned by each layer surface.

Needed API, conceptually:

```c
void meta_window_set_plugin_struts (MetaWindow *window,
                                    GSList     *struts);
```

or:

```c
typedef GSList * (* MetaWindowStrutProvider) (MetaWindow *window,
                                              gpointer    user_data);

void meta_window_set_strut_provider (MetaWindow              *window,
                                     MetaWindowStrutProvider  provider,
                                     gpointer                 user_data,
                                     GDestroyNotify           destroy);
```

Fallback: plugin computes aggregate struts and calls
`meta_workspace_set_builtin_struts()`. This is less ideal because GNOME Shell or
other shell code may already use builtin struts. If using builtin struts, avoid
clobbering existing shell-owned struts.

### 3.4 Optional stack-layer API

For the first milestone, `META_WINDOW_DESKTOP` and `META_WINDOW_DOCK` may be
enough.

Later, exact layer-shell stacking likely needs either:

```c
void meta_window_set_plugin_stack_layer (MetaWindow     *window,
                                         MetaStackLayer  layer);
```

or a shell-role vfunc similar to the previous implementation's
`get_stack_layer` hook.

Without this, `OVERLAY` above fullscreen and exact `BOTTOM`/`TOP` semantics will
be incomplete.

### 3.5 Optional focus policy API

Defer initially. Needed later for:

- `keyboard_interactivity = none`
- `keyboard_interactivity = on_demand`
- `keyboard_interactivity = exclusive`

Exact exclusive keyboard focus probably requires a core focus-policy hook in or
near `meta_display_set_input_focus()` / `meta_window_focus()`.

### 3.6 Optional xdg-popup parent API

Defer initially. Needed for `zwlr_layer_surface_v1.get_popup`.

Previous plan required relaxing Mutter's xdg-popup parent checks to allow a
popup created with NULL parent to later be parented by another shell protocol.
That still likely needs core changes.

---

## 4. Plugin responsibilities

The plugin owns all layer-shell-specific code:

- protocol XML and generated `wlr-layer-shell-unstable-v1` server bindings
- global registration
- per-client resources
- `MetaLayerShell` / `LayerSurface` state
- request validation
- double-buffered pending/current state
- configure serial tracking
- arrangement algorithm
- conversion from exclusive zones to struts
- output/monitor tracking
- environment/debug gating

Suggested plugin state:

```c
typedef struct
{
  MetaPlugin *plugin;
  MetaDisplay *display;
  MetaContext *context;
  MetaWaylandCompositor *wayland_compositor;
  struct wl_global *global;

  GList *surfaces; /* LayerSurface */
} LayerShellPlugin;

typedef struct
{
  LayerShellPlugin *shell;
  struct wl_resource *resource;
  MetaWaylandExternalShellRole *role;
  MetaWindow *window;
  MetaLogicalMonitor *logical_monitor;

  char *namespace;
  LayerSurfaceState pending;
  LayerSurfaceState current;

  gboolean initial_commit_done;
  gboolean configured;
  gboolean mapped;
  gboolean closed;
  MtkRectangle arranged_rect;
} LayerSurface;
```

Names are illustrative; keep final names consistent with Mutter style.

---

## 5. Layer-surface state

Layer-shell state is double-buffered. Keep `pending` and `current`:

```c
typedef struct
{
  uint32_t committed;

  uint32_t desired_width;
  uint32_t desired_height;
  uint32_t anchor;
  int32_t exclusive_zone;
  int32_t margin_top;
  int32_t margin_right;
  int32_t margin_bottom;
  int32_t margin_left;
  uint32_t keyboard_interactivity;
  uint32_t layer;
  uint32_t exclusive_edge; /* v5 */
} LayerSurfaceState;
```

On `wl_surface.commit`:

1. If closed, ignore or send protocol error depending on stage.
2. Merge pending fields into current.
3. Validate state needed for configure/map.
4. If initial empty commit: arrange and send configure.
5. If buffer attached after configure ack: map/show window.
6. If null buffer: unmap and clear struts.
7. If geometry-affecting state changed: rearrange monitor and update struts.

---

## 6. Arrangement algorithm

Use wlroots/labwc/dwl as reference, but keep first pass simple.

For each logical monitor:

1. Start with full monitor rect in stage/logical coordinates.
2. Start `usable_area = full_area`.
3. Arrange exclusive surfaces first, then non-exclusive surfaces.
4. For each mapped/configured layer surface on the monitor:
   - choose bounds: full area if `exclusive_zone == -1`, otherwise usable area
   - compute rectangle from anchor, desired size, margins
   - move/resize the `MetaWindow`
   - if `exclusive_zone > 0`, add/update strut and shrink usable area for later
     layer surfaces

Initial simplified order:

```text
BACKGROUND, BOTTOM, TOP, OVERLAY
```

But only `BACKGROUND`, `BOTTOM`, and `TOP` need to be correct initially.

---

## 7. Exclusive zone via struts

Convert a positive exclusive zone to one `MetaStrut` on the selected monitor.

Example for a top panel:

```text
monitor rect: 0,0 1920x1080
exclusive_zone: 32
margin_top: 0

strut rect: 0,0 1920x32
side: META_SIDE_TOP
```

General shape:

```text
TOP:
  rect = { mon.x, mon.y, mon.width, zone + margin_top }
  side = META_SIDE_TOP

BOTTOM:
  rect = { mon.x, mon.y + mon.height - zone - margin_bottom,
           mon.width, zone + margin_bottom }
  side = META_SIDE_BOTTOM

LEFT:
  rect = { mon.x, mon.y, zone + margin_left, mon.height }
  side = META_SIDE_LEFT

RIGHT:
  rect = { mon.x + mon.width - zone - margin_right, mon.y,
           zone + margin_right, mon.height }
  side = META_SIDE_RIGHT
```

Rules:

- ignore `exclusive_zone <= 0` for work-area reservation
- choose exclusive edge from `set_exclusive_edge` if valid, otherwise infer from
  anchor
- if edge cannot be inferred, no strut for minimal implementation
- clear struts when surface unmaps/destroys/closes

---

## 8. Mapping layer-shell layers to Mutter

First-pass mapping:

| layer-shell layer | Mutter type | Notes |
|---|---|---|
| `BACKGROUND` | `META_WINDOW_DESKTOP` | Good enough for `swaybg`-style clients. |
| `BOTTOM` | `META_WINDOW_DOCK` | May not be truly below normal windows without stack hook. |
| `TOP` | `META_WINDOW_DOCK` | Good enough for panels. Existing dock behavior handles fullscreen somewhat. |
| `OVERLAY` | `META_WINDOW_DOCK` initially | Exact above-fullscreen behavior deferred. |

If this is insufficient, add the optional stack-layer override hook.

---

## 9. Access control

Layer-shell is privileged: arbitrary clients can draw panels/overlays and may
request keyboard behavior. Do not expose it unconditionally in a normal session
without a policy decision.

Initial gate options:

- environment variable: `MUTTER_ENABLE_LAYER_SHELL_PLUGIN=1`
- debug setting / experimental feature
- later: integrate with `MetaWaylandFilterManager` so unauthorized clients do
  not see the global

For development, env var is enough.

---

## 10. Proposed milestones

### Milestone 1: planning + branch setup

- Branch `layer-shell` starts from `bc3494b67a`.
- Add this document.
- No code changes yet.

### Milestone 2: protocol global from plugin

- Add plugin skeleton.
- Generate/include `wlr-layer-shell-unstable-v1` bindings in plugin build.
- Register global from plugin startup.
- Verify a client can bind the global.

Validation:

```sh
WAYLAND_DEBUG=1 <small layer-shell test client>
```

Expected: client sees and binds `zwlr_layer_shell_v1`.

### Milestone 3: minimal core external shell-role API

- Add the smallest Mutter core patch needed to let plugin claim a `wl_surface`
  as an external shell role.
- Plugin can create a managed `MetaWindowWayland` for the role.
- Initial empty commit sends configure.

Validation:

- simple custom test client creates layer surface and receives configure
- Mutter does not crash on client disconnect/destroy

### Milestone 4: background surface

- Implement enough map/configure to show `BACKGROUND` full-monitor surface.

Validation:

```sh
WAYLAND_DISPLAY=<nested-display> swaybg -c '#336699'
```

Expected: background-like surface appears.

### Milestone 5: top panel without struts

- Implement anchor/margin/size arrangement.
- Show a top panel at monitor edge.

Validation:

- custom test client or simple gtk-layer-shell app
- check `MetaWindow` frame rect

### Milestone 6: exclusive-zone struts

- Add per-window plugin strut API or safe builtin-strut aggregator.
- Convert exclusive zones to struts.
- Maximized normal windows avoid the panel.

Validation:

- top panel `exclusive_zone=30`
- maximize normal window; it starts below panel
- unmap panel; work area returns to full monitor

### Milestone 7: cleanup compliance

- stricter request validation
- monitor change handling
- output removal sends `closed`
- set_layer rearranges/retypes window
- basic automated tests

### Later milestones

- exact stacking / `OVERLAY`
- keyboard interactivity
- popup parenting
- access-control policy
- broader compatibility with `waybar`, `fuzzel`, gtk-layer-shell apps

---

## 11. Files likely involved

### Mutter core patch candidates

| File | Possible change |
|---|---|
| `src/meta/meta-wayland-compositor.h` | Already exposes Wayland display access; maybe enough for global registration. |
| `src/wayland/meta-wayland-surface-private.h` or new public/internal header | Expose controlled external role assignment API. |
| `src/wayland/meta-wayland-shell-surface.{c,h}` | Possible generic external shell role / vfunc bridge. |
| `src/wayland/meta-window-wayland.{c,h}` | Controlled API for creating a Wayland-backed `MetaWindow`. |
| `src/core/window.{c,h}` / `src/meta/window.h` | Plugin strut provider or explicit strut setter. |
| `src/core/workspace.c` | Only if builtin strut aggregation needs support. |
| `src/meson.build` | Export/install any new private plugin-facing header if needed. |

### Plugin files, names TBD

Possible location depends on how we want to package it. Options:

- in-tree experimental plugin under `src/compositor/plugins/layer-shell/`
- separate top-level `plugins/layer-shell/`
- out-of-tree module built against Mutter headers

Expected plugin files:

| File | Purpose |
|---|---|
| `layer-shell-plugin.c` | `MetaPlugin` subclass and startup/shutdown. |
| `layer-shell-protocol.c/h` | Wayland global, bind, request handlers. |
| `layer-shell-surface.c/h` | Per-surface state, configure, map/unmap. |
| `layer-shell-arrange.c/h` | Arrangement and strut calculation. |
| `protocol/wlr-layer-shell-unstable-v1.xml` | Protocol XML. |
| `meson.build` | Build generated protocol and plugin module. |

---

## 12. Reference from previous implementation

Useful pieces from `95c0f8f677`:

- `src/wayland/meta-wayland-layer-shell.c`
  - protocol request handlers
  - double-buffered state
  - configure/ack bookkeeping
  - arrangement helpers
  - monitor selection logic
- `src/wayland/protocol/wlr-layer-shell-unstable-v1.xml`
- `src/tests/wayland-test-clients/layer-shell.c`
- `src/tests/wayland-layer-shell-tests.c`

Important difference: move layer-shell-specific implementation to the plugin and
replace direct core calls with the new minimal generic API.

Do not re-add the large `references/dwl/` and `references/labwc/` trees to this
branch unless needed as external notes. They are useful references but make
rebasing onto upstream Mutter noisy.

---

## 13. Open design questions

1. Should the first plugin be in-tree to simplify access to private headers, then
   move out-of-tree later?
2. Is a generic external shell role API acceptable, or is a smaller
   layer-shell-specific shim faster for experimentation?
3. Can `meta_workspace_set_builtin_struts()` be used safely for first pass, or
   should we immediately add a per-window/plugin strut API?
4. How much exact stacking is required for target clients?
5. Which client is the first compatibility target: `swaybg`, `waybar`, a custom
   test client, or gtk-layer-shell demo?

Initial recommendation:

- start in-tree for speed
- add smallest generic shell-role bridge
- use builtin struts only if per-window strut API is too invasive
- target `swaybg` + one simple top-panel test before `waybar`
