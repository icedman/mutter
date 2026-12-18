# Visual checks

What has been verified by looking at pixels, and what still needs a person on real hardware. Do not mark a visual feature verified without evidence here.

## Headless (automated)

`agents/test-visual.sh` starts the uninstalled build headless with `protocols.screencopy` on, opens two `foot` windows, captures with `grim`, and `agents/tools/visual-check.py` (Python PIL) asserts pixels. Screenshots stay in `/tmp/visual-check/` for a human look.

| Check | Result |
|-------|--------|
| Focused border colour (red) and unfocused (blue) | pass |
| Border thickness equals `border.thickness` (8 px) | pass |
| Top and side edges continuous, no gaps | pass |
| Window content visible inside the border | pass |
| Rounded corner (radius 24) clips the border at the outer corner | pass |
| Focus swap: after the front window closes the remaining one is red | pass |
| No CRITICAL in the compositor log | pass |
| Screencopy (`grim`) works against the headless compositor | pass |

Limits: floating layout, one scale. `MUTTER_DEBUG_DUMMY_MONITOR_SCALES` does not affect `--virtual-monitor`, so HiDPI and fractional-scale seams are **not** checked. Animations are disabled in this test, so it says nothing about motion.

## Spring motion

Not part of the automated pixel test. A one-off headless burst of `grim` shots while a second tiled window opened (spring `damping 0.4`, 600 ms) showed the dividing edge go 1277 → 1203 → 703 → 568 → 640 → 625 → 634 → 638 → 636 → 635: it overshoots the final 635 and rings in. With spring off the same run approaches 635 without crossing it. This proves the curve is applied, not that it feels good.

## Hardware checklist (not done)

Run in a real session and tick off with date and notes.

- [ ] Border at scale 1.5 and 2: no seam at the corners, thickness correct.
- [ ] Border while a window is being resized and dragged (handles, drag strip).
- [ ] Spring (`animations.spring.enabled`): tune `damping` and `duration` by eye; check tiling, map pop and workspace slide for jitter or clipped overshoot.
- [ ] Window geometry FLIP when tiles change: smooth, ends exactly on the layout.
- [ ] Map and destroy animation: no flash, no stuck ghost actor.
- [ ] FLIP and border together: the border follows the window and does not trail it.
- [ ] Workspace slide for `workspace N` and focus spill.
- [ ] Touchpad swipe drag: follows fingers, settles on release, cancel returns.
- [ ] `dms dpms off` blanks the screen and `dms dpms on` or any input wakes it ([DMS.md](DMS.md)).
- [ ] Xwayland window borders (Xwayland is deferred, see [LAYOUT.md](LAYOUT.md)).

## Adding a check

Extend `visual-check.py` and `test-visual.sh`. Prefer asserting colours at known pixels over image diffs, since fonts and wallpaper vary.
