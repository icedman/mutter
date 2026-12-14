# ANIMATION — simple animations for the layout system

Status: all five phases implemented (see §7 for the order, §9–§11 for what was built). §1 is the historical Mutterland analysis; §4–§6 are the original design, with deviations noted in §9–§11. Builds on `agents/LAYOUT.md`.
Goal: small, predictable animations for window move / split / resize /
maximize / map / destroy, plus the gesture-driven workspace switch.
Animations must never be required for correctness: layout state is always
updated first, animation is a cosmetic overlay and can be skipped
(`MUTTER_DEBUG_DISABLE_ANIMATIONS=1`, config `animations.enabled=false`).

## 1. What Mutterland does (reference, `../mutterland`)

### 1.1 `animator.c`
* `actor_animate()` wraps Clutter implicit animations
  (`save_easing_state` / `set_easing_*` / `g_object_set_valist` /
  `restore_easing_state`), returns the transition so callers can connect
  `stopped`. With animations disabled it uses 10 ms instead of skipping.
* Map/destroy animation is commented out; `animate_map` just shows the actor.
* Workspace switch: `prepare_switch_animation()` creates three full-screen
  containers (prev / current / next) on the stage and **reparents the real
  window actors** into them (remembering `orig_parent`); other windows are
  hidden. `grab_switch_animation(dx)` sets `translation-x` of the three
  containers to `±width + dx*0.9`. `run_switch_animation(direction, speed)`
  animates `translation-x` linearly, 350 ms * (0.75+speed), and on `stopped`
  calls `release_switch_animation()` (reparent back, show/hide by workspace,
  destroy containers) then `meta_plugin_switch_workspace_completed()`.

### 1.2 `gestures.c`
* 4-finger touchpad swipe via `captured-event::touchpad`. After |dx| > 8 px
  the grab starts (`prepare_switch_animation`), `fx += dx` each update.
* End: commit if `|fx| + 5*|last dx| >= max(100, 10% width)` (flick counts);
  else cancel. Commit = `meta_workspace_activate(index±1)`; cancel (or no
  neighbour) = `run_switch_animation(0, 0)` (slide back to origin).

### 1.3 Problems found (why it is "buggy")
1. **Commit does not continue from the drag position.** `end_grab` activates
   the workspace; Mutter then calls the plugin's `switch_workspace` hook which
   starts a *new* animation from translation 0 (or is refused:
   `prepare_switch_animation` returns FALSE if `desktop2` exists, and
   `run_switch_animation` returns early if a timeline is live). Result: jump
   back then slide again, or no animation.
2. Target of a committed slide is computed from the sign of `fx` only, and the
   animation target (`-width*direction`) is relative to 0, not to the current
   offset; duration is fixed regardless of remaining distance.
3. Linear easing: feels mechanical, velocity at release is discarded.
4. Reparenting real actors is fragile: `orig_parent` leaks on destroyed
   windows, stacking order is lost (`set_child_below_sibling(NULL)` per
   window), sticky/unmanaging windows special-cased, and a window mapped or
   destroyed mid-gesture ends up in the wrong parent.
5. `stopped` handler assumes the animation finished (`is_finished` ignored)
   and always calls `switch_workspace_completed`, even for a cancel where no
   switch was requested. `tml_*` pointers are cleared only on `stopped`; kill
   path calls `clutter_timeline_stop` on all three but handler runs once.
6. No rubber-banding at the ends: with no neighbour the commit falls into
   "run_switch_animation(0)" silently. Also single-screen sized
   (`meta_display_get_size`) — wrong with several monitors.
7. Gesture state lives in globals, gesture cancel vs. end are both routed to
   the same animation without checking an in-flight animation.
8. Map/destroy animations are disabled; `animate_destroy` is empty (the
   window disappears abruptly and `destroy_completed` bookkeeping is absent).

### 1.4 Worth keeping
* The three-panel model (prev / current / next) with translation-based drag.
* Flick-aware commit threshold; cancel = animate back.
* `actor_animate` helper shape (easing state + returned transition).

## 2. What already exists in this tree

