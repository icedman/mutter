# wlr-layer-shell-unstable-v1 in mutter — implementation plan

Branch: `gnome-50` (mutter 50.x). Target protocol: `zwlr_layer_shell_v1` **v5**
(v4 is enough for most clients; v5 only adds `set_exclusive_edge`).

References used: `references/dwl/dwl.c`, `references/labwc/src/layers.c`
(+ `output.c`, `seat.c`, `desktop.c`, `xdg-popup.c`). Both are wlroots
compositors — wlroots does request validation, double-buffering,
configure/ack bookkeeping and `wlr_scene_layer_surface_v1_configure()` for
them. **Mutter has no wlroots, so all of that must be written here.**

---

## 0. Status (already done)

| Item | State |
|---|---|
| Protocol XML `src/wayland/protocol/wlr-layer-shell-unstable-v1.xml` (v5, from `gitlab.freedesktop.org/wlroots/wlr-protocols`) | ✅ downloaded |
| Registered in `src/meson.build` `wayland_protocols` as `['wlr-layer-shell-unstable-v1', 'private', ]` | ✅ |
| Generated `build/src/wlr-layer-shell-unstable-v1-{server-protocol.h,protocol.c,client-protocol.h}` | ✅ builds |
| Extra libraries | none needed server-side (`wayland-scanner` + `libwayland-server` already used) |
| Test clients installed on the system | `swaybg`, `fuzzel`, `foot`, `gtk-layer-shell`, `gtk4-layer-shell(-devel)`. `waybar` is available: `sudo dnf install waybar` |

Build note: `/usr/local` contains stale wayland/wayland-protocols pkg-config
files. The build dir is configured with
`--native-file fedora-system` (`~/.local/share/meson/native/fedora-system`)
which pins `pkg_config_libdir` to the system dirs. Keep using it.

---

## 1. How mutter initializes Wayland protocols

1. **XML → C**: `src/meson.build:1056` `wayland_protocols = [...]`.
   `'private'` entries are read from `src/wayland/protocol/<name>.xml`, run
   through `wl_mod.scan_xml(client: true, server: true)` (`:1132`). Server
   header include name: `"wlr-layer-shell-unstable-v1-server-protocol.h"`.
2. **Global creation**: each protocol has a `meta_wayland_<x>_init (MetaWaylandCompositor *)`
   that calls `wl_global_create (compositor->wayland_display, &iface, VERSION, data, bind_fn)`.
   All are called from `meta_wayland_compositor_new()` in
   `src/wayland/meta-wayland.c:1016-1051` (e.g. `meta_wayland_shell_init`,
   `meta_wayland_activation_init`, …).
3. **Versions**: `src/wayland/meta-wayland-versions.h` — add
   `#define META_ZWLR_LAYER_SHELL_V1_VERSION 5`.
4. **Access control (optional but recommended)**: layer-shell is a
   privileged protocol (any client can draw over everything / steal keyboard).
   `MetaWaylandFilterManager` (`src/wayland/meta-wayland-filter-manager.c`,
   used by `meta-wayland-x11-interop.c:119` and
   `meta-xwayland-grab-keyboard.c:362`) can hide the global per client.
   Plan: gate with an env var / debug setting first, e.g.
   `MUTTER_ENABLE_LAYER_SHELL=1` or `meta_context` feature flag, and
   expose everything when set.

### Init hook to add

```c
/* meta-wayland.c, inside meta_wayland_compositor_new(), next to
 * meta_wayland_shell_init (compositor); */
meta_wayland_layer_shell_init (compositor);
```

---

## 2. Core design decision: a layer surface **is** a `MetaWindow`

Every layer surface gets a `MetaWindowWayland` (like xdg_toplevel does),
with `window->type` = `META_WINDOW_DOCK` (background: `META_WINDOW_DESKTOP`).

Why (vs. a free-floating actor outside the window system):

