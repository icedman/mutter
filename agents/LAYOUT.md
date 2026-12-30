# Layout system

Per-monitor virtual workspaces with tiling (split tree) and floating modes, directional focus with workspace spill, window rules, and the commands that drive them.

**Status:** implemented (workspaces, floating, tiling tree, directional focus and spill, monitor commands, swap/move/resize/rotate, rules, animations). Disabled unless `layout.enabled` is `true`. Xwayland is untested. Stacks (tabbed groups) are implemented, see [STACKS.md](STACKS.md); so is a scrolling mode, see [SCROLLING.md](SCROLLING.md). Interactive swap mode and `ext-workspace` exposure of virtual workspaces: see Known gaps.

## Features

- **Model:** monitors own workspaces; workspaces own windows. Each workspace has a mode, `tiling` or `floating`, switchable at runtime. Focus is remembered per workspace.
- **Virtual workspaces:** per monitor, independent switching (see Reference: why virtual).
- **Directional focus** (`focusWindow{Left,Right,Top,Bottom}`): when the focused window is already at the edge, focus spills to the previous/next workspace, optionally wrapping. Focus never crosses monitors implicitly; only explicit commands (key binding, gesture, D-Bus, all through `meta_commands_dispatch`) and clicks do.
- **Tiling tree** with per-node orientation, weights, gaps, swap/move/resize/rotate; floating windows inside tiling workspaces (`toggleFloating`).
- **Window rules** evaluated at first map.
- **Animations** for geometry changes, map/destroy and workspace slides ([ANIMATION.md](ANIMATION.md)).
- **Misplacement watchdog** that re-arranges windows a client left off their slot.
- Layer-shell surfaces ([LAYER_SHELL.md](LAYER_SHELL.md)) are exclusive-zone inputs to the work area, not managed windows.

## Config keys

