# wlr-layer-shell-unstable-v1 for Mutter — implementation plan and compliance tracker

Goal: implement `zwlr_layer_shell_v1` v5 for Mutter with minimal, reviewable core changes and as much protocol-specific logic as possible in an in-tree plugin.

Target: **100% protocol compliance** for `wlr-layer-shell-unstable-v1` v5, while keeping Mutter core changes generic enough to be useful beyond layer-shell.

Current branch: `layer-shell`.

Reference material:

- Previous in-core implementation: `95c0f8f677399edfe6ee65f6b13692e8d60db4f6` (`Add wlr-layer-shell-unstabe-v1 protocol`) on `gnome-50`.
- Current implementation direction differs: keep layer-shell protocol in plugin, add only generic Mutter core hooks.

---

## 0. Current implementation snapshot

Implemented so far:

- `zwlr_layer_shell_v1` global is registered from the in-tree default plugin.
- `wlr-layer-shell-unstable-v1.xml` is included as a private protocol.
- Generic core API exists:
  - `MetaWaylandExternalShellRole`
  - `meta_wayland_external_shell_role_assign()`
  - `meta_wayland_external_shell_role_create_window()`
  - `meta_wayland_external_shell_role_destroy_window()`
  - role callbacks for commit/map/unmap/configure/managed/close/destroy-ish lifecycle
- Plugin layer-surface support exists in:
  - `src/compositor/plugins/layer-shell.c`
  - `src/compositor/plugins/layer-shell.h`
- Basic requests are handled:
  - `get_layer_surface`
  - `destroy`
  - `set_size`
  - `set_anchor`
  - `set_exclusive_zone`
  - `set_margin`
  - `set_keyboard_interactivity`
  - `ack_configure`
  - `set_layer`
  - `set_exclusive_edge`
  - `get_popup` basic path
- Basic xdg-popup external-parent helper exists:
  - `meta_wayland_xdg_popup_set_parent_surface()`
- Nested devkit test runner exists:
  - `agents/test-run.sh`

Smoke-tested:

- Nested Mutter/devkit starts with built default plugin.
- `gtk4-layer-demo` starts.
- Crash from unsupported layer-shell popup path was addressed.
- Layer-shell-parented xdg popups are treated as external-parent popups. Current fix keeps normal xdg popup grabs enabled, while skipping xdg-toplevel-specific parent-overlap validation and guarding null-parent paths.

Important: current implementation is **demo-capable but not compliant**.

---

## 1. Current major non-compliance list

### 1.1 Output selection

Current:

- Requested `wl_output` in `get_layer_surface` is ignored.
- Primary monitor is used.

Needed:

- Resolve `wl_output` resource to `MetaWaylandOutput` / monitor.
- Store target output per layer surface.
- If output is `NULL`, choose a reasonable output:
  - current monitor
  - pointer/focused monitor
  - primary fallback
- Re-arrange or close surfaces on output changes/removal.

### 1.2 Initial commit / already-constructed rules

Protocol requires:

- `get_layer_surface` errors if `wl_surface` already has a buffer attached or committed.
- Initial layer-surface commit must be empty.
- Client must receive `configure`, then `ack_configure`, then may attach a buffer.

Current:

- Initial configure flow now enforces an empty commit before configure.
- `get_layer_surface` rejects already-committed or pending-buffer-attached `wl_surface`s with `already_constructed`.
- Buffer commits before a valid configure ack are rejected with `invalid_surface_state`.
- Core private helpers exist:

```c
gboolean meta_wayland_surface_has_buffer (MetaWaylandSurface *surface);
gboolean meta_wayland_surface_has_ever_committed (MetaWaylandSurface *surface);
gboolean meta_wayland_surface_has_pending_buffer_attached (MetaWaylandSurface *surface);
gboolean meta_wayland_surface_state_has_new_buffer (MetaWaylandSurfaceState *state);
```

Remaining:

- Focused protocol tests still need to be added.

### 1.3 Configure serial tracking

Current:

- Outstanding configure serials are queued.
- Unknown `ack_configure` serials are rejected with `invalid_surface_state`.
- Acking a known serial consumes that serial and older outstanding serials.
- Null-buffer unmap resets configure state so remap requires empty commit → configure → ack → buffer.

Remaining:

- Focused protocol tests still need to cover serial edge cases.

### 1.4 Size/anchor validation

Protocol requires:

- Width `0` requires left+right anchors.
- Height `0` requires top+bottom anchors.
- Invalid state triggers `ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SIZE`.

Current:

- We calculate fallback sizes but do not enforce all invalid combinations.

Needed:

- Validate pending state at commit/configure time.

### 1.5 Exclusive zones / struts

Current:

- `exclusive_zone` is stored only.
- No work-area reservation.
- Maximized/tiled windows do not avoid panels.

Needed:

- Core per-window/plugin strut API or safe aggregate strut API.
- Convert layer-shell exclusive zones to Mutter work-area struts.
- Clear/update struts on unmap/destroy/output changes/state changes.

### 1.6 Exclusive edge v5 semantics

Current:

- We validate only basic bit validity.

Needed:

- `set_exclusive_edge(edge)` must be exactly one edge bit.
- Edge must be included in current anchors.
- Infer edge when possible.
- Error on invalid/ambiguous states.

### 1.7 Arrangement algorithm

Current:

- Each surface is placed independently on primary monitor.
- No per-output/per-layer arrangement pass.
- No interaction with exclusive zones or other layer surfaces.

Needed:

- Per-output arrangement lists.
- Arrange by layer and exclusivity.
- Maintain usable area.
- Correctly handle margins, anchors, requested sizes, configured sizes, `exclusive_zone == 0`, `> 0`, and `-1`.

### 1.8 Stacking

Current:

- Layer value is stored but does not map to a real Mutter stack layer.
- Layer-shell windows are still mostly normal managed Wayland windows.

Needed:

- Core stack-layer override API or role vfunc.
- Correct order:
  1. background
  2. bottom
  3. normal windows
  4. top
  5. overlay
- Define fullscreen interaction policy.

### 1.9 Keyboard interactivity

Current:

- `keyboard_interactivity` is stored but not enforced.

Needed:

- `NONE`: no keyboard focus, pointer input still works.
- `ON_DEMAND`: regular/click focus semantics.
- `EXCLUSIVE`: topmost eligible layer surface receives exclusive keyboard focus according to layer/ordering.
- Likely needs core focus-policy API.

### 1.10 Pointer/touch/tablet policy

Current:

- Basic pointer input works for simple demos, but focus/grab behavior is not final.
- Current workaround marks layer-parented popups as external-parent popups while preserving normal xdg popup grabs.

Needed:

- Correct pointer/touch/tablet focus for all layer modes.
- Correct input regions.
- No normal-window focus/raise side effects unless policy says so.
- Proper popup dismissal without stuck grabs.

### 1.11 XDG popup parenting

Current:

- `get_popup` is wired to a core helper.
- Mutter allows xdg popups with initially null parent so layer-shell can adopt them.
- Explicit popup grabs are enabled again for external/layer parents, but this path remains under validation.

Needed:

- Validate popup was created with `parent = NULL`.
- Validate `get_popup` happens before initial popup commit.
- Correct placement/constraining relative to layer surface.
- Confirm popup grabs and dismissal do not wedge pointer input.
- Remove warnings like:

```text
Buggy client caused popup to be placed outside of parent window
```

### 1.12 Window-management integration

Current:

- Layer surfaces are regular managed Wayland windows from many Mutter perspectives.

Needed:

- No decorations.
- Skip taskbar/window switcher/pager.
- Sticky/all-workspaces.
- No normal placement algorithms.
- No normal interactive move/resize.
- No accidental raise-on-click behavior for background/bottom/top where inappropriate.

### 1.13 Access control

Current:

- Global is advertised to all clients when plugin is loaded.

Needed:

- Decide policy:
  - dev-only
  - env gate
  - experimental feature
  - allowlist
  - portal/security integration
- For dev branch, open access is acceptable; for production, not final.

### 1.14 Tests

Current:

- Manual nested devkit testing only.

Needed:

- Protocol lifecycle tests.
- Geometry/arrangement tests.
- Exclusive-zone/work-area tests.
- Popup/input regression tests.
- Multi-output tests.
- Error-condition tests.

---

## 2. Core APIs still needed or likely needed

### 2.1 Surface state inspection API

Needed for protocol errors and lifecycle validation.

Candidate:

```c
gboolean meta_wayland_surface_has_buffer (MetaWaylandSurface *surface);
gboolean meta_wayland_surface_has_ever_committed (MetaWaylandSurface *surface);
```

Alternative: expose this through `MetaWaylandExternalShellRole` commit context.

### 2.2 Per-window/plugin strut API

Needed for `exclusive_zone`.

Candidate:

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

### 2.3 Stack-layer override API

Needed for `background`, `bottom`, `top`, `overlay`.

Candidate:

```c
typedef enum
{
  META_PLUGIN_STACK_LAYER_BACKGROUND,
  META_PLUGIN_STACK_LAYER_BOTTOM,
  META_PLUGIN_STACK_LAYER_NORMAL,
  META_PLUGIN_STACK_LAYER_TOP,
  META_PLUGIN_STACK_LAYER_OVERLAY,
} MetaPluginStackLayer;

void meta_window_set_plugin_stack_layer (MetaWindow           *window,
                                         MetaPluginStackLayer  layer);
```

### 2.4 Focus-policy API

Needed for keyboard interactivity and avoiding pointer focus regressions.