| Need | What we get for free from `MetaWindow` |
|---|---|
| Exclusive zone → work area | `window->struts` is *the* input to the workarea calculation (see §3) |
| Stacking | `MetaStackLayer` + `calculate_layer` vfunc |
| Input / picking | `MetaWindowActor`/`MetaSurfaceActorWayland` are reactive; pointer/touch focus Just Works |
| Keyboard focus | `meta_window_focus()` → `meta_display_set_input_focus()` |
| Popups | mutter's `xdg_popup` *requires* the parent to have a `MetaWindow` (`meta-wayland-xdg-shell.c:2335`) |
| Fractional scale, `wl_surface.enter`, main monitor | `meta_wayland_shell_surface_set_window()` binds `main-monitor` and preferred scale |
| Sticky across workspaces | DOCK/DESKTOP default to on-all-workspaces (`window.c:1338`) |
| Skip taskbar / Alt-Tab / placement / onscreen constraints | already special-cased for DOCK/DESKTOP (`window.c:5888`, `place.c:871/913`, `constraints.c:674/1860/1892/1956/2041`, `display.c:1730`) |
| gnome-shell compatibility | shell already knows how to treat DOCK/DESKTOP windows |

Consequence: the new role subclasses **`MetaWaylandShellSurface`**
(`src/wayland/meta-wayland-shell-surface.h`), exactly like
`MetaWaylandXdgToplevel`/`MetaWaylandXdgPopup`.

---

## 3. Using mutter's struts for the exclusive zone

### 3.1 How struts flow today

- `MetaStrut { MtkRectangle rect; MetaSide side; }` — `src/meta/boxes.h:33`.
  `rect` is in **stage (logical) coordinates**, `side` ∈ `META_SIDE_{LEFT,RIGHT,TOP,BOTTOM}`.
- Per window: `GSList *window->struts`. Filled by the class vfunc
  `MetaWindowClass::update_struts` (returns `TRUE` if changed);
  wrapper `meta_window_update_struts()` (`window.c:5788`) then calls
  `invalidate_work_areas()` (`window.c:5774`) → `meta_workspace_invalidate_work_area()`
  for every workspace the window is on (`workspace.c:785`), which also
  queues MOVE_RESIZE on all windows (maximized windows re-fit).
- Only X11 implements it today: `meta_window_x11_update_struts()` (`x11/window-x11.c:1526`)
  converts `_NET_WM_STRUT(_PARTIAL)` into `MetaStrut`s. `MetaWindowWayland`
  inherits the no-op `meta_window_real_update_struts` (`window.c:307`).
- Consumer: `meta_workspace_ensure_work_areas_validated()` (`workspace.c:856`)
  - STEP 1 (`:882-895`): `all_struts = builtin_struts + every window->struts`
    on the workspace.
  - STEP 2-3: per logical monitor and per screen,
    `meta_rectangle_get_minimal_spanning_set_for_region (rect, all_struts)` →
    work areas (used by maximize, tiling, placement, constraints).
  - STEP 5: screen/monitor edges for edge resistance/snapping.
- Struts are re-evaluated automatically on: window show/hide (`window.c:2600/2686`),
  unmanage (`window.c:1634`), and monitor changes via
  `on_monitors_changed_internal` → `meta_display_resize_func` →
  `meta_window_update_struts` for windows that have struts (`display.c:2608-2633`).
- `meta_workspace_set_builtin_struts()` (`workspace.c:1076`) is gnome-shell's
  API for its own panel; layer-shell struts are **additive** to these.

### 3.2 Plan

1. Implement `update_struts` for Wayland windows:
   - `meta_window_wayland_update_struts()` in `meta-window-wayland.c` (register
     in `meta_window_wayland_class_init`, `:1266`), which forwards to the
     surface role via a **new optional** `MetaWaylandShellSurfaceClass` vfunc
     `GSList * (*get_struts) (MetaWaylandShellSurface *)`. Default `NULL` → no
     struts (keeps xdg_toplevel behaviour). (Avoids turning the `FINAL`
     `MetaWindowWayland` into a derivable type.)
   - Compare old/new lists the same way the X11 code does (`window-x11.c:1690-1705`)
     and return `changed`.
