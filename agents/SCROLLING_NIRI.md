# niri's scrolling layout (reference)

How niri's scrolling layout behaves, written down so [SCROLLING.md](SCROLLING.md) can be brought in line with it. Read from a local niri checkout at `d6754e6c` (`src/layout/scrolling.rs`, `workspace.rs`, `niri-config`, `docs/wiki/`). Behaviour comes from reading code and docs, not from running niri. Line numbers are for that commit.

## 1. Principles

From `docs/wiki/Development:-Design-Principles.md`:

1. Opening a window never changes the size of existing windows.
2. **The focused window never moves on its own.** Windows opening, closing or resizing to its left do not shift it on screen.
3. Actions apply at once. Input goes to the final state without waiting for animations.
4. Fullscreen and maximized windows are ordinary columns: you can scroll away from them.
5. A window larger than the screen is aligned top-left.

## 2. Model

- A workspace has a **scrolling space** and a separate **floating space**.
- The scrolling space is a flat list of **columns** (no tree). A column is a non-empty list of **tiles** with one active tile.
- Exactly one column is active (`active_column_idx`).
- A column has: a `width` (`Proportion` or `Fixed` pixels), a preset index, `is_full_width`, pending maximized and fullscreen flags, and a display mode (`Normal` or `Tabbed`).
- A tile has a height: `Auto { weight }`, `Fixed` or `Preset`. At most one tile in a column is not `Auto`.

### The view offset is relative to the active column

```
column_x(i)  = sum of widths of columns before i + i * gaps
view_pos     = column_x(active) + view_offset
```

`view_offset` is stored relative to the active column, not as an absolute strip position. This is what gives principle 2: changes left of the active column move `column_x(active)`, and the view follows automatically. When the active column changes, the offset is first rebased by `old_col_x - new_col_x`, then animated to the new target.

`view_offset` is `Static`, `Animation` or `Gesture`. "Is it in view" decisions use the animation's **target**, not the current value.

## 3. Where the view goes (`scrolling.rs:580-713`, `5647`)

Fit (`compute_new_view_offset`), with view width `V`, column `x` and width `w`:

1. `w >= V`: left-align.
2. `padding = clamp((V - w) / 2, 0, gaps)`.
3. If `[x - padding, x + w + padding]` is already inside the view: do not move.
4. Otherwise align left or right, whichever needs less movement.

`V` is the **working area** (monitor minus layer-shell exclusive zones and struts). Maximized columns use the area without struts and no padding. Fullscreen columns use offset 0.

Centering: `center-focused-column` is one of

| Value | Behaviour |
|---|---|
| `never` (default) | fit, as above |
| `always` | centre the focused column (left-align if wider than the view) |
| `on-overflow` | centre only if the target and its neighbour on the side you came from do not fit together |

`always-center-single-column` (default off) centres a lone column.

Manual commands:

- `center-column`: centre the active column.
- `center-visible-columns`: centre the group of fully visible columns.

## 4. Sizes

### Width (`scrolling.rs:4579`, `5054`)

```
tile width = (working_width - gaps) * proportion - gaps
```

So two 0.5 columns, or four 0.25 columns, tile the view exactly.

- Defaults: `gaps` 16, `default-column-width` 0.5, `preset-column-widths` 1/3, 1/2, 2/3.
- `default-column-width {}` lets the window choose.
- The result is clamped to the **windows' min and max widths**. The strip uses the real width, so a client that cannot shrink makes its column wider instead of overlapping.
- When a window changes its own width, the neighbouring columns move with it (`update_window`, `1278`).

| Action (default bind) | Effect |
|---|---|
| `switch-preset-column-width` / `-back` (Mod+R, Mod+Shift+R) | next or previous preset. With no preset index yet, the first preset larger (smaller) than the current width. Wraps |
| `set-column-width "+10%"` (Mod+Equal, Mod+Minus) | percent or pixel, absolute or relative. Clears preset and full width |
| `maximize-column` (Mod+F) | toggle full width; the stored width returns on toggle off |
| `expand-column-to-available-width` (Mod+Ctrl+F) | grow the active column into the space left by the other fully visible columns |