Candidate policy knobs:

- accepts keyboard focus
- accepts pointer focus
- may activate
- may raise on click
- participates in MRU/window switcher
- exclusive keyboard focus request

### 2.5 Output mapping API

Needed to honor `wl_output`.

Candidate:

```c
MetaWaylandOutput * meta_wayland_output_from_resource (struct wl_resource *resource);
int meta_wayland_output_get_monitor_number (MetaWaylandOutput *output);
```

or a direct logical-monitor getter.

### 2.6 Robust xdg-popup external parent API

Current helper is minimal.

Needed eventual shape:

```c
gboolean meta_wayland_xdg_popup_set_external_parent (struct wl_resource *popup_resource,
                                                     MetaWaylandSurface *parent_surface,
                                                     GError            **error);
```

Should validate:

- resource is an xdg popup
- popup has no prior parent
- popup is not mapped/committed yet
- parent surface is mapped
- parent role is allowed

---

## 3. Phased plan to 100% compliance

Each phase should end with a build, a manual demo check, and at least one focused automated or semi-automated validation where practical.

---

### Phase 0 — Baseline stabilization

Status: pointer/focus wedge root-caused and fixed (headless repro passes); awaiting manual confirmation in the devkit. Build and demo smoke tests pass. Popup creation works after the focused popup-grab/crash fix.

Root cause of the pointer/focus wedge: layer surfaces never answered Mutter's is-alive ping. `MetaWaylandExternalShellRole` forwards pings to `vtable->ping`, but the layer-shell plugin had no handler, so pings were silently dropped. After `check-alive-timeout` (5000 ms by default) `meta_display_ping_timeout()` marks the window not alive, and `meta_wayland_pointer_focus_surface()` then refuses pointer focus to it: the client gets `wl_pointer.leave` and never another `enter`, so every later click goes nowhere and an open popup can never be dismissed. Symptom: clicking works for a few seconds, then stops.

Fix:
- `meta_wayland_xdg_shell_ping_client()` (core, xdg-shell): pings a client through its bound `xdg_wm_base`; the existing `xdg_wm_base.pong` handler completes the ping. This is how wlroots-based compositors handle layer-shell clients.
- `meta_wayland_external_shell_role_pong()` (core, external role): completes a ping on a role's behalf. Roles without a `ping` vtable entry now pong immediately instead of being declared dead.
- Layer-shell plugin `role_ping`: pings via the client's `xdg_wm_base`, falling back to an immediate pong if the client never bound it.

Earlier misattribution: an initial report said the wedge also happened without the layer-shell plugin; the real-session trace showed the client was `gtk4-layer-demo` (layer surface `W0`/`W4` plus dropdown popups `W1`..`W9`). Speculative window-property workarounds in `layer-shell.c` were reverted.

Goals:

- Keep current minimal layer-shell plugin building.
- Keep `agents/test-run.sh` working.
- `gtk4-layer-demo` starts and does not crash.
- Pointer does not wedge after basic clicks/dropdowns.

Tasks:

- Finish validating recent popup-grab workaround.
- Commit or revise popup/input fix.
- Keep `agents/LAYER_SHELL.md` updated as living tracker.

Validation:

```sh
meson compile -C build
agents/test-run.sh test-layer-shell-display
WAYLAND_DISPLAY=test-layer-shell-display ~/Developer/gnome/gtk4-layer-shell/build/examples/gtk4-layer-demo
```

Latest validation (2026-11-18):