2. The layer-shell arrange pass (§4) computes, for each **mapped** surface with
   `exclusive_zone > 0` and a resolvable exclusive edge, one `MetaStrut`:
   ```
   mon = logical_monitor->rect          (stage coords)
   ez  = exclusive_zone + margin[edge]
   TOP:    rect = { mon.x, mon.y,                 mon.w, (usable.y - mon.y) + ez }
   BOTTOM: rect = { mon.x, usable.y+usable.h-ez,  mon.w, (mon.y+mon.h) - (usable.y+usable.h) + ez }
   LEFT:   rect = { mon.x, mon.y, (usable.x - mon.x) + ez, mon.h }
   RIGHT:  rect = { usable.x+usable.w-ez, mon.y, (mon.x+mon.w)-(usable.x+usable.w) + ez, mon.h }
   side = META_SIDE_<edge>
   ```
   Covering from the monitor edge to the new usable edge (full monitor
   width/height) keeps the region subtraction simple — overlaps with earlier
   struts are fine, `get_minimal_spanning_set_for_region` just subtracts the union.
   Using full-width rectangles avoids the "partial strut" multi-rect explosion.
3. Store the result on the role; then `meta_window_update_struts (window)`.
   Clear struts (and call it again) on unmap/reset/destroy.
4. Because DOCK/DESKTOP windows are on all workspaces, `invalidate_work_areas`
   hits every workspace, so struts apply everywhere — matching layer-shell
   per-output semantics.

### 3.3 Caveats

- **Scaling**: arrangement must run in stage coordinates. When
  `meta_backend_is_stage_views_scaled()` is FALSE (X11-style physical layout),
  protocol sizes/margins/zones must be multiplied by the window's geometry
  scale (`meta_window_wayland_get_geometry_scale`). Use the existing
  `protocol_to_stage`/`stage_to_protocol` helpers (`meta-window-wayland.c`
  vfuncs) rather than ad-hoc math.
- **gnome-shell panel**: the arrangement's starting `usable` = full logical
  monitor rect (wlroots semantics). Under gnome-shell the top bar is a
  *builtin* strut, so a layer panel anchored to TOP would overlap it.
  v1: accept. v2: start from `monitor rect − builtin struts` (not from the
  work area — that would be circular since our struts feed the work area).
- `MIN_SANE_AREA` (100px) paranoia in `workspace.c:937` may override absurd zones; fine.
- `exclusive_zone == -1` → never produces struts, and the surface is laid out
  against the full monitor rect (ignores other zones).
- `exclusive_zone == 0` → no strut, but laid out against the current usable area.

---

## 4. Arrangement algorithm (port of `wlr_scene_layer_surface_v1_configure` + dwl `arrangelayers` / labwc `layers_arrange`)

Per logical monitor, triggered by: layer commit with changed state, map/unmap,
monitor change (`MetaMonitorManager::monitors-changed-internal`), surface
destruction.

```
full   = logical_monitor->rect
usable = full
for pass in (EXCLUSIVE, NON_EXCLUSIVE):
  for layer in OVERLAY, TOP, BOTTOM, BACKGROUND:
    for surface in monitor.layers[layer] (creation order):
      if !surface.configured_once && !surface.initial_commit_pending: continue
      if surface.unmapping: continue                       # labwc's being_unmapped guard
      if (pass == EXCLUSIVE) != (surface.current.exclusive_zone > 0): continue
      configure_one(surface, full, &usable)
store monitor.usable = usable; build struts (§3.2) for exclusive surfaces
```