### Height (`scrolling.rs:4605`, `5104`)

- `Auto` tiles share the remaining height by weight, respecting each window's minimum height.
- Resizing one tile's height first turns all tiles into `Auto` weights (keeping their apparent heights), then fixes that one.
- Proportional heights are stored as pixels, unlike widths.
- `preset-window-heights` (1/3, 1/2, 2/3), `set-window-height` (Mod+Shift+Equal/Minus), `reset-window-height` (Mod+Ctrl+R).

## 5. Adding and removing

### New windows (`add_column`, `999`; `workspace.rs:635`)

- A new column goes **right of the active column** and is activated. It is not activated if the active column is fullscreen.
- A dialog (window with a parent) floats, centred over its parent.
- If the insert is at or left of the active column, the columns on the far side animate, not the focused one.

### Removing (`remove_column_by_idx`, `1192`)

- Removing a column left of the active one: the active window stays where it is.
- Removing the active column: the column that slides into its index (the right neighbour, or the last one) becomes active.
- **Exception:** if the removed column was opened right after the previous one and focus never changed, focus returns to the previous column and **its old view offset is restored** (`activate_prev_column_on_removal`). Opening and closing a terminal leaves the view exactly as before.

## 6. Moving windows

| Action (default bind) | Effect |
|---|---|
| `focus-column-left/right` (Mod+H/L), `-first/-last` (Mod+Home/End) | change active column. No wrap |
| `focus-window-up/down` (Mod+K/J) | within the column; also switches tabs |
| `move-column-left/right` (Mod+Ctrl+H/L), `-to-first/-to-last` | reorder columns |
| `consume-or-expel-window-left/right` (Mod+[ / ]) | **the focused window** moves. Alone in its column: joins the bottom of the neighbour column. In a shared column: leaves into its own column on that side |
| `consume-window-into-column` (Mod+Comma) | first window of the column to the right joins the **bottom** of the active column |
| `expel-window-from-column` (Mod+Period) | the **bottom** window of the active column (not the focused one) becomes a column to the right |

An expelled window keeps the source column's width and full-width flag. Focus stays where it was unless the focused window moved.

## 7. Tabbed columns (`docs/wiki/Tabs.md`)

`toggle-column-tabbed-display` (Mod+W). Only the active tile is shown, all tiles have the same size, and a side indicator (clickable) shows the tabs. All other actions are unchanged. Unlike normal columns, a tabbed column can be fullscreen with several windows.

## 8. Fullscreen and maximize (`2930-2991`, `1278`)

- Making a window in a shared (non-tabbed) column fullscreen or maximized-to-edges first **expels it** into its own column.
- The view offset is saved and **restored** when it returns to normal (forgotten if focus moves to another column).
- `maximize-window-to-edges` (Mod+M) covers the working area with no gaps or borders. It is different from `maximize-column`.
- A fullscreen window covers the top layer only while it is focused and the view is still.

## 9. Mouse and touchpad

- **3-finger horizontal swipe:** pans the view 1:1 (1200 touchpad units = one view width). The direction (horizontal view, vertical workspace) is locked after 16 units.
- **Release (`view_offset_gesture_end`, `3268`):** project the stopping point from the velocity, pick the nearest **snap point** (column edges, column centre), and do not overshoot the first or last column unless released well past it. Then focus the furthest fully visible column in the swipe direction. The animation starts with the gesture velocity.
- **Mod + middle drag:** pan the view. **Mod + wheel:** bindable.
- **Interactive resize** (Mod + right drag, or window edges): resizing the left edge keeps the right edge still. With centring on, the delta is doubled. Double-click a side edge for full width, a top or bottom edge to reset height. The view pans into place when the drag ends.
- **Drag-and-drop edge scroll:** within 30 px of a screen edge, after 100 ms, up to 1500 px/s.
- **Interactive move:** dropping between columns makes a new column; dropping on a column stacks into it, with an insert hint.
- `focus-follows-mouse max-scroll-amount="0%"` stops hover focus from scrolling the view.

