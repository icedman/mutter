# Scrolling workspaces

**Status:** v1 implemented and checked headless on one monitor (`agents/test-layout-scroll.sh`, `/layout/scroll/*` unit tests). Not checked: two monitors, hardware, HiDPI, Xwayland. Keyboard pans are animated (checked from headless screenshots, not on hardware).

How niri behaves, and where we differ: [SCROLLING_NIRI.md](SCROLLING_NIRI.md).

A third workspace mode, `scrolling`, next to `floating` and `tiling` (niri style). Windows are **columns** on a horizontal strip wider than the monitor. The view pans to keep the focused column visible. Set it with `layoutSet scrolling` or `layout.default: "scrolling"`. `layoutToggle` flips floating and tiling only; from scrolling it goes to floating.

## Model

- The tree is a root horizontal split whose children are columns. A column is one window, or a vertical split / stack of windows. Everything else (focus, rules, stacks, spill) uses the same tree as tiling.
- Each column has its own width, a share of the view (`col_frac`, 0.1 to 1). New columns get `layout.scroll_column_width` (default 0.5). A new window opens as a new column after the column it is opened from. It never fails for lack of room.
- The **view offset** follows niri. The pure rule (`layout_scroll_offset`) keeps a fully visible column where it is, otherwise aligns whichever edge needs less movement, and left-aligns a column as wide as the view. It is not limited to the strip's ends, so empty space can show beside the first or last column.
- **The focused column does not move on its own.** The tree ties the view to the last window scrolled to: columns opening, closing or resizing to its left shift the view with it. Rearranging windows (move, swap, expel, stack) leaves the view where it is, then moves only as far as needed. Closing the tied column hands the view to the column that takes its place.
- The view follows focus: a focus change to a column not fully in view pans to it.
- **Closing the focused window** (niri). In a shared or tabbed column the focus stays in it. A window opened from another and closed before anything else was focused goes back to that one, with the view as it was. Otherwise the focus goes to the column that takes the closed one's place (the right neighbour, or the last). `layout_tree_close()` decides; the manager does it once the window has left (`closing_focus`), so that Mutter's own pick does not move the view.

## Hiding

Mutter clamps windows back on-screen, so a mapped window cannot be parked off the monitor (spike result: a window placed past the right edge ended up at x=652 on a single monitor). A column that is not **fully** in view is therefore hidden (minimized) with its own flag `hidden_by_view`, next to `hidden_by_layout` (inactive workspace) and `hidden_by_stack` (inactive tab). The view offset snaps to column edges, so with two half-width columns on a 1280 px monitor exactly two are visible.

A column that is only **partly** in view is minimized too, and drawn by a **peek**: a clone of the window, clipped to the part on the monitor, placed where the window is in the stack (`peeks_add()` in `layout-manager.c`). Peeks come and go with the tab bars.

- An external unminimize of a view-hidden window (alt-tab, a client activating) pans the view to it.
- The watchdog and arrange skip off-view columns.
- The layout dump marks them `(off)`.

## Animated pan

`layout-pan.c`. When an arrange scrolls a workspace, clones of the columns in view at any point of the move go from their old rects to the new ones, each inside its own monitor-sized clip right above its window (so floating windows keep their place in the stack), so columns leave the view as smoothly as they enter. The real windows are transparent meanwhile and are restored, minimized and moved underneath; nothing waits on the client. The pan ends once the real windows are in place (or after about 320 ms).

- A pan that is already running is retargeted from where its clones are. A column joining late trails its place as the others do, so the strip stays together.
- Only fully opaque windows join. A new window is transparent until its map effect, and recording that opacity would leave it invisible.
- A closing window leaves the pan at once, for its destroy effect.
- A workspace switch or slide, or leaving scrolling mode, ends the pan.

## Vertical workspaces

While any workspace of a monitor is scrolling, that monitor's workspaces are all stacked top to bottom (as in niri), whatever `layout.workspace_axis` says:

- Up and Down (`focusWindowTop/Bottom`, `moveWindowTop/Bottom`) go to the previous or next workspace once the column has no window further that way. Left and Right stay on the strip.
- The workspace slide runs vertically, and the touchpad workspace drag (`gestures.fingers`) follows vertical motion.
- Arriving from above or below, a scrolling workspace keeps its own focused window.

The choice is per monitor, so with mixed modes the tiling workspaces of that monitor are vertical too, and the way back is the way you came.

## Commands

| Command | Effect |
|---|---|
| `focusWindowLeft/Right`, `moveWindow*` | As tiling; moving focus across columns pans the view |
| `resizeWindowLeft/Right [px]` | Changes the column width (Right widens) |
| `setColumnWidth <0.1-1\|+d\|-d\|next\|previous>` | Set the width, or change it by `d`; `next`/`previous` cycle 1/3, 1/2, 2/3, 1 |
| `maximizeColumn` | Toggle the column to the full view and back to its own width. Setting or resizing the width also ends it |
| `expandColumn` | Widen the column into the room the other fully visible columns leave |
| `centerColumn` | Centre the focused column |
| `centerVisibleColumns` | Centre the fully visible columns as a group |
| `consumeOrExpelWindowLeft/Right` | niri's Mod+[ and Mod+]: a window alone in its column joins the bottom of the neighbour column; one sharing its column (split or tabs) leaves into its own column on that side |
| `consumeIntoColumn` | Pull the next column's window to the bottom of this column |
| `expelFromColumn` | Push the focused window out into its own column (niri takes the bottom window) |
| `focusColumnFirst/Last` | Focus the top window of the first or last column |
| `moveColumnLeft/Right` | Swap the column with its neighbour |
| `moveColumnToFirst/Last` | Move the column to the start or end of the strip |

A window joining a tabbed column becomes a tab (the active one with `consumeOrExpel*`; behind the focused tab with `consumeIntoColumn`). An expelled window gets the width of the column it left. A window does not join a column with no room for another tile (`layout.min_size`).

All of them apply to scrolling workspaces only and return false otherwise.

## Config

`layout.scroll_column_width` (float, 0.5, 0.1 to 1, reloadable). `layout.center_single_column` (bool, false, reloadable) centres a column that is alone on the strip (niri's `always-center-single-column`). `layout.default` accepts `"scrolling"` (not reloaded).

## Known gaps

- A partly visible column is a clone: it takes no input but a left click, which focuses it. It may not redraw, and is not shown during a workspace slide. The click has not been tried (no headless pointer).
- A minimized window's clone shows its last frame until the real window is back.
- Tab bars are hidden during a pan. A pan uses plain easing, never the spring.
- No pan during an interactive grab, a workspace slide, or just after a workspace switch.
- No 3-finger horizontal pan gesture.
- Not exercised: two monitors, Xwayland, layer-shell exclusive zones.
- `focusColumnFirst/Last` and the column commands are covered headless on one monitor; `centerColumn` and `moveColumnLeft/Right` only by unit tests.
- With animations on, `agents/test-layout-scroll.sh` would fail: its `workspacePrevious` follows `workspaceNext` too closely to take effect. It runs with them off.
- `toggleStack` on a window alone in its column folds all the columns into one tabbed column. On a tabbed column at least as wide as it is tall (wide or maximized), it splits the tabs into separate columns.