Full tables: [CONFIG.md](CONFIG.md#layout), [CONFIG.md](CONFIG.md#rules), [CONFIG.md](CONFIG.md#gestures), [CONFIG.md](CONFIG.md#animations), [CONFIG.md](CONFIG.md#bindings--vars). Summary of `"layout"` keys (defaults): `enabled` (false), `default` (`floating`|`tiling`), `workspaces` (4, 1-32), `wrap_workspaces` (false), `workspace_axis` (`horizontal`|`vertical`|`both`), `spill_skip_empty` (false), `gap` (8), `outer_gap` (8), `min_size` (120), `min_ratio` (0.1), `new_split` (`auto`|`horizontal`|`vertical`), `step` (40), `watchdog_retries` (3; 0 disables; max 10).

Runtime, not persisted: `setOption <name> <value>` for `wrap_workspaces`, `spill_skip_empty`, `workspace_axis`, `new_split`, `gap`, `outer_gap`, `step`.

Gesture bindings: `"gestures": {"swipes": [{"fingers": 3, "direction": "left|right|up|down", "command": "focusMonitorRight"}]}`. Direction is finger motion; same travel threshold as the workspace swipe; 4 fingers horizontal stays the workspace swipe. `gestures` also takes `fingers` (3-5, default 4, the workspace drag), `begin_distance`, `threshold`, `threshold_percent`, `flick_velocity` (2 px/ms). Top-level `animations`: `enabled` (true), `duration` (200 ms), `workspace_min` (100) / `workspace_max` (350) ms slide clamp.

Window rules (top-level `rules`, evaluated once when a window is first mapped; per field the first matching rule wins):

```json
"rules": [{"match": {"app_id": "pavucontrol", "title": "^Volume"}, "floating": true, "workspace": 3}]
```

`match.app_id` is an exact match on the WM class / app id (or sandboxed app id), `match.title` a regex; at least one is required and both must match. Actions: `floating` (keep out of the tiling tree) and `workspace` (1-based, on the window's monitor). Invalid entries log a warning and are skipped. Rules do not re-apply when a title changes later.

## Commands

| Command | Behaviour |
|---|---|
| `focusWindow{Left,Right,Top,Bottom}` | Directional focus with workspace spill (see Focus model) |
| `swapWindow{Left,Right,Top,Bottom}` | Swap leaves (tiling) |
| `moveWindow{Left,Right,Top,Bottom}` | Tiling: `layout_tree_move`, see below; at the edge goes to the adjacent workspace. Floating: nudge by `step` |
| `resizeWindow{Left,Right,Top,Bottom} [px]` | Adjust sibling weights / floating rect; negative px shrinks |
| `layoutSet tiling\|floating\|scrolling`, `layoutToggle` | Mode of the current workspace; `layoutToggle` flips floating and tiling (scrolling goes to floating) |
| `setColumnWidth`, `centerColumn`, `consumeIntoColumn`, `expelFromColumn`, `moveColumn{Left,Right}` | Scrolling workspaces only, see [SCROLLING.md](SCROLLING.md) |
| `toggleFloating` | Per-window; removes/reinserts the leaf in the tree |
| `toggleOrientation` | Flip the parent split |
| `rotateGroup [reverse]` | Cycle the children of the focused window's split; slot sizes stay |
| `toggleStack`, `stackWindow<Dir>`, `unstackWindow`, `focusTab`, `moveTab` | Tabbed tiles, see [STACKS.md](STACKS.md) |
| `workspace N`, `workspaceNext`, `workspacePrevious` | Honour `wrap_workspaces` |
| `workspaceBackAndForth` | Focused monitor returns to the workspace it showed before its last switch (per-monitor memory, no-op before the first switch). Verified headless |
| `moveWindowToWorkspace N\|next\|previous [follow]` | |
| `focusMonitor{Left,Right,Up,Down,Next,Previous}`, `focusMonitor N` | Geometric neighbour via logical-monitor layout; focuses that monitor's remembered window |
| `moveWindowToMonitor{Left,Right,Up,Down,Next,Previous} [follow]`, `moveWindowToMonitor <spec> [follow]` | Window joins the destination's active workspace, using its mode |
| `moveWorkspaceToMonitor <spec>` | Swaps the two monitors' active workspaces; mode and tree travel along |
| `setOption`, `layoutDump` | Runtime option; dump model |
| `debugMisplace`, `slideBegin`, `slideUpdate <px>`, `slideEnd <-1\|0\|1> [velocity]` | Debug: knock the focused window out of place (watchdog test); drive the workspace slide without a touchpad |

`moveWindow*` in tiling: past a sibling (swap in a 2-child split); with 3+ siblings it groups with the neighbour in a perpendicular split, COSMIC-style (`A|B|C`, focus C, move left gives `A|[B/C]`, and `toggleOrientation` then flips only that group); into a neighbouring group at the slot nearest its centre; or out of its group.

D-Bus/IPC is a thin mirror of the same command table ([IPC.md](IPC.md)).

## Source files

In `src/compositor/mutterland/`:

- `layout-manager.{c,h}`: `LayoutManager`, monitor/workspace/window tables, signal wiring, config parsing of the `layout` section, rules, watchdog.
- `layout-tree.{c,h}`: pure tree ops and geometry (GLib only, unit-tested).
- `layout-focus.{c,h}`: pure directional-focus / spill logic (GLib only, unit-tested).
- `layout-anim.{c,h}`: animation helper and `animations` config ([ANIMATION.md](ANIMATION.md)).
- `workspace-grab.h`, `gestures.c`: workspace slide / swipe.
- `commands.c`: thin command wrappers. `default.c` only calls `layout_manager_*` hooks; no layout logic in the plugin vfuncs.
- `window-border.c`: unrelated to layout, but its `size-changed` handler had a wrong signature (fixed).

## How to test

- Unit: `meson test -C build layout-tests` (`src/compositor/mutterland/tests/layout-tests.c`: tree and focus logic, randomized invariants).
- Headless scenarios (run from repo root against the uninstalled build; each runs a scripted command sequence through `MUTTER_LAYOUT_SCRIPT` with `foot` clients and prints the model dump (`tree=` s-expression, window rects) plus any CRITICAL/WARNING):
  - `agents/test-layout.sh`: workspaces
  - `agents/test-layout-tiling.sh`: tiling, `layoutSet`, `toggleFloating`
  - `agents/test-layout-focus.sh`: directional focus, spill, wrap
  - `agents/test-layout-monitors.sh`: monitor commands (two virtual monitors)
  - `agents/test-layout-ops.sh`: swap/move/resize/orientation/rotate
  - `agents/test-layout-rules.sh`: window rules
  - `agents/test-layout-wsmove.sh`: `moveWorkspaceToMonitor`
- `MUTTER_LAYOUT_SCRIPT="delay_ms:command;..."` dispatches commands from inside the compositor. `G_MESSAGES_DEBUG=all` logs each watchdog mismatch.

## Reference

### Why virtual workspaces

`MetaWorkspace` is global, not per-monitor (with `workspaces-only-on-primary` secondary monitors are merely sticky), so per-monitor workspaces cannot be expressed with Mutter workspaces. The plugin owns a virtual workspace model and Mutter stays at one workspace. `meta_prefs_set_num_workspaces` writes GSettings, so it is not used. Managed windows are made **sticky** (Mutter's own switching never hides them) and windows of inactive virtual workspaces are hidden with `meta_window_minimize()`; a per-window qdata flag makes `default.c` `minimize()` skip the animation.

### Data model

```
LayoutManager                     (one per plugin)
 ├─ LayoutMonitor[]               keyed by logical monitor
 │   ├─ active_ws
 │   ├─ LayoutWorkspace[]  { mode (TILING|FLOATING), tree, floating list, focus, ... }
 │   └─ work_area                 monitor rect minus struts/exclusive zones
 ├─ LayoutWindow table            MetaWindow* -> { monitor, workspace, floating, float_rect, node }
 └─ focused_monitor
```

Ownership:

- A window belongs to exactly one `(monitor, workspace)`: the focused monitor's active workspace at map time; rules may override the floating flag and workspace.
- Moving a window across monitors removes it from its tree and inserts it into the destination's active workspace using that workspace's mode.
- Eligible windows (`is_eligible()`): `NORMAL`, no transient parent, not skip-taskbar, can be minimized. Dialogs/transients float and never enter the tree. Docks and layer-shell surfaces are excluded.
- Work area: monitor minus struts and layer-shell exclusive zones (layer-shell reports changes; the monitor is re-arranged).

### Tiling tree (`layout-tree.c`)

Nodes are LEAF (window) or SPLIT (orientation, children, weights). Invariants: a SPLIT has at least 2 children (collapsed otherwise); consecutive SPLITs of the same orientation merge; weights sum to 1 with a minimum share of `min_ratio`.

- **Insertion:** next to the most recently focused window of the workspace; orientation from `new_split` (`auto` splits the longer side of the focused rect). If the tree has no room (`min_size`) or the window cannot be resized, it floats (`LWin.floating`). Maximized windows are unmaximized when tiled; fullscreen ones are skipped.
- **Geometry** (`arrange`): each child gets `weight x parent_extent` minus `gap` between siblings and `outer_gap` at the work-area edge; leaf rects are applied with `meta_window_move_resize_frame`; client minimum sizes are respected (overflow clamped, logged once).
- **Tree membership is kept in every mode**; only applying the tree (moving windows) depends on the workspace being tiling and active. Switching floating to tiling is "restore `float_rect`" / "arrange" with no reconcile step; hidden workspaces are arranged lazily when switched to. New windows opened in floating mode are inserted by the normal rule.

### Floating mode

- `float_rect` is remembered on `position-changed`/`size-changed`, guarded by state (window in the tree of a tiling workspace), not by timing, because Wayland geometry signals arrive after the client acks the configure. The rect is taken before the first insert on map; moving to another monitor shifts it by the monitor offset.
- Tiling to floating restores each leaf to its `float_rect` (or current rect); the tree is kept.
- `toggleFloating` in a tiling workspace removes the leaf (siblings reflow) and raises the window; toggling back reinserts next to the focused leaf.
- Floating directional focus uses a geometric centre-distance score over that workspace's windows.

### Focus model

- `LayoutWorkspace.focus` follows focus changes of owned windows. Activating a workspace focuses its remembered window (fallback: MRU, else the monitor becomes focused without a window).
- **Focus without a window:** landing on an empty workspace/monitor unsets input focus and remembers the monitor (`explicit_monitor`) until a window is focused; directional/monitor commands continue from there.
- Hidden workspaces are never focus candidates.
- **Monitor focus is sticky:** closing or minimizing the focused window, emptying a workspace (switch, `moveWindowToWorkspace`, `moveWindowToMonitor`) or closing a launcher on an empty monitor keeps the focus on that monitor, with or without a window, whatever Mutter would have picked.
- A click or touch on an empty desktop (stage, wallpaper, desktop-type surface, gaps) focuses that monitor.
- **Spill algorithm** (`focusWindow*`):
  1. Find the best neighbour in the current workspace: tiling is tree-aware (walk up to the nearest SPLIT whose orientation matches, step to the sibling, descend towards the cross-axis position); floating uses the geometric score. If found, focus it.
  2. Edge reached: map the direction to the workspace axis (`horizontal`: Left previous, Right next; `vertical`: Top previous, Bottom next; `both`: Left/Top previous, Right/Bottom next). A direction with no spill returns without action.
  3. Target = index +/- 1; out of range wraps if `wrap_workspaces`, else no-op. `spill_skip_empty` skips empty workspaces. With wrap on and one workspace, spill is a no-op.
  4. Switch that monitor (animated) and focus an entry window: the leaf nearest the entering edge (tie: closest to the old window's cross-axis position); an empty target gives the no-window state.
  5. Never crosses monitors.
- Window drag across monitors reassigns the window to that monitor's active workspace (`window-entered-monitor`).

### Hiding and minimize bookkeeping

`LWin` tracks `expected_minimized`, `hidden_by_layout`, `user_minimized`; `notify::minimized` distinguishes our own changes from external ones. A window un-minimized externally (alt-tab, xdg-activation) pulls its monitor to its workspace. User-minimized windows leave the tiling tree and rejoin when restored.

### Workspace slide

Swipe and `workspaceNext/Previous` use a per-monitor clipped container with three panels holding `ClutterClone`s of the previous/current/next workspace; the real windows are switched when the animation ends. `workspace N` and focus spill slide too (one panel width toward the target; a spill focuses its entry window when the slide lands); a drag started during a slide continues from where it visually is. With animations off (`animations.enabled=false` or `MUTTER_DEBUG_DISABLE_ANIMATIONS=1`) every switch is instant. Details: [ANIMATION.md](ANIMATION.md).

### Watchdog

Map/unmanage, geometry changes and every arrange re-arm a 250 ms timer. When it fires with no animation or grab running, each window of a visible tiling workspace is compared with its tile, and the workspace is re-arranged if one is off (`layout_watch_check`, unit-tested). Maximized and fullscreen windows are ignored. A window counts as fine, or is left alone, when:

- it is at the tile's position with the tile's size limited to the client's declared minimum and maximum (up to 48 px smaller, for terminals that round to their cell grid);
- the last correction of the same tile left it exactly as it was (its answer, for clients such as mpv that keep their own shape);
- it has had `watchdog_retries` corrections in a row. Each window has its own count.

**Keeping a window's size.** When a window is placed and is still at another size (beyond the slack) 2 s later, that size is remembered for it, and tiles are sized to it from then on, so focus changes and re-arranges do not ask again. Declared minimum and maximum sizes count the same way. In a split, the other windows share what a limited one leaves, or give up what it needs; weights are unchanged. A scrolling column narrows or widens to what its windows take (never wider than the view). A window narrower than a column that others fill keeps its width inside it. If the minimums exceed the space, windows overlap rather than leave the screen.

A remembered size is dropped when the window shows it can do otherwise (grows past a remembered maximum or shrinks below a remembered minimum), or when it is resized with `resizeWindow*`. Nothing is kept across restarts.

## Known gaps

- Stacks / tabbed groups: [STACKS.md](STACKS.md).
- Scrolling workspace mode: [SCROLLING.md](SCROLLING.md); gaps against niri: [SCROLLING_NIRI.md](SCROLLING_NIRI.md).
- Interactive swap mode (only `swapWindow*` commands).
- Xwayland untested. **Deferred** (Phase 0 decision, [ROADMAP.md](ROADMAP.md)): to close it, run the `test-layout*.sh` scripts with an X11 client (`xterm`/`xeyes`) against a headless mutter with Xwayland, and check mapping, tiling, hiding by minimize, FLIP and the border. Expect risks in synchronous X11 resizes (FLIP flash) and initial placement.
- Dragging a tiled window snaps it back on the next arrange. Decision (Phase 0, [ROADMAP.md](ROADMAP.md)): intentional for now; use `moveWindow*`/`swapWindow*` or `toggleFloating` to rearrange. Re-inserting on drop is a possible later feature.
- Slide previews of workspaces changed while hidden can be stale; neighbour-workspace thumbnails are not exposed to clients.
- Designed but **not read by the code**: `dynamic_workspaces`, `new_window_monitor`, `monitors[]` (per-monitor `default`/`workspaces`), and per-workspace pinned names/layouts. New windows always go to the focused monitor.
- Virtual workspaces are not exposed to external clients as `ext-workspace-v1` by this layer; see [IPC.md](IPC.md) for what the IPC bridge offers.
- Workspace layout/tree is not persisted across restarts. **Deferred** (Phase 0 decision, [ROADMAP.md](ROADMAP.md)): the largest Phase 0 item. Open questions before building it: window identity across restarts (app id plus title matching is fragile; clients reconnect in arbitrary order), what to store (per-workspace mode, tree shape and weights, floating rects, never window contents), a versioned file under `$XDG_STATE_HOME/mutterland/`, and discarding stale state safely. A cheaper first step is persisting only per-workspace mode.
- X11 clients reading `_NET_NUMBER_OF_DESKTOPS` see a single desktop (Mutter stays at one workspace).

## Agent notes

- **Source comments cite old section numbers** (`layout-focus.h` "LAYOUT.md section 5", `layout-manager.h` "section 3-6", `layout-tree.h` "section 4.2"). They now map to: Focus model, Why virtual workspaces / Data model / Focus model, Tiling tree.
- **Rejected:** mapping `(monitor, ws)` to Mutter workspaces by index (`mon*N+ws`): Mutter switches all monitors at once, contradicting per-monitor switching.
- **Hiding spike (2026-12-14):** headless nested Mutter (`--headless --virtual-monitor`) with 4 `foot` clients, toggling `meta_window_minimize()/unminimize()` every few seconds. Minimized windows have `actor_visible=0, mapped=0, meta_window_is_hidden=1`; unminimize restores them, so no separate actor hiding is needed and the existing `minimize`/`map` hooks fire. Mutter never leaves focus on a hidden window (auto-picks another visible one), so hidden workspaces drop out of focus/input naturally. No criticals. Caveats handled or accepted: track hidden-by-layout separately from user-minimize; skip the minimize animation for layout-hide; after hiding, explicitly focus the target workspace's remembered window (Mutter's pick is arbitrary); minimized state is visible to foreign-toplevel/taskbar clients (acceptable, revisit with `ext-workspace`). Xwayland not exercised.
- **Prior art:** COSMIC (optional per-workspace tiling, tree of groups, stacks, `Super+Arrows` focus with workspace/display spill, swap mode). Deliberate differences: monitor focus is command-only; workspace wrap-around is an option. COSMIC per-workspace claims came from community reports, not specs. The retired out-of-tree Mutterland prototype had only a fixed master/stack tiler with no workspace/monitor model.
- **Pitfall:** Wayland geometry signals arrive after the client acks the configure; never guard `float_rect` recording by timing.
- **Fixed on the way:** `window-border.c` connected `size-changed` with a `notify::` handler signature (CRITICAL on every resize).
- **Open questions (unresolved):** expose virtual workspaces via `ext-workspace-v1` (per-monitor groups map to `ext_workspace_group`); persist per-workspace mode/tree.
- Config parsing lives in `layout-manager.c` (not `plugin-config.c`). Config sketch in the old design also listed gestures as `gestures[]`; the real shape is `gestures.swipes`.