`configure_one(s, full, usable)`:
```
bounds = (s.exclusive_zone == -1) ? full : *usable
# horizontal (vertical identical with TOP/BOTTOM, height, margin.top/bottom)
w = s.desired_width
if w == 0:                  x = bounds.x + m.left;  w = bounds.w - m.left - m.right
elif anchor L && R:         x = bounds.x + (bounds.w - w)/2
elif anchor L:              x = bounds.x + m.left
elif anchor R:              x = bounds.x + bounds.w - w - m.right
else:                       x = bounds.x + (bounds.w - w)/2
if w <= 0 || h <= 0: send closed, destroy window; return
place window at (x,y) size (w,h)   -> configure if size changed (§5)
if exclusive_zone > 0:   # usable area: every initialized surface (wlroots semantics);
                         # struts (§3) only for *mapped* ones
  edge = exclusive_edge (v5) if set, else derive from anchor:
         exactly one edge, or one edge + both perpendicular edges; else NONE
  shrink *usable on edge by exclusive_zone + margin[edge]
```

Placement into mutter (as implemented in Phase 3):

- size changed → `meta_window_move_resize (window, MOVE_ACTION | RESIZE_ACTION, rect)`
  (no `CONSTRAIN`). `MetaWindowWayland::move_resize_internal` sees a new size
  (`should_configure`, `meta-window-wayland.c:330`) and emits a
  `MetaWaylandWindowConfiguration` (with `has_position`, x/y = rect) through
  the shell-surface `configure` vfunc → `zwlr_layer_surface_v1.configure`.
- position only → `meta_window_move_resize (window, MOVE_ACTION, rect)`;
  applied immediately, no configure.
- ack + buffer commit → `meta_window_wayland_finish_move_resize()` takes x/y
  from the acked configuration; `meta_window_place()` leaves DOCK/DESKTOP
  alone (`place.c:873`), then the role re-syncs the position to the latest
  arranged rect in case another surface moved it meanwhile.
- Constraints turned out to be no-ops for DOCK/DESKTOP (onscreen/monitor
  constraints skip them, size limits skip `WAYLAND_FINISH_MOVE_RESIZE`,
  Wayland windows have no increments/aspect), so `constraints.c` is untouched.
  Idle move-resizes (e.g. on work-area changes) re-apply the same rect.
Do **not** go through `meta_window_emit_configure` / `MetaWindowConfig`
initial-config path used by xdg_toplevel (`xdg-shell.c:984-994`) — that would
let gnome-shell/session restore reposition it.

---

## 5. Protocol lifecycle (what wlroots did for dwl/labwc)

### Objects / files

- `src/wayland/meta-wayland-layer-shell.{c,h}` — **new**
  - `meta_wayland_layer_shell_init()` → `wl_global_create(&zwlr_layer_shell_v1_interface, META_ZWLR_LAYER_SHELL_V1_VERSION, …)`
  - `MetaWaylandLayerShell` (per compositor): list of layer surfaces per
    logical monitor, monitors-changed handler, `arrange(logical_monitor)`.
  - `MetaWaylandLayerSurface` — `G_DECLARE_FINAL_TYPE (…, MetaWaylandShellSurface)`
    implementing `apply_state`, `post_apply_state`, `commit_state`,
    `get_toplevel`, shell-surface `configure`, `managed`, `ping` (no-op),
    `close` (send `closed`), and the new `get_struts`.

### Double-buffered state (keep a `pending` and `current` struct + `committed` bitmask)

`size{w,h}`, `anchor`, `exclusive_zone`, `margin{t,r,b,l}`,
`keyboard_interactivity`, `layer` (v2), `exclusive_edge` (v5).
Pending → current on `wl_surface.commit` in the role's `apply_state`.
Rearrange only if `committed != 0` or mapped state changed.

### Requests & errors

