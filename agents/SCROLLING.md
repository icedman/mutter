# Scrolling workspaces

**Status:** v1 implemented and checked headless on one monitor (`agents/test-layout-scroll.sh`, `/layout/scroll/*` unit tests). Not checked: two monitors, hardware, HiDPI, Xwayland. No animated pan yet.

A third workspace mode, `scrolling`, next to `floating` and `tiling` (niri style). Windows are **columns** on a horizontal strip wider than the monitor. The view pans to keep the focused column visible. Set it with `layoutSet scrolling` or `layout.default: "scrolling"`. `layoutToggle` flips floating and tiling only; from scrolling it goes to floating.

## Model

- The tree is a root horizontal split whose children are columns. A column is one window, or a vertical split / stack of windows. Everything else (focus, rules, stacks, spill) uses the same tree as tiling.
- Each column has its own width, a share of the view (`col_frac`, 0.1 to 1). New columns get `layout.scroll_column_width` (default 0.5). A new window opens as a new column after the column it is opened from. It never fails for lack of room.
- The **view offset** is pure and unit-tested (`layout_scroll_offset`): keep the column in view with the least movement, or centre it. The offset is clamped to the strip.
- The view follows focus: a focus change to a column not fully in view pans to it.

## Hiding (why there is no smooth pan yet)

Mutter clamps windows back on-screen, so a mapped window cannot be parked off the monitor (spike result: a window placed past the right edge ended up at x=652 on a single monitor). A column that is not **fully** in view is therefore hidden (minimized) with its own flag `hidden_by_view`, next to `hidden_by_layout` (inactive workspace) and `hidden_by_stack` (inactive tab). The view offset snaps to column edges, so with two half-width columns on a 1280 px monitor exactly two are visible.

- An external unminimize of a view-hidden window (alt-tab, a client activating) pans the view to it.
- The watchdog and arrange skip off-view columns.
- The layout dump marks them `(off)`.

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