* `layout-manager.c` `LGrab` slide (done in "per-monitor slide" commit):
  per-monitor clipped container with 3 panels of **`ClutterClone`s** (real
  actors are never reparented; real windows are hidden during the slide).
  `grab_begin/update/end(direction)`, rubber-band ×0.25 at ends without wrap,
  `slide_run(target)` animating `translation` with EASE_OUT_QUAD,
  100–350 ms scaled by remaining distance, from the *current* panel
  translation (so release continues from the drag position); on `stopped`
  it calls `switch_workspace` then `grab_release`. Cancel = target back to
  origin with no workspace change. `workspace_step` uses the slide for ±1
  unless animations are disabled.
* `gestures.c`: 4-finger horizontal swipe → `grab_*`; threshold
  `max(100, 10% width)` (commit rule since phase 4: see §9).
* `default.c`: map / destroy / minimize / size_change hooks, 250 ms
  size-changed snapshot effect, tile preview. Map/destroy were tidied in
  phase 3 (§11); the snapshot effect is still there for maximize/fullscreen.

(State before phases 1–5; the gaps found here are what §9–§10 closed.)

## 3. Principles

1. State first, animation second: tree/arrange results are applied
   immediately; animations only affect actor *visuals* (translation, scale,
   opacity) and are discarded if superseded.
2. Never reparent real window actors; use clones or per-actor transforms.
3. One animation per (actor, property) at a time; a new request starts from
   the *current* visual value and replaces the old one (interruptible).
4. Short and uniform: 150–250 ms, EASE_OUT_QUAD (CUBIC for slides). No
   per-effect bespoke timings except slide scaling by distance.
5. Every `stopped` handler checks `is_finished`; cleanup must be idempotent
   and safe if the actor was destroyed (weak pointers).
6. Respect `MUTTER_DEBUG_DISABLE_ANIMATIONS` and `animations.enabled`:
   apply final state immediately, call completion callbacks synchronously.
7. Layout-managed headless tests run with animations disabled, so tests stay
   deterministic.

## 4. Animations

### 4.1 Window geometry change (move / resize / split / maximize / swap)
Wayland clients commit their new buffer asynchronously, so animating real
size is impossible; use the "FLIP" technique with a transform:
* Before `meta_window_move_resize_frame` in the layout `arrange`, record the
  old frame rect (`old`) of every window whose target differs.
* After the new frame is applied (on `size-changed`, or immediately for
  pure moves), set the actor translation to `old.xy - new.xy` and
  (if size changed) scale from `old.size/new.size` about the top-left pivot,
  then animate translation→0 and scale→1 (200 ms, EASE_OUT_QUAD).
* Pure moves (swap, rotate, move-in-tree): translation only. Resizes (split,
  close neighbour, ratio resize): translation+scale; during the animation
  the client's new buffer is scaled — acceptable for a short transition.
* Keyboard-repeat resize (`resizeWindow*` held) and interactive mouse
  resize **must not** animate: arrange passes `animate=FALSE` when invoked
  from a resize step, while a grab-op is active, or if the previous
  animation is < 50 ms old (coalesce).
* Maximize/unmaximize/fullscreen and tile/float toggle use the same path;
  replaces the current 250 ms snapshot-clone effect in `size_change` for
  layout-managed windows (keep the existing one for unmanaged windows).
* Implementation: one helper `layout_anim_rect(actor, old, new)` in a new
  `layout-anim.{h,c}`; the manager calls it from `arrange` with the old
  rect captured per `LWin`. Hidden workspaces never animate (lazy arrange).

### 4.2 Map (new tile)
Fade+scale in: opacity 0→255, scale 0.9→1 about the centre, 150 ms. In
tiling, the *other* windows animate to their new rects via 4.1 concurrently.
Floating windows: same fade/scale. Call `meta_plugin_map_completed` when the
timeline stops (or immediately if disabled), guarding `is_finished`.

### 4.3 Destroy / close
Snapshot with a `ClutterClone` (or reuse the actor in the destroy hook),
fade+scale out 0.9, 150 ms, then `meta_plugin_destroy_completed`. The
remaining tiles re-arrange and animate via 4.1 at the same time.