| Request | Action / error |
|---|---|
| `get_layer_surface(id, surface, output?, layer, namespace)` | error `role` if surface has another role; `invalid_layer` if layer > OVERLAY; `already_constructed` if buffer attached. Output NULL → monitor under pointer / primary (`meta_display_get_current_monitor`). Output → `meta_wayland_output_get_monitor()` → `meta_monitor_get_logical_monitor()` (pattern: `xdg-shell.c:505-514`). If no monitor: send `closed`. Create `MetaWindowWayland` (`meta_window_wayland_new`), set type DOCK/DESKTOP **before** it's added to workspaces, `meta_wayland_shell_surface_set_window`. |
| `set_size`, `set_anchor` (`invalid_anchor` > 15), `set_exclusive_zone`, `set_margin`, `set_keyboard_interactivity` (`invalid_keyboard_interactivity`: > ON_DEMAND, or > EXCLUSIVE on v<4), `set_layer` (v2, `invalid_layer`), `set_exclusive_edge` (v5, `invalid_exclusive_edge` unless a single anchored edge) | store in pending |
| `get_popup(xdg_popup)` | see §7 |
| `ack_configure(serial)` | unknown serial → `invalid_surface_state`; set `pending->has_acked_configure_serial/acked_configure_serial` so `meta_window_wayland_finish_move_resize` picks up the configuration (same mechanism as `xdg_surface.ack_configure`) |
| `destroy` | unmanage window, drop role |
| `zwlr_layer_shell_v1.destroy` (v3) | destroy resource only |

### Commit handling

- **Initial commit (no buffer, never configured)**: validate
  (`invalid_size` if `w==0` without L+R anchors or `h==0` without T+B),
  run arrange for the monitor, which sends the first `configure(serial,w,h)`.
  Always send it, even if nothing was set (labwc gap).
- **Buffer commit before ack of first configure** → protocol error.
- **Buffer commit**: map (window shows, `meta_window_wayland_finish_move_resize`),
  rearrange if needed, update struts, apply keyboard focus rules (§6).
- **NULL buffer commit**: unmap → clear struts → rearrange others → reset role
  to "just created" (like `meta_wayland_xdg_toplevel_reset`, `xdg-shell.c:1113`:
  destroy window, `meta_wayland_actor_surface_reset_actor`, new window). The
  client must do a fresh initial commit. **Do not send configure while
  unmapping** (labwc `being_unmapped`; dwl has a latent bug here).
- `set_layer` change: `meta_window_update_layer (window)` and re-sort list.
- Configure: role `configure` vfunc receives `MetaWaylandWindowConfiguration`
  from `meta_window_wayland_configure`; send
  `zwlr_layer_surface_v1_send_configure (resource, serial, width, height)` with
  sizes converted to protocol space. Send when size changes only — position is
  compositor-side.

### Output removal / monitor changes

Connect to `MetaMonitorManager::monitors-changed-internal`. For each layer
surface whose logical monitor disappeared: send `closed` and unmanage the
window (dwl `cleanupmon`, labwc `layers.c:120-127`). Then rearrange every
remaining monitor. Ignore commits from surfaces with no monitor.

---

## 6. Stacking & keyboard focus

### Stacking (`MetaStackLayer`, `src/meta/meta-enums.h:266`)

| layer-shell | `window->type` | `MetaStackLayer` | Notes |
|---|---|---|---|
| BACKGROUND | `DESKTOP` | `META_LAYER_DESKTOP` (0) | |
| BOTTOM | `DOCK` | `META_LAYER_BOTTOM` (1) | |
| TOP | `DOCK` | `META_LAYER_DOCK` (4), drops to `BOTTOM` when `monitor->in_fullscreen` | identical to existing dock behaviour (`window.c:6424-6430`) and to labwc |
| OVERLAY | `DOCK` | `META_LAYER_OVERRIDE_REDIRECT` (7) | above fullscreen, like dwl/labwc |

Implement in `meta_window_wayland_calculate_layer` (`meta-window-wayland.c:1175`):
ask the role (new shell-surface vfunc `get_stack_layer`, or
`META_IS_WAYLAND_LAYER_SURFACE (surface->role)` check) and fall back to
`meta_window_get_default_layer`. Call `meta_window_update_layer()` on `set_layer`.

