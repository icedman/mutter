# Layout system — design

> Design doc for the in-tree plugin (`src/compositor/plugins/`). Implemented in this tree; does not depend on Mutterland (see `agents/MUTTERLAND.md`, reference only, whose `layout.c` is a fixed master/stack tiler with no workspace/monitor model). Layer-shell surfaces (`agents/LAYER_SHELL.md`) are exclusive-zone inputs to this system, not managed by it.

## 1. Goals

- **Model:** monitors own workspaces; workspaces own windows.
- **Layout per workspace**, switchable at runtime: `tiling` ↔ `floating`.
- **Focus remembered per workspace.**
- **Directional focus** (`focusWindowLeft/Right/Top/Bottom`) that, when the focused window is already at the edge, **spills to the previous/next workspace** (optionally wrapping around).
- **Cross-monitor focus is never implicit**: only via explicit commands (key binding, gesture, D-Bus — all go through `meta_commands_dispatch`).
- Everything configurable in `~/.config/mutterland/config.json` (existing `plugin-config.c`), hot-reloadable.

## 2. What COSMIC does (research summary)

Sources: [System76 — tiling redesign](https://system76.com/blog/post/cosmic-de-tiling-redesign-and-libcosmic-rebasing), [window swapping mode](https://system76.com/blog/post/cosmic-september-new-window-swapping-mode), [LWN COSMIC review](https://lwn.net/Articles/1050268/), [Phoronix](https://mail.phoronix.com/news/System76-COSMIC-Better-Tiling). Official docs are thin; the per-workspace claims come from community/forum reports, so treat them as "likely", not spec.

Ideas worth borrowing:

| COSMIC idea | Our adoption |
|---|---|
| Tiling is **optional and per-workspace** (floating workspaces next to tiled ones) | `layout_mode` is a property of each workspace, toggled by command; default configurable per monitor |
| Auto-tile: new window is placed automatically; a new window opened while a **stack** is focused joins the stack | New window goes beside the focused node (splits it); focused stack ⇒ joins stack |
| **Tree of groups**: windows form groups (rows/columns), groups can be moved/rotated/resized/sent to other workspace or display as a unit | Layout is a binary-ish **split tree** (§4.2) with orientation flip per node |
| **Stacks** = tabbed windows in one tile | `stack` node type (phase 2) |
| No separate "adjust mode": `Super+Arrows` focus, `Shift+Super+Arrows` move; **if a workspace or display lies in that direction the window/focus moves there** | Same, but *focus* spills to workspaces only; monitors are explicit (user requirement) |
| `Super+X` swap mode: pick another tile, release to swap | `swapWindow*` commands now; interactive swap mode later |
| Floating setting doesn't follow a window to a tiled workspace (it gets tiled) | Float flag is per-window *but* only honoured while the workspace is in tiling mode; moving a window to a workspace uses that workspace's mode |

Deliberate differences from COSMIC: monitor focus is command-only; workspace wrap-around is an option.

## 3. Mutter constraint that shapes the design

`MetaWorkspace` is **global**, not per-monitor (`meta_workspace_manager_*`; with `workspaces-only-on-primary` secondary monitors are merely sticky). So "each monitor has its own workspaces" cannot be expressed with Mutter workspaces alone.

**Decision: the plugin owns a virtual workspace model** and Mutter is kept at a single workspace.

- Mutter workspace count is forced to 1 (`org.gnome.mutter dynamic-workspaces=false`, `num-workspaces=1` for this plugin; set via `MetaSettings`/prefs at start, restored on exit). All windows live on it.
- Virtual workspace *visibility* is controlled by the plugin: windows of inactive virtual workspaces are hidden (actor hidden + `meta_window_set_...` skip-focus equivalent — hide via the plugin's `minimize`/`map` hooks, which already exist; exact mechanism is spike #1 in §10) and removed from focus candidates.
- Existing `workspace*` commands (`commands.c`: `workspaceNext/Previous/workspace N`, currently `meta_workspace_activate`) are re-pointed to the virtual model. The touchpad swipe (`gestures.c`, `workspace-grab.h`) keeps animating but drives the virtual switch on the *focused monitor only*.

Rejected alternative: map `(monitor, ws)` to Mutter workspaces by index (`mon*N+ws`) and let Mutter switch them — it switches all monitors at once, which contradicts the requirement.

## 4. Data model

```
LayoutManager                     (one per plugin)
 ├─ GPtrArray<LayoutMonitor>      keyed by MetaLogicalMonitor index/connector
 │   ├─ active_ws                 index into workspaces
 │   ├─ GPtrArray<LayoutWorkspace>
 │   │   ├─ mode                  LAYOUT_TILING | LAYOUT_FLOATING
 │   │   ├─ tree                  LayoutNode* (tiling; NULL if empty)
 │   │   ├─ floating              GList<LayoutWindow>  (z-ordered, also used for float-flagged windows in tiling mode)
 │   │   ├─ focus                 LayoutWindow* (last focused on this ws)
 │   │   └─ params                gap, ratio defaults, orientation default
 │   └─ work_area                 MtkRectangle (monitor minus struts/exclusive zones)
 ├─ LayoutWindow table            MetaWindow* → { monitor, workspace, floating, float_rect, node }
 └─ focused_monitor
```

### 4.1 Ownership rules

- A window belongs to exactly one `(monitor, workspace)`. Initial placement: monitor under the pointer/focused monitor (config: `new_window_monitor: "focused" | "pointer" | "window"`), workspace = that monitor's active one. Rules may override (`rules[].workspace`, `.monitor`, `.floating`).
- Moving a window across monitors (command) removes it from its tree and inserts it into the destination's *active* workspace using that workspace's mode.
- Empty non-last workspaces are kept (static count, §6) unless `dynamic_workspaces` is on, in which case there is always exactly one trailing empty workspace per monitor.
- Eligible windows reuse the Mutterland predicate: `NORMAL`, no transient parent, not skip-taskbar. Dialogs/transients are always floating, centered on parent, never in the tree. Docks/layer-shell surfaces are excluded.

### 4.2 Tiling tree

```c
typedef enum { NODE_SPLIT, NODE_LEAF, NODE_STACK } LayoutNodeType;
struct LayoutNode {
  LayoutNodeType type;
  LayoutNode *parent;
  /* SPLIT */  LayoutOrientation orient;  /* HORIZONTAL | VERTICAL */
               GPtrArray *children;       /* ≥2 */
               double *weights;           /* normalised, sum = 1 */
  /* LEAF */   MetaWindow *window;
  /* STACK */  GPtrArray *tabs; int active;
};
```

Invariants: a SPLIT has ≥ 2 children (collapse otherwise); consecutive SPLITs of the same orientation are merged; weights always sum to 1 with a minimum child size (`min_ratio`, default 0.1).

Insertion (new window `W`, focused leaf `F`): replace `F` with a SPLIT `[F, W]` using orientation = `auto` (wide → horizontal, tall → vertical, by `F`'s rect, config `new_split: "auto"|"horizontal"|"vertical"`), or append to `F`'s parent if the orientation already matches. Focused STACK ⇒ add a tab.

Geometry pass (`layout_arrange(ws)`): recursive; each child gets `weight × parent_extent` minus `gap` between siblings and `outer_gap` at the work-area edge; leaf rects are applied with `meta_window_move_resize_frame` (client-side minimum sizes respected; if a leaf can't shrink to its slot the overflow is clamped and logged once).

Operations (all commands in §7): split-orientation flip of the parent, rotate group, move into neighbour group/stack, swap leaves, resize edge (adjust sibling weights), toggle stack.

### 4.3 Floating mode

- Windows keep `float_rect` (remembered on every user move/resize while floating).
- Switching a workspace tiling → floating: each leaf is restored to its `float_rect` (or, if none, its current tiled rect). Tree is **kept** so floating → tiling restores the previous arrangement (new windows opened meanwhile are inserted by the normal rule).
- Per-window override `toggleFloating` in a tiling workspace: removes the leaf from the tree (siblings reflow) and raises the window; toggling back reinserts next to the focused leaf.
- Directional focus in floating workspaces uses the same geometric search as today (`cmd_focus_direction`, centre-distance score) over that workspace's windows only.

### 4.4 Struts / work area

`work_area = monitor_rect − struts (config) − layer-shell exclusive zones`. Layer-shell exposes zone changes through a `layout_work_area_changed(monitor)` entry point; layout re-arranges that monitor. Do not use `meta_workspace_get_work_area_for_monitor` as the source of truth (Mutter workspace is the single one, but struts are still computed there — acceptable as a *fallback* when layer-shell/struts config is absent).

## 5. Focus model

- `LayoutWorkspace.focus` is updated on every `notify::focus-window`/`focus` signal for a window the manager owns.
- Activating a workspace focuses its `focus` (fallback: top of its MRU list, else the monitor itself becomes focused-without-window).
- `focused_monitor` follows the focused window; with no window it follows the last explicit monitor command or pointer entry (config `focus_follows_pointer_monitor`, default `false`).
- Focus is never moved to a window in a hidden workspace (they are not candidates).

### 5.1 Directional focus with workspace spill

`focusWindow{Left,Right,Top,Bottom}` → `layout_focus_direction(dir)`:

```
w = focused window; ws = its workspace; m = ws.monitor
1. candidate = best neighbour of w in ws along dir
      - tiling: tree-aware (walk up to the nearest SPLIT whose orientation matches dir,
        step to the sibling, descend towards w's cross-axis position)
      - floating: geometric score (current cmd_focus_direction)
   if candidate: focus it; return TRUE
2. edge reached. Map direction to workspace axis (config `workspace_axis`):
      "horizontal" (default): Left→previous, Right→next, Top/Bottom → no spill
      "vertical":             Top→previous, Bottom→next, Left/Right → no spill
      "both":                 Left/Top→previous, Right/Bottom→next
   if no spill for this dir: return FALSE
3. target index = ws.index ± 1
      if out of range:
          wrap_workspaces ? (index mod n) : return FALSE
4. switch monitor m to target (animated) and focus an *entry* window:
      entering from the left  (moving Right) → the left‑most leaf of target (tie: the one
                                                closest to the old window's cross-axis position)
      entering from the right (moving Left)  → the right‑most leaf; same for vertical
      if target workspace is empty → monitor-focused-no-window state
5. never crosses monitors
```

Notes:
- "Already at the edge" is evaluated in the **tree/geometry of the current workspace** (step 1 failing), so it works identically for tiling and floating.
- `wrap_workspaces` (config, default `false`; also settable at runtime via `setOption wrap_workspaces on|off`) applies to spill *and* `workspaceNext/Previous`. With wrap on and a single workspace, spill is a no-op.
- Spill skips empty workspaces when `spill_skip_empty` (default `false`) is set.
- Tab stacks: within a STACK, Left/Right cycles tabs only if the stack header orientation matches; otherwise normal rules.

### 5.2 Cross-monitor

Never triggered by step 1–5 above. Only by commands:

- `focusMonitor{Left,Right,Up,Down}` — geometric neighbour monitor via `MetaMonitorManager` logical-monitor layout; focuses that monitor's active workspace `focus` window.
- `focusMonitorNext/Previous` (cyclic, config order), `focusMonitor <connector|index>`.
- `moveWindowToMonitor{Left,Right,Up,Down,Next,Previous}` (+ optional `follow` arg).
- `moveWorkspaceToMonitor …` (phase 2: re-parent a whole workspace).
- Gestures: `gestures.c` currently maps 4-finger horizontal to workspace switch; add config `gestures[] {fingers, direction, command}` so e.g. 3-finger swipe can dispatch `focusMonitorRight`. Gestures are just a front-end that calls `meta_commands_dispatch`; they gain no layout logic.

## 6. Workspaces

- Per-monitor, static count by default (`workspaces: 4`), optionally `dynamic_workspaces`.
- Commands: `workspace N`, `workspaceNext`, `workspacePrevious` (honour `wrap_workspaces`), `moveWindowToWorkspace N|Next|Previous [follow]`, `workspaceBackAndForth`.
- Workspace switch animation: unchanged shape (grab/run/kill in `workspace-grab.h`/`gestures.c`), now scoped to one monitor's region.
- Config can pin names/layouts per workspace: `workspaces: [{monitor: "DP-1", name: "web", layout: "tiling"}, …]`.

## 7. Command surface (added to `commands.c`)

| Command | Behaviour |
|---|---|
| `focusWindow{Left,Right,Top,Bottom}` | §5.1 (spills across workspaces) |
| `swapWindow{Left,Right,Top,Bottom}` | swap leaves (tiling) / no-op (floating) |
| `moveWindow{Left,Right,Top,Bottom}` | tiling: move into neighbour group/past edge; floating: nudge by `step` |
| `resizeWindow{Left,Right,Top,Bottom} [px]` | adjust weights / floating rect |
| `layoutSet tiling\|floating`, `layoutToggle` | current workspace mode |
| `toggleFloating` | per-window |
| `toggleOrientation`, `rotateGroup`, `toggleStack` | tree ops |
| `workspace N`, `workspaceNext/Previous`, `moveWindowToWorkspace …` | §6 |
| `focusMonitor…`, `moveWindowToMonitor…` | §5.2 |
| `setOption <name> <value>` | `wrap_workspaces`, `gap`, `workspace_axis`, `new_split` |

D-Bus (if/when present) is a thin mirror of the same table.

## 8. Config sketch

```json
{
  "layout": {
    "default": "tiling",
    "gap": 8, "outer_gap": 8,
    "new_split": "auto",
    "min_ratio": 0.1,
    "workspaces": 4,
    "dynamic_workspaces": false,
    "wrap_workspaces": false,
    "workspace_axis": "horizontal",
    "spill_skip_empty": false,
    "new_window_monitor": "focused",
    "monitors": [ { "match": "DP-1", "default": "floating", "workspaces": 6 } ]
  },
  "rules": [ { "match": [{"app_id": "pavucontrol"}], "floating": true } ],
  "bindings": [
    { "keys": "<Super>Left",        "dispatch": "focusWindowLeft" },
    { "keys": "<Super><Shift>Left", "dispatch": "moveWindowLeft" },
    { "keys": "<Super><Ctrl>Right", "dispatch": "focusMonitorRight" },
    { "keys": "<Super>t",           "dispatch": "layoutToggle" }
  ]
}
```

Reload semantics: scalar options apply live; changing `workspaces` count re-flows windows from removed workspaces to the last remaining one.

## 9. Code layout (in-tree)

New files in `src/compositor/plugins/`, registered in `meson.build`, behind the existing option style:

- `layout-manager.{c,h}` — `LayoutManager`, monitor/workspace/window tables, signal wiring (`window-created/unmanaged`, `focus`, `monitors-changed`, `workareas-changed`). Public API is a handful of `layout_*` functions used by `default.c` hooks and `commands.c`.
- `layout-tree.{c,h}` — pure tree ops + geometry (no Mutter deps ⇒ unit-testable).
- `layout-focus.{c,h}` — §5 logic (pure functions over tree/rect lists).
- `layout-anim.{c,h}` — animation helper and `animations` config (see `agents/ANIMATION.md`).
- `commands.c` — thin wrappers (replace `cmd_focus_direction` internals).
- `plugin-config.c` — parse the `layout` section.

`default.c` only calls `layout_manager_on_map/destroy/…`; no layout logic in the plugin vfuncs.

## 10. Phasing and open spikes

1. **Spike #1 — hiding inactive virtual workspaces: DONE (2026-12-14), mechanism viable.** Headless nested Mutter (`--headless --virtual-monitor`) + 4 `foot` clients; toggling `meta_window_minimize()/unminimize()` from the plugin every few seconds:
   - minimized windows have `actor_visible=0, mapped=0, meta_window_is_hidden=1`; unminimize restores them (so no separate actor hiding is needed — the existing `minimize`/`map` plugin hooks already fire);
   - Mutter never leaves focus on a hidden window (it auto-picks another visible one), so hidden workspaces are naturally excluded from focus/input;
   - no criticals/warnings in the log.
   Caveats to handle in the implementation: (a) track "hidden by layout" separately from user-minimize (a user-minimized window must stay hidden on workspace switch-in); (b) skip the minimize/unminimize animation for layout-hide (flag in the plugin hooks); (c) after hiding, explicitly focus the target workspace's remembered window (Mutter's auto-pick is arbitrary); (d) minimized state is visible to foreign-toplevel/taskbar clients — acceptable, revisit with `ext-workspace`. Xwayland not exercised yet.
2. **Model + floating mode + workspace commands — DONE.** See §10.1.
3. **Tiling tree, `layoutSet`, `toggleFloating` — DONE.**
4. **Directional focus + workspace spill + wrap — DONE.**
5. **Monitor commands + gesture→command mapping — DONE.**
6. **swap/move/resize/orientation — DONE.** `rotateGroup` and moving a window into/out of groups are done (see below). `moveWorkspaceToMonitor` is done. Still open: stacks (deferred, designed in `agents/STACKS.md`), interactive swap mode.
9. **Animations — DONE** (all five phases of `agents/ANIMATION.md`).
7. **Window rules (`rules`) — DONE**, see §10.2.
8. Tests: `layout-tree`/`layout-focus` unit tests (`meson test -C build layout-tests`); headless scenario scripts `agents/test-layout*.sh` (see §10.3).

### 10.1 Implementation decisions (as built)

Everything is gated by `"layout": {"enabled": true}` (default off); with it off the plugin behaves as before.

- **Virtual workspaces, not Mutter workspaces.** Mutter workspaces are global and `meta_prefs_set_num_workspaces` writes GSettings, so it is not used. Managed windows are made **sticky** (so Mutter's own switching never hides them) and windows of inactive virtual workspaces are hidden with `meta_window_minimize()`. A per-window qdata flag makes `default.c` `minimize()` skip the animation. `is_eligible()` requires a normal, non-transient, non-skip-taskbar window that can be minimized.
- **Minimize bookkeeping.** `LWin` tracks `expected_minimized`, `hidden_by_layout`, `user_minimized`; `notify::minimized` distinguishes our own changes from external ones. A window un-minimized externally (alt-tab, xdg-activation) pulls its monitor to its workspace. User-minimized windows leave the tiling tree and rejoin when restored.
- **Tree membership is kept in every mode**; only *applying* the tree (moving windows) depends on the workspace being in tiling mode and active. Switching floating↔tiling is therefore "restore `float_rect`" / "arrange" with no reconcile step. Hidden workspaces are arranged lazily when switched to.
- **`float_rect` recording** (`position-changed`/`size-changed`) is guarded by *state* (window in the tree of a tiling workspace), not by timing, because Wayland geometry signals arrive after the client acks the configure. The rect is taken before the first insert on map. Moving a window to another monitor shifts the remembered rect by the monitor offset.
- **Insertion**: next to the most recently focused window of the workspace in the tree; orientation from `new_split` (`auto` splits the longer side). If the tree has no room (`min_size`) or the window cannot be resized, it floats (`LWin.floating`). Maximized windows are unmaximized when tiled; fullscreen ones are skipped.
- **Workspace slide** (swipe and `workspaceNext/Previous`): per-monitor clipped container with three panels holding `ClutterClone`s of the previous/current/next workspace (clones paint even for minimized actors); the real windows are switched when the animation ends. `workspace N` and focus spill slide too (one panel width toward the target; a spill focuses its entry window when the slide lands); a drag started during a slide continues from where it visually is. All of this is described in `agents/ANIMATION.md`; with animations off (`animations.enabled=false` or `MUTTER_DEBUG_DISABLE_ANIMATIONS=1`) every switch is instant.
- **Focus without a window**: landing on an empty workspace/monitor unsets input focus and remembers the monitor (`explicit_monitor`) until a window is focused; directional/monitor commands continue from there.
- **Window drag across monitors** reassigns the window to that monitor's active workspace (`window-entered-monitor`). Known limitation: dragging a *tiled* window snaps it back on the next arrange.
- **Animations** (`agents/ANIMATION.md`): tiled/float-restore geometry changes ease visually from the old rect (translation + scale, `lwin_apply_rect`); map/destroy are 150 ms fades with 0.9 scale; helper and config live in `layout-anim.{c,h}`.
- **Known gaps**: Xwayland untested; slide previews of workspaces changed while hidden can be stale; neighbour-workspace thumbnails are not exposed to clients.

Also fixed on the way: `window-border.c` connected `size-changed` with a `notify::` handler signature (CRITICAL on every resize).

**Watchdog.** Map/unmanage, geometry changes and every arrange re-arm a 250 ms
timer. When it fires with no animation or grab running, each visible tiling
workspace is compared with its tree (position exact; size may be up to 48 px
smaller, for terminals that round to their cell grid) and re-arranged if a
window is off. Maximized/fullscreen windows are ignored; after `watchdog_retries` (default 1, 0 disables,
max 10) corrections in a row it gives up until new activity. `G_MESSAGES_DEBUG=all`
logs each mismatch; the `debugMisplace` command knocks the focused window out
of place to test it.

### 10.2 Config keys (under `"layout"`)

`enabled` (false), `workspaces` (4, 1–32), `wrap_workspaces` (false), `default` (`floating`|`tiling`), `gap` (8), `outer_gap` (8), `min_size` (120), `watchdog_retries` (1), `min_ratio` (0.1), `new_split` (`auto`|`horizontal`|`vertical`), `workspace_axis` (`horizontal`|`vertical`|`both`), `spill_skip_empty` (false), `step` (40, px for floating nudge/resize). Top-level `animations`: `enabled` (true), `duration` (200 ms), `workspace_min` (100) / `workspace_max` (350) ms slide clamp. `gestures` also takes `fingers` (3–5, default 4, the workspace drag), `begin_distance`, `threshold`, `threshold_percent`, `flick_velocity` (2 px/ms). `setOption <name> <value>` changes `wrap_workspaces`, `spill_skip_empty`, `workspace_axis`, `new_split`, `gap`, `outer_gap`, `step` at runtime.
Gesture bindings: `"gestures": {"swipes": [{"fingers": 3, "direction": "left|right|up|down", "command": "focusMonitorRight"}]}` (direction = finger motion; same travel threshold as the workspace swipe; 4 fingers horizontal stays the workspace swipe).

Window rules (top-level `rules`, evaluated once when a window is first mapped; per field the first matching rule wins):
`"rules": [{"match": {"app_id": "pavucontrol", "title": "^Volume"}, "floating": true, "workspace": 3}]` — `match.app_id` is an exact match on the WM class / app id (or sandboxed app id), `match.title` a regex; at least one is required and both must match. Actions: `floating` (bool; keep out of the tiling tree) and `workspace` (1-based, on the window's monitor). Invalid entries log a warning and are skipped. Rules do not re-apply when a title changes later.

### 10.3 Commands implemented

`workspace N`, `workspaceNext/Previous`, `moveWindowToWorkspace N|next|previous [follow]`, `focusWindow{Left,Right,Top,Bottom}`, `focusMonitor{Left,Right,Up,Down,Next,Previous}`, `focusMonitor N`, `moveWindowToMonitor{…} [follow]` and `moveWindowToMonitor <spec> [follow]`, `swapWindow*`, `moveWindow*` (tiling: `layout_tree_move` — past a sibling (swap in a 2-child split; with 3+ siblings it groups with the neighbour in a perpendicular split, COSMIC-style: `A|B|C`, focus C, move left → `A|[B/C]`, and `toggleOrientation` then flips only that group), into a neighbouring group at the slot nearest its centre, or out of its group; at the edge → adjacent workspace; floating: nudge), `moveWorkspaceToMonitor <spec>` (swaps the two monitors' active workspaces, mode and tree travel along), `rotateGroup [reverse]` (cycles the children of the focused window's split; slot sizes stay), `resizeWindow* [px]`, `toggleOrientation`, `layoutSet tiling|floating`, `layoutToggle`, `toggleFloating`, `setOption`, `layoutDump`.
Debug: `slideBegin`, `slideUpdate <px>`, `slideEnd <-1|0|1> [velocity]` drive the interactive workspace slide without a touchpad; `MUTTER_LAYOUT_SCRIPT="delay_ms:command;…"` dispatches commands from inside the compositor. Headless scenarios: `agents/test-layout.sh` (workspaces), `-tiling`, `-focus`, `-monitors`, `-ops`; each prints the model dump (`tree=` s-expression and window rects) and any CRITICAL/WARNING.

## 11. Open questions

- Should virtual workspaces also be exposed to external clients (e.g. `ext-workspace-v1`) so panels/bars can show them? Natural follow-up; per-monitor groups map well to `ext_workspace_group`.
- Spill when the workspace axis is `both` and the window sits at a corner: which direction wins? (Proposal: whichever key was pressed; no ambiguity since only one direction is pressed.)
- Persist per-workspace layout/mode and tree across restarts?
- Keep `workspaces-only-on-primary` semantics for X11 clients that read `_NET_NUMBER_OF_DESKTOPS` (single desktop) — acceptable?
