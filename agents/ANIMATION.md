# ANIMATION

Small, predictable animations for window geometry changes, map/destroy and the gesture-driven workspace slide, in the layout manager ([LAYOUT.md](LAYOUT.md)).

**Status:** implemented (geometry FLIP, map/destroy, workspace slide with gesture drag, slide for `workspace N` and focus spill). Not verified on screen or with a real touchpad: the headless scripts check end states only. Xwayland untested. Hardware checklist: [VISUAL-CHECKS.md](VISUAL-CHECKS.md).

## Principles

1. State first, animation second: the layout tree and frame rects are applied immediately; animations only change actor visuals (translation, scale, opacity) and are discarded when superseded.
2. Real window actors are never reparented; slides use `ClutterClone` panels, geometry uses per-actor transforms.
3. One animation per (actor, property); a new request starts from the current visual value (interruptible).
4. Short and uniform: 150-250 ms, `EASE_OUT_QUAD` (`OUT_CUBIC` for slides).
5. Completion handlers check `is_finished`, use weak references and are idempotent.
6. With animations disabled the final state is applied at once and completion callbacks run synchronously.
7. Layout test scripts run with animations disabled, so they stay deterministic.

## Features

| Animation | Behavior |
|---|---|
| Geometry change (move, resize, split, swap, maximize, tile/float toggle) | FLIP: the real frame jumps to the new rect, the actor is offset and scaled to its previous visual rect (pivot 0,0) and eased to identity, `animations.duration`, `OUT_QUAD`. Interrupted animations start from the live transform. |
| Map | Fade and scale 0.9 to 1 about the centre, 150 ms. |
| Destroy | Fade and scale to 0.9, 150 ms, then `destroy_completed`. Remaining tiles animate via FLIP concurrently. |
| Scrolling pan | Clones of the columns move inside a clipped container while the real windows are transparent ([SCROLLING.md](SCROLLING.md#animated-pan)), `animations.duration`, `OUT_QUAD`. Replaces FLIP for any arrange that scrolls. |
| Workspace slide | Per-monitor clipped container with three panels (previous, current, next) of `ClutterClone`s; real windows are hidden during the slide. Used by gestures, `workspaceNext/Prev`, `workspace N` and focus spill. |
| Minimize | Unchanged Mutter default-plugin behavior. Layout-driven hiding (workspace switch) skips animation via the `skip-animation` qdata flag. |

FLIP is skipped for: a window's first placement (`LWin.placed`), hidden workspaces, workspace switches, held-key `resizeWindow*`, an active Mutter grab op, a running slide, and while a map/destroy effect runs.

### Workspace slide

Gestures drive `grab_begin/update/end` on the layout manager (one `LGrab` at a time):

- Drag: panels translate by the finger delta; rubber-band x0.25 past an end when wrap is off. Direction is decided on release from the sign of the offset and the release velocity, so the user may drag back across the origin.
- Release (`gestures.c`): velocity comes from timestamped deltas over the last ~100 ms (px/ms). Commit if dragged at least `threshold` (or `threshold_percent` of width, whichever is larger) and not flung back, or flicked forward at `flick_velocity` or more; otherwise cancel.
- `grab_end(direction, velocity)`: the slide continues from the live offset; duration is 3 * distance / velocity (`OUT_CUBIC`) clamped to `workspace_min..workspace_max`; without velocity 250 ms scaled by remaining distance. On finish the workspace switch is applied and the grab released.
- Cancel animates back to 0 and never switches (target -1). The manager does not use Mutter's `switch_workspace_completed` for virtual workspaces.
- Re-grab: `grab_begin` while a slide runs finishes the pending switch and carries the visual offset over (`LGrab.base`), so a fast second swipe never snaps. A stale completion callback is ignored.
- `workspace N` and focus spill use `slide_to`: one panel width toward the target; the panel on the target's side shows that workspace instead of the numeric neighbour, and `LGrab.force_dir` fixes the direction (wrap and skip-empty jumps are not numeric neighbours). Focus spill records `focus_dir/focus_cross` and focuses the entry window when the slide lands (`grab_finish`). Everything that cuts a slide short calls `grab_finish` so the pending switch and focus are never lost.
- Instant switch fallback: animations off, a command arriving mid-slide (the running slide is finished first), or the target is the active workspace.
- Windows mapped, destroyed or moved during a grab: panels are clone snapshots (a destroyed source freezes its last frame); real state updates underneath and the real windows reappear on release.
- The slide acts on the focused monitor (not the pointer monitor) and is clipped to that monitor's rect.

## Config keys

- `animations.spring` (`enabled`, `damping`, `duration`): damped-spring curve, off by default, used **only** for window create (map), destroy, orientation change (`toggleOrientation`) and `resizeWindow*`. Focus changes, workspace switches and slides, stacks and scrolling use plain easing; FLIP is also blocked for 800 ms after a workspace switch. Mechanism: the `layout_anim_spring_allow()` gate in `layout-anim.c`, opened by map/destroy and by the manager's 500 ms `spring_until` window. The slide itself never overshoots (panels are edge to edge), it uses a critically damped spring. There is no settle bounce after a slide (it was removed: the whole workspace popping 0.96 to 1 after landing looked wrong). The curve is the pure helper `layout-spring.c` (unit test `/layout/spring`); `layout-anim.c` attaches it as a Clutter progress function. `agents/test-spring.sh` checks final state is unchanged. Headless screenshot burst during a tile resize showed overshoot and ringing (edge passed the target by about 65 px at damping 0.4, then settled); feel on real hardware is still to judge.
- `animations` (`enabled`, `duration`, `workspace_min`, `workspace_max`): [CONFIG.md](CONFIG.md#animations). Map/destroy are fixed at 150 ms with no per-effect switches.
- Gesture options (`fingers` 3-5 default 4, `threshold`, `threshold_percent`, `flick_velocity`): [CONFIG.md](CONFIG.md#gestures).
- Env `MUTTER_DEBUG_DISABLE_ANIMATIONS=1` overrides everything.
- Debug commands `slideBegin`, `slideUpdate <px>`, `slideEnd <-1|0|1> [velocity px/ms]` drive the slide without a touchpad (see `MUTTER_LAYOUT_SCRIPT` in [LAYOUT.md](LAYOUT.md)).

## Source files

All in `src/compositor/mutterland/`:

- `layout-anim.{c,h}`: `layout_anim_actor_to()` (implicit animation from the current value, GWeakRef-safe done callback, synchronous completion when disabled), `layout_anim_configure()`, enabled/duration/slide-clamp getters.
- `layout-manager.c`: `lwin_apply_rect()` (FLIP), `LGrab` slide (`grab_begin/update/end`, `slide_run`, `slide_to`, `grab_finish`).
- `gestures.c`: swipe state, velocity, commit rule.
- `default.c`: map/destroy/minimize hooks and the 250 ms `size_change` snapshot effect (still used for unmanaged windows and maximize/fullscreen paths).

## How to test

The `agents/test-layout*.sh` scripts ([MUTTERLAND.md](MUTTERLAND.md#test-scripts)) run with animations disabled and assert end states. The slide debug commands above exercise the grab state machine headlessly. Visual checks need a nested run (`agents/test-run.sh`) with animations on.

## Known gaps

- Nothing verified on screen or with a real touchpad (velocity units depend on libinput).
- Xwayland windows resize synchronously and may flash under FLIP; untested.
- The `size_change` snapshot effect can overlap FLIP when an arrange step unmaximizes a window.
- FLIP scales the client's old buffer for 200 ms, which blurs text briefly (accepted).
- Slide previews can be stale for workspaces changed while hidden.
- No animation for minimize changes (by design); no per-effect config switches. Spring is global (not per effect) and not yet fed by gesture release velocity: a released swipe uses the existing velocity formula with the spring curve shape.
- Shadows and borders ride on the `MetaWindowActor` transform; combination with the border effect not visually checked.

## Agent notes

- **Why FLIP.** Wayland clients commit buffers asynchronously, so animating real size is impossible; transform-based FLIP is the only option. Held-key resizes and interactive resizes must not animate (arrange passes no-animate in those cases).
- **Why clones for the slide.** A prior out-of-tree prototype reparented the real actors into three containers. That was fragile (leaked `orig_parent`, lost stacking order, wrong parent for windows mapped or destroyed mid-gesture), committed a switch by starting a second animation from 0 (jump back then slide, or refusal), used linear easing and fixed duration, and sized to the whole display. The clone design plus "continue from the live offset" fixed those. Kept from it: three-panel model, flick-aware commit, cancel = animate back.
- **Pitfall.** Destroy re-sets the actor pivot to the centre because FLIP leaves it at 0,0. The destroy callback data used to leak; fixed.
- **Rejected.** Reparenting real actors; per-effect booleans (`map`, `destroy`, `geometry`); a `gestures.workspace_fingers` option (the existing `gestures.fingers` is used; other finger counts are `swipes[]` command bindings); pointer-based monitor choice for the slide.
- **Verification.** Headless scripts check end states only. The old `5 * last_dx` flick heuristic was replaced by the velocity rule above. Slide cancel must not emit `switch_workspace_completed`.
- **Open for later.** Jumps >1 currently slide one panel width (cross-fade-like preview), not a multi-panel travel.
- **Code comment cites.** `layout-anim.h` and `README.md` cite this file without section numbers.