- `meson compile -C build`: passed (`ninja: no work to do`).
- `agents/test-run.sh test-layer-shell-display`: nested Mutter/devkit starts and remains running until closed/timeout.
- `gtk4-layer-demo` against `test-layer-shell-display`: stayed running for 60 seconds with `GDK_DEBUG` unset; no compositor crash or protocol disconnect observed.
- Manual result: popup creation works after the popup fix, but repeated pointer clicks still fail with or without popups; client appears to keep tracking/pressed state after the first or second click.
- Popup fix validation: `meson compile -C build` passes; `gtk4-layer-demo` startup smoke stayed running for 20 seconds after re-enabling popup grabs for external-parent popups and adding null-parent/placement guards.
- Discarded pointer workarounds: marking layer-shell windows dock-like broke keyboard/Tab focus (Mutter does not click-focus dock windows); skip-taskbar/no-move-resize tweaks had no effect. Both were reverted once the real cause (missing ping/pong) was found.
- Input chain trace (automated, synthetic input via `org.gnome.Mutter.RemoteDesktop`): core Mutter, EIS server, libei and the `mutter-devkit` viewer all delivered every press/release pair and key, with plain Mutter and headless GNOME Shell 50.6 as the outer host, with and without Xwayland. The viewer kept receiving frames throughout. The only anomaly: with GNOME Shell as host, the first click into the viewer never reached it.
- Ruled out (viewer side): the real-session `TRACE=1` log showed the viewer forwarded every press/release and every motion (327 motions / 62 button events emitted, exactly 327 / 62 dispatched by Mutter's EIS server), with correct, changing coordinates. Automated A/B tests also passed across host type, Xwayland, viewer resize and fractional/changing outer scale. `mdk/mdk-monitor.c` keeps debug logging for received/dropped GDK button events.
- Diagnosis from the real-session trace: the client's damage regions showed the dropdown opening/closing until popup `W9` was never dismissed; Mutter's `display` debug topic then showed `Ping … on window W0 timed out` exactly 5000 ms after the first ping to the layer surface, followed by `wl_pointer.leave` with no new `enter`.
- Headless repro: `build/input-repro/driver-layer.py` (untracked) drives `gtk4-layer-demo` on headless nested Mutter via `org.gnome.Mutter.RemoteDesktop`, clicking the same dropdown spot repeatedly. Before the fix it wedged deterministically at click 9 (5 s ping timeout). After the fix: 0 ping timeouts, every ping answered within ~1 ms, 30/30 clicks with 15 popups opened and dismissed. The no-`ping`-handler fallback (immediate pong) was also verified: 0 timeouts over 20 clicks.
- Regression check: `build/input-repro/driver-popup.py` (plain xdg-toplevel GTK4 app with a dropdown): 10/10 A/B clicks land correctly after outside-click, Escape, keyboard-select and pointer-select popup dismissal.
- To trace a real-session failure: `TRACE=1 agents/test-run.sh test-layer-shell-display`, reproduce, then inspect `/tmp/mutter-devkit-trace.log` for `Received GDK button`, `Dropping button event`, `Emit pointer button`, `Emit absolute pointer motion`, `Dropping pointer motion`, `New region` and `mdk-CRITICAL` lines.
- Host setting to keep in mind: the user's session uses `focus-mode 'sloppy'`, which the nested Mutter also reads (focus follows pointer entry, not clicks).
- Note: inherited `GDK_DEBUG=gl-no-fractional` makes this GTK build exit before connecting; unset `GDK_DEBUG` for this validation.
- Manual repeated-click and popup/dropdown retest in the devkit: pending user confirmation.

Manual checks:

- Click buttons/switches repeatedly.
- Open/close dropdowns/popovers.
- Verify keyboard still works.
- Verify pointer still works after popup open/close.

Exit criteria:

- Demo stays usable for basic interactions.
- No compositor crash.
- No protocol disconnect.

---

### Phase 1 — Protocol lifecycle correctness

Status: core lifecycle checks implemented and covered by `meson test -C build wayland-layer-shell` (12 cases, all passing); manual demo smoke is still pending.

Tests: `src/tests/wayland-layer-shell-tests.c` (runner; loads the default plugin's layer-shell on top of the test shell) and `src/tests/wayland-test-clients/layer-shell.c` (client). Covers valid lifecycle, unmap/remap, remap/buffer without configure or ack, unknown/duplicate ack serial, `already_constructed` (committed, attached, empty commit), role conflict and invalid layer.

Goal: make create/configure/ack/map/unmap/destroy lifecycle correct before deeper geometry work.

Tasks:

1. Add safe core surface-state inspection or external-role commit context. **Done in code.**
2. Enforce `already_constructed` in `get_layer_surface`. **Done in code.**
3. Enforce initial empty commit. **Done in code.**
4. Enforce buffer only after configure + ack. **Done in code.**
5. Track configure serials properly. **Done in code.**
6. Reject invalid/unknown configure acks where required. **Done in code.**
7. Implement exact null-buffer unmap/remap lifecycle:
   - clear mapped state: handled by external role mapping
   - clear geometry/struts later: still pending with arrangement/struts phases
   - require empty commit/configure/ack before remap: **Done in code.**
8. Harden resource/surface/window lifetime:
   - client disconnect: existing resource destroy path, needs stress tests
   - wl_surface destroy: existing role teardown path, needs stress tests
   - layer_surface destroy: existing resource destroy path, needs stress tests
   - window unmanage: needs audit
   - plugin shutdown: existing close/destroy path, needs stress tests

Validation:

- Custom test client:
  - valid lifecycle succeeds
  - buffer-before-configure errors
  - ack unknown serial errors
  - unmap/remap succeeds
- `gtk4-layer-demo` still starts.

Latest validation (2026-11-18):

- `ninja -C build src/compositor/plugins/libdefault.so.p/layer-shell.c.o src/libmutter-18.so.0.0.0.p/wayland_meta-wayland-surface.c.o`: passed.
- `ninja -C build src/compositor/plugins/libdefault.so`: passed.
- After exporting the new helper symbols used by the plugin, `ninja -C build src/libmutter-18.so.0.0.0 src/compositor/plugins/libdefault.so`: passed.
- `ldd -r build/src/compositor/plugins/libdefault.so | grep 'undefined symbol'` with build-tree `LD_LIBRARY_PATH`: no matches.

Exit criteria:

- Basic protocol lifecycle is spec-correct.
- Focused lifecycle protocol tests pass.

---

### Phase 2 — Validation of state requests

Status: implemented in `layer-shell.c` (`validate_pending_state()`, `get_effective_exclusive_edge()`) and covered by 15 extra cases in `wayland-layer-shell`.

Notes: size/anchor and exclusive-edge-in-anchor checks happen on commit, before pending state is applied; bitfield/enum checks happen at request time. `on_demand` keyboard interactivity needs resource version >= 4. Exclusive-edge inference only records `effective_exclusive_edge`; it is consumed by Phase 5. `set_layer` with an invalid layer posts `ZWLR_LAYER_SHELL_V1_ERROR_INVALID_LAYER` on the layer-surface resource (same as wlroots), so its code collides with `invalid_size` in the surface enum.

Goal: all state-setting requests are double-buffered and validated correctly.

Tasks:

1. Audit pending/current state application.
2. Validate `set_size` + anchors:
   - width `0` requires left+right
   - height `0` requires top+bottom
3. Validate `set_anchor` bitfield.
4. Validate `set_keyboard_interactivity` values.
5. Validate `set_layer` values.
6. Validate `set_exclusive_edge`:
   - exactly one edge bit
   - edge is anchored
   - only meaningful when needed
7. Implement exclusive-edge inference helper.
8. Ensure invalid state posts the correct protocol error.

Validation:

- Negative protocol tests for every error enum:
  - `invalid_size`
  - `invalid_anchor`
  - `invalid_keyboard_interactivity`
  - `invalid_exclusive_edge`
  - `invalid_layer`

Exit criteria:

- Request/state validation matches protocol v5.

---

### Phase 3 — Output and multi-monitor support

Status: explicit `wl_output`, default-output selection, monitor change handling and output removal are implemented and tested (`output-*` cases in `wayland-layer-shell`). Not done: per-output arrangement lists (Phase 4) and scale/transform review.

Notes:
- Core: `meta_wayland_output_from_resource()` (new) and `meta_wayland_output_get_monitor()` are exported for the plugin.
- A surface stores the monitor's *connector*, not a `MetaMonitor`, because monitor objects are replaced on reconfiguration; the logical monitor index is looked up on every configure/arrange.
- No output given: pick the pointer's monitor (fallback primary) once at creation and pin it. If that monitor disappears, the surface moves to a new default and is reconfigured.
- Explicit output: if it disappears (or was already gone at `get_layer_surface`), `closed` is sent and the window destroyed; the client must destroy the layer surface.
- On every `monitors-changed`, mapped surfaces get a fresh configure and are re-arranged.

Goal: honor `wl_output` and handle monitor changes.

Tasks:

1. Add output-resource-to-monitor API.
2. Store output/logical monitor per layer surface.
3. Honor explicit `wl_output` in `get_layer_surface`.
4. Implement output-null selection policy.
5. Rearrange surfaces on monitor changes.
6. Handle output removal:
   - send `closed`, or
   - reassign if null-output policy allows
7. Account for monitor scale/transform where needed.

Validation:

- Nested devkit virtual monitor tests.
- Test explicit output selection.
- Test output removal if practical.

Exit criteria:

- Correct monitor chosen and surfaces move/close on output changes.

---

### Phase 4 — Arrangement engine

Status: implemented and tested (`geometry-*` cases in `wayland-layer-shell`, 40 cases total).

How it works (`arrange_all()` in `layer-shell.c`, run on every commit/map/unmap/destroy and `monitors-changed`):
- Eligible surfaces (state committed, not closed) are grouped by target monitor and sorted by creation order.
- Per monitor: `full` = monitor geometry, `usable` = full. Pass 1 handles surfaces with `exclusive_zone > 0`, pass 2 the rest; within a pass layers go overlay → top → bottom → background. A zone of `-1` uses `full` as bounds, everything else `usable`. Only *mapped* surfaces shrink `usable` (using the edge from `get_effective_exclusive_edge()`, plus the margin on that edge).
- Box calculation follows the sway/wlroots rules (stretch when size 0 + opposite anchors, margins only on anchored edges, centering otherwise).
- Initial configure and pre-map size changes are sent by the arrangement pass. Once mapped, the pass moves/resizes the window and the window machinery asks the role for the configure (`role_configure`), whose serial the client's ack completes.

Core changes this needed (all generic, in the external shell role):
- `apply_state` now calls `meta_window_wayland_finish_move_resize()` for commits carrying an ack, like xdg-shell, so size/position changes actually apply. Without it windows stayed 0x0.
- `meta_wayland_external_shell_role_ack_configure()` (new) records the client's ack in the pending state.
- Windows are created with `placed = TRUE` so Mutter's default placement doesn't recenter them.
- `meta_window_calculate_bounds()` ignores a main logical monitor that's no longer in the layout (crashed when a monitor holding a resized layer window was removed).
- Plugin re-arranges once more from a `META_LATER_BEFORE_REDRAW` later after a map, because moving a window before Mutter has shown it has no effect.

Known gaps / next: exclusive zones don't yet reserve space for *normal* windows (Phase 5 struts); the stacking order between layers is not applied (Phase 6); client-driven size changes after map are ignored (the compositor decides sizes); negative box sizes are clamped to 0 rather than closing the surface.

Goal: correct geometry for layers, anchors, margins, configured sizes, and multiple surfaces.

Tasks:

1. Maintain per-output surface lists.
2. Maintain per-layer lists:
   - background
   - bottom
   - top
   - overlay
3. Add arrangement pass:
   - full monitor area
   - usable area
   - exclusive pass
   - non-exclusive pass
4. Distinguish:
   - desired size
   - configured size
   - committed buffer size
   - arranged rectangle
5. Handle `exclusive_zone == -1` geometry behavior.
6. Reconfigure when arrangement changes.
7. Avoid feedback loops.

Validation:

- Test top/bottom/left/right anchors.
- Test margins.
- Test centered no-anchor surfaces.
- Test width/height `0` stretch behavior.
- Test multiple surfaces on one output.

Exit criteria:

- Geometry matches wlroots/labwc-like expectations for non-strut cases.

---

### Phase 5 — Exclusive zones and work areas

Status: implemented, tested (`work-area-*` cases). Core gained `meta_window_set_struts()` (exported for tests/plugin), which replaces a window's struts and invalidates work areas. The plugin sets one strut per mapped exclusive surface covering the band from the monitor edge to the new usable edge (margin-inclusive, includes earlier zones), and clears it on unmap, close and destroy (unmanage). Layer windows are now typed `DOCK` (`DESKTOP` for background) so they are not constrained by their own strut; Phase 6 will refine stacking. Work-area checks cover top, right, multiple, margin, zone -1, unmap and destroy; maximize of a normal window is not tested directly (it uses the same work area).

Goal: implement `exclusive_zone` correctly and make normal windows avoid reserved areas.

Tasks:

1. Add per-window/plugin strut API in core.
2. Convert exclusive zones to struts.
3. Apply margin-inclusive strut geometry.
4. Clear struts on unmap/destroy/closed/output change.
5. Recalculate work areas after strut changes.
6. Ensure maximized/tiled normal windows avoid panels.
7. Implement interaction among multiple exclusive surfaces.

Validation:

- Top panel with `exclusive_zone=30`.
- Maximize normal window; it starts below panel.
- Unmap/destroy panel; work area returns to full output.
- Test left/right/bottom panels.

Exit criteria:

- Work-area behavior is correct and stable.

---

### Phase 6 — Stacking and shell-window behavior

Status: implemented, tested (`stacking-layers`, `stacking-set-layer`). Core gained `meta_window_set_stack_layer_override()` (exported for tests/plugin). Mapping: background=`META_LAYER_DESKTOP`, bottom=`META_LAYER_BOTTOM`, top=`META_LAYER_TOP`, overlay=`META_LAYER_TOP + 1` (above top and above fullscreen windows). The override is static, so `top` also stays above fullscreen windows (unlike wlroots/sway, where only overlay does); revisit if that matters. Windows are typed DOCK/DESKTOP, which already makes them undecorated, sticky, skipped by taskbar/pager and neither movable nor resizable; tests assert these. `set_layer` on a mapped surface restacks on commit. Not verified: that the shell's Alt-Tab itself hides them (relies on skip_taskbar); focus policy is Phase 7.

Goal: layer-shell surfaces are not normal app windows and stack correctly.

Tasks:

1. Add core stack-layer override API.
2. Map protocol layers:

   | layer-shell | target behavior |
   |---|---|
   | background | below normal windows |
   | bottom | above background, below normal windows |
   | top | above normal windows |
   | overlay | above top; define fullscreen policy |

3. Make layer windows:
   - undecorated
   - sticky/all-workspaces
   - skipped by task switcher/pager
   - not normally activatable unless focus policy allows
   - not user-movable/resizable
4. Implement `set_layer` restacking on commit.
5. Define fullscreen interactions.

Validation:

- Background stays behind windows.
- Bottom stays below normal windows.
- Top stays above normal windows.
- Overlay behavior documented and tested.
- Alt-Tab/task switcher does not show layer surfaces.

Exit criteria:

- Stacking semantics match protocol expectations.

---

### Phase 7 — Keyboard interactivity and focus policy

Status: implemented, tested (`focus-*` cases). Core gained `meta_window_set_shell_focus_policy(window, focusable, focus_on_click)` (sets `window->input`, lets dock-type windows take focus on click, releases focus when a window becomes unfocusable). Plugin policy: `none` = unfocusable; `on_demand` = focusable and click-to-focus, never focused automatically; `exclusive` on top/overlay = focused on map/commit and re-focused whenever focus moves elsewhere (`notify::focus-window`), highest layer then newest surface wins; `exclusive` on bottom/background behaves like on_demand. Unmapped surfaces are unfocusable, so closing/unmapping an exclusive surface returns focus to the default window. Not verified: real click/keyboard input and popup keyboard behavior (Phase 8), demo dropdown. An exclusive surface also blocks the user from focusing normal windows by click (focus is taken back) — matches the protocol, but note for the shell UX.

Goal: implement `keyboard_interactivity` modes correctly.

Tasks:

1. Add focus-policy API if needed.
2. Implement `NONE`:
   - no keyboard focus
   - pointer input still works
3. Implement `ON_DEMAND`:
   - click/normal focus semantics
   - user can unfocus
4. Implement `EXCLUSIVE`:
   - topmost eligible top/overlay layer receives focus
   - bottom/background policy decided and implemented
5. Update policy on state changes, map/unmap, layer changes.
6. Ensure popups inherit expected keyboard behavior.

Validation:

- Demo keyboard mode dropdown.
- Test text entry in layer surface when allowed.
- Test no keyboard focus when `NONE`.
- Test focus returns to normal windows when appropriate.

Exit criteria:

- Keyboard behavior follows protocol.

---

### Phase 8 — XDG popup compliance

Status: partially implemented, tested (`popup-valid`, `popup-parent-unmapped`, `popup-already-parented`). Done: `meta_wayland_xdg_popup_set_parent_surface()` now rejects a popup that already has a parent or was already committed (the layer surface gets `invalid_surface_state`; wrong-interface resources are already rejected by libwayland itself). External-shell roles now emit the surface `unmapped` signal when their buffer is removed (the window stays alive), and a popup with an external parent is dismissed with `popup_done` instead of the client getting a `not_the_topmost_popup` error; the handler is disconnected after firing (this fixed a teardown crash). Placement relative to the layer window geometry is covered by `popup-valid`. Not done / not verified: no automated pointer test of explicit grabs, outside-click dismissal or nested popups (they use Mutter's generic popup grab, which layer parents share); the `external_parent` flag (non-grab popups get `window->input = external_parent`) is kept, as it is not a workaround for the old ping wedge. Manual `gtk4-layer-demo` retest is still pending.

Goal: make `zwlr_layer_surface_v1.get_popup` fully compliant instead of approximate.

Tasks:

1. Formalize external popup parent API.
2. Validate popup resource:
   - xdg popup
   - created with null parent
   - not yet committed
3. Correct popup placement relative to layer surface geometry.
4. Correct popup constraining.
5. Correct explicit grab behavior without pointer wedges.
6. Correct dismissal on outside click.
7. Correct nested popups/topmost rules.
8. Remove current grab-suppression workaround if replaced by correct implementation.

Validation:

- `gtk4-layer-demo` dropdowns/popovers.
- Repeated open/close/click tests.
- Outside-click dismissal.
- Nested popup if GTK creates one.
- No pointer/keyboard focus wedge.

Exit criteria:

- Popups behave like normal GTK popovers/menus on layer surfaces.

---

### Phase 9 — Access control and production policy

Goal: decide whether/how layer-shell is exposed.

Tasks:

1. Decide policy for this branch:
   - always-on dev branch
   - env var gate
   - experimental feature
2. If gating:
   - do not advertise global unless enabled
   - document how to enable
3. Longer-term:
   - integrate with global filtering / security policy
   - consider portal story if needed

Validation:

- Unauthorized clients do not see global if policy says so.
- Authorized/dev session works.

Exit criteria:

- Exposure policy is explicit and documented.

Status (done):

- Policy is selected by the `MUTTER_LAYER_SHELL` environment variable,
  read when the plugin creates the layer shell:
  - unset or `1`: global advertised to every client (default, dev branch)
  - `restricted`: global registered with the Wayland filter manager and only
    visible to clients with `META_WAYLAND_CLIENT_CAPS_LAYER_SHELL`
  - `0`: global not created; `meta_layer_shell_new()` returns NULL
  - any other value: warning, treated as `0`
- Tests `policy-off` and `policy-restricted` recreate the shell under each
  policy and check an ordinary client does not see the global.
- Not covered: a positive test for a client holding the cap, since the test
  harness does not launch clients with caps.
- No sandbox/security-context detection exists in Mutter, so `restricted`
  relies on compositor-launched clients being granted the cap. A portal
  story is left for later.

---

### Phase 10 — Automated tests and compliance hardening

Goal: prevent regressions and demonstrate compliance.

Tasks:

1. Add protocol test client(s):
   - valid lifecycle
   - invalid lifecycle
   - geometry
   - exclusive zones
   - popups
   - output selection
2. Add Mutter tests:
   - configure serials
   - work-area changes
   - stacking
   - focus policy
3. Add demo smoke test instructions or script.
4. Run broader test subset.

Validation commands TBD, but likely include targeted Wayland tests under `src/tests`.

Exit criteria:

- Key protocol paths covered by tests.
- Manual demo testing no longer the only validation.

Status (done, hardening pass):

- The test suite (`wayland-layer-shell`, 60+ cases) covers lifecycle, invalid
  requests, geometry, exclusive zones, output selection/removal, stacking,
  keyboard focus, popups and exposure policy.
- Hardening tests added: `hardening/surface-destroyed-first`,
  `hardening/abrupt-exit` (client vanishes holding a zone and exclusive
  keyboard focus) and `hardening/stress` (60 surfaces, all layers, varied
  map/unmap/destroy orders).
- Bug fixed: destroying the wl_surface before the layer surface destroyed the
  layer surface resource, so any later request on it killed the client with an
  invalid-object error. The resource now stays alive and inert (requests are
  ignored, as the protocol specifies) and the remaining surfaces are
  re-arranged from a later, not from inside surface disposal (which crashed
  when focus moved while the surface was half destroyed).
- Known gap: `get_popup` on an inert layer surface creates no xdg_popup
  resource.
- Demo smoke test: run `gtk4-layer-demo` (or any wlr-layer-shell client)
  in a devkit session; still manual.

---

## 4. Feature checklist

Use this as the working punch list.

| Feature | Status | Target phase |
|---|---:|---:|
| Global advertised | partial/done | 0 |
| Basic role/window creation | partial/done | 0 |
| Initial configure | implemented, tested | 1 |
| Configure serial tracking | implemented, tested | 1 |
| Buffer-before-configure validation | implemented, tested | 1 |
| Already-constructed validation | implemented, tested | 1 |
| Null-buffer unmap/remap | implemented, tested | 1 |
| Double-buffered state | implemented, tested | 2 |
| Size/anchor validation | implemented, tested | 2 |
| Exclusive-edge validation | implemented, tested | 2 |
| Output selection | implemented, tested | 3 |
| Output hotplug/removal | implemented, tested | 3 |
| Per-output arrangement | implemented, tested | 4 |
| Margins/anchors full geometry | implemented, tested | 4 |
| Multiple layer surfaces | implemented, tested | 4 |
| Exclusive zones | stored only | 5 |
| Work-area struts | missing | 5 |
| Stacking layers | missing | 6 |
| Skip taskbar/switcher/pager | missing | 6 |
| Keyboard `none` | missing | 7 |
| Keyboard `on_demand` | missing | 7 |
| Keyboard `exclusive` | missing | 7 |
| Basic popups | partial | 8 |
| Popup placement/constraining | partial/buggy | 8 |
| Popup grabs/dismissal | workaround | 8 |
| Access control | missing | 9 |
| Automated tests | missing | 10 |

---

## 5. Current files

Core/generic API:

- `src/wayland/meta-wayland-external-shell-role.c`
- `src/wayland/meta-wayland-external-shell-role.h`
- `src/wayland/meta-wayland-xdg-shell.c`
- `src/wayland/meta-wayland-xdg-shell.h`

Plugin:

- `src/compositor/plugins/default.c`
- `src/compositor/plugins/layer-shell.c`
- `src/compositor/plugins/layer-shell.h`
- `src/compositor/plugins/meson.build`

Protocol/build:

- `src/wayland/protocol/wlr-layer-shell-unstable-v1.xml`
- `src/meson.build`

Testing helper:

- `agents/test-run.sh`

---

## 6. Suggested next immediate steps

Recommended order from the current state:

1. **Finish Phase 0**
   - Confirm mouse/pointer responsiveness in `gtk4-layer-demo` after popup/dropdown interactions.
   - If fixed, commit the popup/input patch.

2. **Finish Phase 1 validation**
   - Add focused lifecycle protocol tests for valid lifecycle, buffer-before-configure, unknown ack serial, and unmap/remap.
   - Smoke-test `gtk4-layer-demo` after the stricter lifecycle checks.

3. **Phase 2: validation**
   - Implement invalid size and exclusive-edge errors.

4. **Phase 8 mini-slice: popup placement**
   - Even before full popup compliance, fix the placement warning and make GTK popovers robust.

5. **Phase 3/4: output + arrangement**
   - Honor output selection and implement a real arrange pass.

6. **Phase 5/6: struts + stacking**
   - Add core APIs for work areas and stacking.

This order keeps the demo usable while steadily replacing approximations with compliant behavior.