## 10. Animations (`niri-config/src/animations.rs`)

| Animation | Default |
|---|---|
| horizontal view movement | spring, damping 1.0, stiffness 800, epsilon 0.0001 |
| window movement | same spring |
| window resize | same spring |
| window open | 150 ms ease-out-expo |
| window close | 150 ms ease-out-quad |

Damping 1.0 means no overshoot. Retargeting starts from the current value. Every change (open, close, consume, expel, move, resize) animates each affected tile from where it visually was.

## 11. Gaps in our implementation

Compared with [SCROLLING.md](SCROLLING.md) and `layout-tree.c` / `layout-manager.c`. Items marked *(check)* were not verified.

### Behaviour (no compositor limits in the way)

| # | niri | Ours today | Work |
|---|---|---|---|
| 1 | Focused window never moves on its own | **Done:** the view is tied to the focused column (`anchor` in `layout-tree.c`) | |
| 2 | Close returns to the previous column and view after open-then-close; else right neighbour | Focus after close is left to the existing MRU/Mutter pick *(check)* | Track "opened from" and the old offset per workspace |
| 3 | Fit: padding, "least movement", wide columns left-aligned | **Done**, with `outer_gap` serving as the padding | Separate padding only matters if `outer_gap` differs from `gap` |
| 4 | Column width respects client min/max | Width comes from the fraction only | Clamp in `column_width()` and feed it client size hints |
| 5 | Presets 1/3, 1/2, 2/3; full width is a separate toggle | `setColumnWidth next` includes 1.0; no toggle | `maximizeColumn` with the stored width; make presets configurable |
| 6 | `consume-or-expel-window-left/right` acts on the focused window | Missing | Two new commands; the main way niri users build columns |
| 7 | `expel` takes the bottom window and keeps the width | Takes the focused window, default width | Copy the width; decide whether to keep our focused-window semantics |
| 8 | New column only activated if focus is not on a fullscreen window; inserted right of the active column | Inserted after the most recently focused window (same thing in normal use) | Fullscreen case *(check)* |
| 9 | Fullscreen/maximize expels from the column and restores the view after | Arrange skips fullscreen windows; no expel, no view restore *(check)* | Handle in the manager on state change |
| 10 | `center-focused-column`, `always-center-single-column` | Only `centerColumn` | Config keys, apply in scroll_to |
| 11 | `focus first/last`, `move column to first/last`, `expand to available width`, `center visible columns` | Missing | Small tree functions plus commands |
| 12 | Window heights: presets, set, reset, one fixed tile | Only weight resize | Lower priority |

### Visual (limited by Mutter)

| # | niri | Ours today | Possible approach |
|---|---|---|---|
| 13 | Partly visible columns are drawn, so neighbours "peek" | A column not fully in view is minimized, leaving empty space when widths do not add up | Mutter clamps windows on screen, so draw clipped `ClutterClone`s for partial and moving columns, as the workspace slide does |
| 14 | Columns leaving the view slide out | They vanish | Same clone strip |
| 15 | One spring moves the whole strip | Per-window ease; slide-in only for windows entering | Animate a single view offset over the clone strip |
| 16 | 3-finger swipe with momentum and snapping | No gesture | Needs 13-15 first; snapping logic can be a pure, unit-tested function |

### Suggested order

1. ~~View stability (1) and fit rules (3).~~ Done.
2. **Close behaviour (2), consume-or-expel (6, 7), width presets and maximize (5).**
3. **Client size hints (4), fullscreen handling (9), centring options (10).**
4. **Clone-based strip (13-15), then the swipe gesture (16).**

Our tree (root split whose children are columns) can express everything in this list; nothing here requires replacing it with a flat column list.