### Keyboard interactivity

| Mode | Implementation |
|---|---|
| NONE | `window->input = FALSE` → `meta_window_wayland_is_focusable` returns FALSE |
| ON_DEMAND (v4) | `input = TRUE`. Docks are explicitly *not* click-focused (`window.c:7734`) → add exception: focus layer windows with ON_DEMAND on button press / touch begin. |
| EXCLUSIVE | `input = TRUE`; on map (TOP/OVERLAY only) `meta_window_focus()`. While mapped on TOP/OVERLAY, reject focus changes to other windows: hook in `meta_display_set_input_focus()` (`display.c:1393`) or `meta_window_focus()` (`window.c:5000`) — "if an exclusive layer surface holds focus and the new target isn't a higher/equal exclusive layer surface or its popup, return". On unmap: hand focus to next exclusive layer surface, else `meta_workspace_focus_default_window()` (`workspace.c:1356`). |

Edge cases from labwc: switching EXCLUSIVE→ON_DEMAND/NONE in a commit must
release the lock; clear any `focused_layer` pointer on destroy (UAF in labwc
history).

Also verify for DOCK/DESKTOP layer windows: no move/resize grabs
(`super+drag`), no window menu, no minimize, not in Alt-Tab, no
"show desktop" hiding, no edge-resistance participation (`edge-resistance.c:969`
already skips DOCK).

---

## 7. Popups (`zwlr_layer_surface_v1.get_popup`)

Clients create `xdg_surface.get_popup` with **NULL parent**, then call
`layer_surface.get_popup(xdg_popup)` before the popup's initial commit.

