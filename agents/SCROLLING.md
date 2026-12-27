# Scrolling workspaces

**Status:** v1 implemented and checked headless on one monitor (`agents/test-layout-scroll.sh`, `/layout/scroll/*` unit tests). Not checked: two monitors, hardware, HiDPI, Xwayland. No animated pan yet.

How niri behaves, and where we differ: [SCROLLING_NIRI.md](SCROLLING_NIRI.md).

A third workspace mode, `scrolling`, next to `floating` and `tiling` (niri style). Windows are **columns** on a horizontal strip wider than the monitor. The view pans to keep the focused column visible. Set it with `layoutSet scrolling` or `layout.default: "scrolling"`. `layoutToggle` flips floating and tiling only; from scrolling it goes to floating.

## Model

- The tree is a root horizontal split whose children are columns. A column is one window, or a vertical split / stack of windows. Everything else (focus, rules, stacks, spill) uses the same tree as tiling.
- Each column has its own width, a share of the view (`col_frac`, 0.1 to 1). New columns get `layout.scroll_column_width` (default 0.5). A new window opens as a new column after the column it is opened from. It never fails for lack of room.
- The **view offset** follows niri. The pure rule (`layout_scroll_offset`) keeps a fully visible column where it is, otherwise aligns whichever edge needs less movement, and left-aligns a column as wide as the view. It is not limited to the strip's ends, so empty space can show beside the first or last column.
- **The focused column does not move on its own.** The tree ties the view to the last window scrolled to: columns opening, closing or resizing to its left shift the view with it. Rearranging windows (move, swap, expel, stack) leaves the view where it is, then moves only as far as needed. Closing the tied column hands the view to the column that takes its place.
- The view follows focus: a focus change to a column not fully in view pans to it.

## Hiding (why there is no smooth pan yet)

Mutter clamps windows back on-screen, so a mapped window cannot be parked off the monitor (spike result: a window placed past the right edge ended up at x=652 on a single monitor). A column that is not **fully** in view is therefore hidden (minimized) with its own flag `hidden_by_view`, next to `hidden_by_layout` (inactive workspace) and `hidden_by_stack` (inactive tab). The view offset snaps to column edges, so with two half-width columns on a 1280 px monitor exactly two are visible.

- An external unminimize of a view-hidden window (alt-tab, a client activating) pans the view to it.
- The watchdog and arrange skip off-view columns.
- The layout dump marks them `(off)`.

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
| `setColumnWidth <0.1-1\|next>` | Set the width; `next` cycles 1/3, 1/2, 2/3, 1 |
| `centerColumn` | Centre the focused column |
| `consumeIntoColumn` | Pull the next column's window into this column |
| `expelFromColumn` | Push the focused window out into its own column |
| `moveColumnLeft/Right` | Swap the column with its neighbour |

All of them apply to scrolling workspaces only and return false otherwise.

## Config

`layout.scroll_column_width` (float, 0.5, 0.1 to 1, reloadable). `layout.default` accepts `"scrolling"` (not reloaded).

## Known gaps

- No animated pan, windows appear and disappear at the edges. Plan: clones clipped to the monitor, as the workspace slide does.
- No 3-finger horizontal pan gesture.
- Not exercised: two monitors, Xwayland, layer-shell exclusive zones.
- `setColumnWidth`, `consumeIntoColumn` and the other commands are covered by unit tests of the tree, not yet by a headless script.