### 4.4 Minimize / unminimize
Existing behaviour stays. Layout-driven hiding (workspace switch) already
skips animation through the `skip-animation` qdata flag; keep that.

### 4.5 Focus-spill / command workspace switch
`workspace N`, `workspaceNext/Prev` (±1) use the slide (already). Focus-spill
and jumps >1 currently switch instantly; later: slide with direction from
index delta (jumps >1 slide one panel width, preview panels are the
neighbours; cross-fade acceptable).

## 5. Gesture-driven workspace switch (the special animation)

State machine per gesture (all in the manager, one `LGrab` at a time):

```
IDLE --(finger-count match, |dx|>8px horizontal)--> DRAGGING
DRAGGING --update(dx)--> panels translation = fx (× 1.0; rubber-band ×0.25
                         past an end when wrap is off)
DRAGGING --end, travel >= threshold--> COMMITTING
DRAGGING --end, travel <  threshold--> CANCELLING
DRAGGING --cancel (libinput)---------> CANCELLING
COMMITTING: animate panels from CURRENT offset to ±width, duration scaled by
            remaining distance (100–350 ms), then switch_workspace(target)
            and release the grab. If the target is at an end without wrap
            → CANCELLING instead.
CANCELLING: animate panels from CURRENT offset back to 0, no workspace
            change; release the grab on finish.
any state + new gesture/command: if an animation is running, jump it to its
            end state (finish) *or* re-grab from the current offset (preferred
            for a new drag: begin continues from the live translation, so a
            fast second swipe never snaps).
```
Details / rules:
* **Continues from the drag position**: the animation start value is the
  live `translation-x`, never 0. Velocity is estimated from the last 2–3
  update deltas (`v = Σdx / Σdt`); commit direction can also follow velocity
  when |fx| is small but v is high (flick), cancel when v opposes fx.
  Duration = remaining / max(v, v_min) clamped 100–350 ms; easing OUT_CUBIC.
* **Cancellation**: windows return to position: clones animate back to the
  origin; the real windows were never moved, so on release they are shown
  again with *no* state change (no `switch_workspace`, no
  `meta_plugin_switch_workspace_completed` — only emit completed when we
  actually requested a switch).
* The user may also drag back across the origin before releasing; direction
  is decided on release from the sign of `fx` (and velocity), not at begin.
* Per-monitor: the grab acts on the monitor under the pointer/focus; panels
  are clipped to that monitor's rect (not the whole display).
* Finger counts: 4 = workspace drag (default); 3 (and others) can be bound
  via `gestures.swipes`; a future `gestures.workspace_fingers` (3|4) option
  picks which count drives the drag, the other staying a command binding.
* Windows mapped/destroyed/moved during the grab: panels are snapshots
  (clones keep rendering their source; a destroyed source freezes the last
  frame), and the real state updates underneath; on release the real
  windows reappear correctly. Never reparent.
* Thresholds from config: `gestures.threshold` (px, default 100),
  `gestures.threshold_percent` (default 10).

## 6. Config

```json
"animations": {
  "enabled": true,
  "duration": 200,
  "workspace_min": 100, "workspace_max": 350
}
```
`duration` is the geometry (FLIP) time; map/destroy are fixed at 150 ms and
there are no per-effect switches (the originally proposed `map`, `destroy`,
`geometry` booleans were not implemented). Gesture options live under
`gestures` (`fingers`, `threshold`, `threshold_percent`, `flick_velocity`).
Env `MUTTER_DEBUG_DISABLE_ANIMATIONS=1` overrides everything.

## 7. Implementation order

1. `layout-anim.{h,c}`: helper `anim_actor_to(actor, props…, duration, mode,
   done_cb)` with weak-ref safety, `is_finished` handling, disabled-path.
2. Geometry FLIP (4.1) in `arrange` with `animate` flag; tests via script
   with animations on (visual check) and off (assertions).