Mutter today rejects NULL parents:
`xdg_surface_constructor_get_popup` (`meta-wayland-xdg-shell.c:2316-2324`,
error text literally says "does not yet support specifying parent surfaces via
other protocols"), and also requires `META_IS_WAYLAND_XDG_SURFACE (parent->role)` (`:2327`).

Changes in `meta-wayland-xdg-shell.c`:
1. Allow `parent_resource == NULL`: create the role, store positioner, leave
   `setup.parent_surface = NULL`.
2. New internal API `meta_wayland_xdg_popup_set_parent (MetaWaylandXdgPopup *, MetaWaylandSurface *parent)`
   (declare in `meta-wayland-xdg-shell.h`) — validates the popup hasn't
   committed yet, sets `setup.parent_surface`.
3. Relax the role check to "parent has a `MetaWindow`" (layer surfaces do).
4. If the popup is committed with no parent → `xdg_wm_base.error invalid_popup_parent`.
5. `finish_popup_setup` (`:1300+`) then works unchanged (placement against
   parent window, constrain to monitor, grabs).

Popups of BACKGROUND/BOTTOM surfaces need to appear above normal windows —
popup windows are `META_WINDOW_DROPDOWN_MENU`/`POPUP_MENU` override-redirect-like;
verify they stack correctly, otherwise force their layer to OVERRIDE_REDIRECT.

---

## 8. Files to add / modify

| File | Change |
|---|---|
| `src/wayland/protocol/wlr-layer-shell-unstable-v1.xml` | ✅ added |
| `src/meson.build` | ✅ protocol registered; add `wayland/meta-wayland-layer-shell.{c,h}` to `mutter_sources` (wayland section) |
| `src/wayland/meta-wayland-layer-shell.{c,h}` | **new**: global, `MetaWaylandLayerSurface` role, arrange, struts |
| `src/wayland/meta-wayland-versions.h` | `META_ZWLR_LAYER_SHELL_V1_VERSION 5` |
| `src/wayland/meta-wayland.c` | call `meta_wayland_layer_shell_init()` in `meta_wayland_compositor_new()` |
| `src/wayland/meta-wayland-private.h` or `meta-wayland.h` | store `MetaWaylandLayerShell *` on the compositor if needed |
| `src/wayland/meta-wayland-shell-surface.{c,h}` | optional vfuncs `get_struts`, `get_stack_layer` |
| `src/wayland/meta-window-wayland.c` | `update_struts` impl; `calculate_layer` defers to role |
| `src/wayland/meta-wayland-xdg-shell.{c,h}` | NULL-parent popups + `meta_wayland_xdg_popup_set_parent()` |
| `src/core/window.c` | ON_DEMAND click focus exception (`:7734`) |
| `src/core/display.c` / `window.c` | exclusive keyboard focus lock |
| `src/core/constraints.c` | (only if needed) skip constraints for layer windows |
| `src/tests/wayland-test-clients/layer-shell-*.c` + `src/tests/wayland-unit-tests.c` / meson | protocol tests (see §9) |

---

## 9. Milestones & verification

1. **Global only** — bind works, `get_layer_surface` creates role + window;
   initial commit gets a configure. Test: `WAYLAND_DEBUG=1 swaybg -c '#336699'`.
2. **Arrange + map + stacking** — `swaybg -i <img>` (background, full stretch);
   a small `gtk4-layer-shell` test app or the in-tree test client (step 7)
   for TOP/BOTTOM/OVERLAY with margins and non-zero sizes.
3. **Struts** — a TOP panel with `exclusive_zone=30` (e.g. `waybar` after
   `sudo dnf install waybar`): maximize a window → it must start below the
   panel; check `MUTTER_DEBUG=workarea` output ("Computed work area …").
   Two stacked TOP panels must not overlap. Monitor hotplug/resize with
   `--virtual-monitor` re-arranges.
4. **Keyboard** — `fuzzel` (OVERLAY, EXCLUSIVE): typing goes to fuzzel,
   clicking other windows doesn't steal focus; closing restores focus.
5. **Popups** — `waybar` tray/menus or a gtk-layer-shell popover.
6. **Unmap/remap & destroy** — null-buffer commit, client crash, output removal → `closed`.
7. **Automated tests** — add `src/tests/wayland-test-clients/layer-shell.c`
   (pattern: existing clients use `wayland-test-client-utils.{c,h}`;
   add the protocol client header to that meson target) and unit tests that
   assert window rects / workarea via `meta_workspace_get_work_area_for_monitor`.

Running the built compositor nested (flags from `mutter --help-all`; exact
combination not yet tried):

```sh
meson compile -C build
./build/src/mutter --wayland --devkit --no-x11 --wayland-display=wayland-lsh &
WAYLAND_DISPLAY=wayland-lsh swaybg -c '#336699'
WAYLAND_DISPLAY=wayland-lsh fuzzel
# headless + tests
meson test -C build --suite mutter/wayland
```

---

## 10. Reference cheat-sheet (dwl / labwc)

- Global: dwl `dwl.c:2740` (`wlr_layer_shell_v1_create(dpy, 4)`); labwc `layers.c:727-735` (v4).
- New surface / NULL output: dwl `dwl.c:1095-1125` (`selmon`); labwc `layers.c:660-700` (output nearest cursor).
- Arrange: dwl `arrangelayers` `dwl.c:611-649`, exclusive-first loop; labwc `layers_arrange` `layers.c:70-118`.
- Initial-commit configure: dwl `dwl.c:921-930`. Rearrange-on-change: dwl `:933-935`, labwc `:296-304`.
- Unmap guard: labwc `being_unmapped` `layers.c:361-370`.
- Stacking: dwl `dwl.c:91-92` (Bg,Bottom,Tile,Float,Top,FS,…,Overlay); labwc `output.c:714-748`, top layer hidden under fullscreen `desktop.c:255-288`.
- Keyboard: dwl `dwl.c:637-648,1559-1564`; labwc `layer_try_set_focus` `layers.c:203-241`, `seat.c:840-845`.
- Popups: dwl `dwl.c:1004-1019`; labwc `layers.c:515-657`.
- Output removal: dwl `cleanupmon` `dwl.c:826-829`; labwc `layers.c:120-127`.