3. Map/destroy (4.2/4.3) for layout-managed windows.
4. Gesture polish (§5): velocity-based commit/duration, verify cancel path
   does not emit `switch_workspace_completed`, multi-monitor clip, re-grab
   from live offset; config options.
5. Slide for focus-spill and jumps > 1 (4.5).

## 8. Risks / open questions

* FLIP scaling of Wayland surfaces blurs text for 200 ms; acceptable, but
  Xwayland windows resize synchronously and may flash — test needed.
* Server-side decorated or shadowed actors: translation is on the
  `MetaWindowActor`, so shadows follow; verify with `window-border.c` overlay.
* Interaction with `size_change` hook (existing 250 ms snapshot) — must be
  suppressed for layout-managed windows to avoid double animation.
* Real touchpad events never exercised so far; testing needs a physical
  device or libinput replay (`evemu`/uinput).
* Stale slide previews for workspaces changed while hidden (known).

## 9. Phase 4 as implemented

* `gestures.c`: release velocity from timestamped deltas over the last
  ~100 ms (`add_sample` / `current_velocity`, px/ms along the drag).
  Commit if dragged >= threshold and not flung back, or flicked forward at
  >= `gestures.flick_velocity` (default 2 px/ms); otherwise cancel. This
  replaces the old `5 * last_dx` heuristic.
* `grab_end(direction, velocity)`: the slide continues from the live offset;
  duration = 3 * distance / velocity (OUT_CUBIC), clamped to
  `animations.workspace_min..max`; without velocity 250 ms * remaining.
* Re-grab: `grab_begin` while a slide runs finishes the pending switch and
  carries the visual offset over (`LGrab.base`), so a fast second swipe
  never snaps. A stale completion callback is ignored.
* Cancel never switches (target -1); the manager does not use Mutter's
  `switch_workspace_completed` for virtual workspaces at all.
* Debug commands `slideBegin`, `slideUpdate <px>`, `slideEnd <dir> [v]`
  drive this without a touchpad (see MUTTER_LAYOUT_SCRIPT).
* Monitor choice stays "focused monitor" (not pointer). Finger count is the
  existing `gestures.fingers` (3-5, default 4).
* Not verified with a real touchpad; velocity units depend on libinput.

## 10. Phase 5 as implemented

* `workspace N` and focus-spill slide one panel width toward the target
  (`slide_to`): the panel on the target's side shows that workspace instead
  of the neighbour, `LGrab.force_dir` fixes the direction (wrap and
  skip-empty jumps are not numeric neighbours).
* Focus spill records `focus_dir/focus_cross` in the grab; the entry window
  is focused when the slide lands (`grab_finish`). Every place that cut a
  slide short now calls `grab_finish` so the pending switch and focus are
  never lost.
* Falls back to the instant switch when animations are off, with commands
  arriving mid-slide (the running one is finished first), or when the target
  is the active workspace.

## 11. Phases 1–3 as implemented, and status

* **Phase 1** `layout-anim.{c,h}`: `layout_anim_actor_to()` (implicit
  animation from the current value, GWeakRef-safe done callback, synchronous
  completion when disabled), `layout_anim_configure()`, enabled/duration/slide
  clamp getters. The slide uses it.
* **Phase 2** `lwin_apply_rect()` (FLIP): the real frame jumps, the actor is
  offset/scaled to its previous visual rect and eased to identity (pivot
  0,0, OUT_QUAD, `animations.duration`). Starts from the live transform when
  interrupted. Skipped for: a window's first placement (`LWin.placed`),
  hidden workspaces, workspace switches, held-key `resizeWindow*`, an active
  Mutter grab op, a running slide, and while a map/destroy effect runs.
* **Phase 3** map/destroy in `default.c`: 150 ms, 0.9 scale about the centre
  (destroy re-sets the pivot because FLIP leaves it at 0,0), leak of the
  destroy callback data fixed, switch via `layout_anim_enabled()`.
* **Status / known gaps**: nothing was verified on screen or with a real
  touchpad (headless scripts check end states only); Xwayland untested; the
  `size_change` snapshot effect can overlap FLIP when the arrange step
  unmaximizes a window; no animation for minimize changes by design.
