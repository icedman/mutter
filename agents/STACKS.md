# Stacks (tabbed groups)

Design for tabbed groups in the tiling tree, so stacks can be added without re-deriving it.

**Status:** tree, manager, directional focus and a tab bar are implemented. Rule `"stack": "<id>"` and `layout.stack_new_windows` are implemented (a new tab needs no room, via `layout_tree_insert_tab`; test `agents/test-layout-stack-rules.sh`). Not yet: vertical header, tab bar styling from config colours, tab drag-reorder. Implementation differs from the node sketch in section 2: a stack is a **leaf node with a `tabs` array** (the active tab is the leaf's window), so splits, resize, neighbour, rotate and focus work unchanged.

Focus: `focusWindowLeft/Right` inside a stack walks the tabs; at either end it falls through to the neighbour search and workspace spill. Entering a stack from a neighbour lands on its active tab. Up/Down ignore tabs.

Tab bar: `layout-tabbar.c` builds one strip of `ClutterText` cells per stack (rebuilt on every arrange, parented in the window group just above the active tab). The stack's top `tab_height` px are reserved for it. Click selects, middle click closes. Hidden during workspace slides (the slide clones do not include bars). The watchdog and arrange share `stack_header_split`. The layout dump prints `bars=N`.

Commands: `toggleStack` (dissolve the focused stack, or fold the parent split's windows into one), `stackWindow{Left,Right,Top,Bottom}` (join the neighbour's tile as a tab), `unstackWindow`, `focusTab next|previous|N` (1-based), `moveTab left|right`. Hiding uses `LWin.hidden_by_stack` beside `hidden_by_layout` and `user_minimized`; `ws_sync_stacks` runs after every arrange (show first, hide last). External unminimize of an inactive tab activates it. Layout dump marks hidden tabs `(tab)` and the tree dump `(S a [b] c)`.

## Config keys (not yet implemented)

Implemented under `"layout"`: `stack_header` (`"horizontal"` default, or `"none"` for no bar; `"vertical"` is not supported and logs a message), `tab_height` (28, 16 to 100). `stack_new_windows` (default `false`) (`false`; when true, a new window joins the focused window's stack instead of splitting it). 

## Source files (to be touched)

`layout-tree.{c,h}`, `layout-manager.c`, `layout-focus.c`, `commands.c`, `tests/layout-tests.c`, later `window-border.c` for tab-bar styling.

## How to test (planned)

Unit tests in `tests/layout-tests.c` first; headless `agents/test-layout-stacks.sh` (written: creation, tab switch, workspace round trip, floating toggle, dissolve; alt-tab and closing the active tab are not yet covered) checking via `layoutDump` that exactly one tab per stack is visible after creation, workspace switch away and back, slide, mode toggle, alt-tab (external unminimize) and closing the active tab.

## 1. Goal

A **stack** is one tile of the tiling tree that holds several windows, of which one (the *active* tab) is visible and the others are hidden behind it — like COSMIC's stacking/tabbed groups. A stack takes part in the tree like a leaf: it has a weight, a rect, neighbours; its members all share that rect.

Non-goals for the first version: nested stacks, stacks in floating workspaces, drag-and-drop of tabs, a stack of splits.

## 2. Tree model (`layout-tree.c`, pure, unit-tested first)

Add a third node kind next to leaf and split:

```
Node { kind: LEAF | SPLIT | STACK; ... }
STACK: children = leaf nodes only (>= 2), active index, header orientation
```

Rules / invariants (extend `check_dump_invariants` in `tests/layout-tests.c`):

- A STACK has ≥ 2 leaf children; a stack that drops to 1 member **collapses** into a plain leaf; to 0 it is removed.
- A STACK is never nested in a STACK and never merged into a split (`merge_into_parent` must test `kind == SPLIT`). Every place that currently tests `is_split` must be reviewed (`node_free`, `normalize_node`, `descend`, `collect_windows`, dump, arrange, resize, neighbor).
- Weights: the stack node carries the weight; members do not use theirs.
- `active` is clamped when a member is removed; removing the active member activates the previous tab (or next if it was first).

New / changed API:

| Function | Behaviour |
|---|---|
| `layout_tree_stack (tree, window, other)` | Put `other` into the same stack as `window` (creating the stack if `window` is a plain leaf). Used by "move into stack". |
| `layout_tree_unstack (tree, window)` | Take `window` out of its stack and insert it next to the stack (orientation from `new_split`). A 1-member remainder collapses. |
| `layout_tree_toggle_stack (tree, window)` | If `window` is in a stack: dissolve the whole stack into a split of its members (orientation from the stack rect's long side). Otherwise: turn the parent split's children into one stack. |
| `layout_tree_stack_activate (tree, window)` | Make `window`'s tab active; returns TRUE if it changed. |
| `layout_tree_stack_cycle (tree, window, step)` | Next/previous tab, wrapping. Returns the newly active window. |
| `layout_tree_is_hidden (tree, window)` | TRUE for a non-active stack member. |
| `layout_tree_arrange` | Every member of a stack gets the stack's rect; the output `LayoutLeafRect` gets a `hidden` flag for inactive members. |
| `layout_tree_neighbor` / `entry_leaf` | A stack counts as one unit and resolves to its **active** member. |
| `layout_tree_move` | Moving a window into a neighbouring node that is a STACK adds it as a tab (and activates it) instead of splitting. |
| `layout_tree_dump` | `(H 1 (S 2 [3] 4))` — `S` is a stack, the active member is bracketed. |

Unit tests to write before touching the manager: dump shapes for stack/unstack/toggle/cycle; removal of the active/last/penultimate member; neighbour/entry resolution through a stack; `move` into a stack; and stack operations added to the randomized invariant test (weights sum to 1, no single-member stack, no nested stack, every leaf in the hash, exactly one active member per stack).

## 3. Manager integration (`layout-manager.c`)

### 3.1 A third hiding reason — the main trap

A window can currently be hidden because the user minimized it or because its virtual workspace is inactive. Inactive tabs are a third reason. Add `LWin.hidden_by_stack` and handle it everywhere a window's visibility is decided, otherwise tabs reappear on top of each other:

- `lwin_show` (workspace switch-in): today it unminimizes everything that is not user-minimized. It must leave `hidden_by_stack` windows minimized.
- `lwin_hide` / `lwin_show` bookkeeping (`expected_minimized`): hiding a tab uses the same `meta_window_minimize` + skip-animation path as workspace hiding, so `on_minimized_changed` keeps classifying our own changes correctly.
- `lwin_focusable` and `focus_workspace_window`: a hidden tab is not focusable; focusing it must go through *activate tab*, never a bare `meta_window_activate` (that would unminimize it).
- The slide-animation clone loop in `grab_begin`: clones paint even for minimized actors, so skip hidden tabs or the preview shows all tabs stacked.
- `on_minimized_changed`: an external unminimize of a hidden tab (alt-tab, xdg-activation) should make it the active tab of its stack (and hide the previous one) rather than being re-hidden.
- `record_float_rect`: already ignores minimized windows; keep it that way for hidden tabs.
- User-minimizing a window that is a tab: remove it from the stack like it is removed from the tree today.

### 3.2 Arrange

`arrange_workspace` applies the same rect to all stack members, then reconciles visibility: active member shown, others hidden (`hidden_by_stack`). Only the active member is moved/resized eagerly; hidden tabs get the rect when they become active (cheap, avoids configure storms on windows nobody sees). When the active tab changes, activate the new one and hide the old one in the same step, then focus the new tab.

### 3.3 Focus

- `focusWindow{Left,Right}` inside a stack whose header is horizontal cycles tabs; at either end it falls through to the normal neighbour search (then workspace spill). For a vertical header the same applies to Up/Down.
- Neighbour search from a stack member treats the stack as one tile.
- Entering a stack (from a neighbour or workspace spill) focuses its active tab.
- MRU list (`LWorkspace.windows`) already works per window; "insert next to the most recently focused window" must treat a stack member as the stack.

### 3.4 Commands

| Command | Behaviour |
|---|---|
| `toggleStack` | `layout_tree_toggle_stack` on the focused window. |
| `stackWindow{Left,Right,Top,Bottom}` | Merge the focused window into the neighbouring tile as a tab (creating the stack if needed). |
| `unstackWindow` | `layout_tree_unstack` for the focused window. |
| `focusTab next\|previous\|N` | Cycle / select a tab regardless of geometry (also usable from a gesture binding). |
| `moveTab left\|right` | Reorder the focused tab within its stack. |

`swapWindow*` / `moveWindow*` keep working on the stack as a unit when the focused window is a tab? Decision: **no** — they act on the focused window only (a tab is taken out of its stack when moved out), which matches `layout_tree_move` semantics above.

### 3.5 Interactions

- `toggleFloating` on a tab: removes it from the stack (stack collapses if needed) like any tree removal.
- Mode switch tiling → floating: tabs are shown again at their own `float_rect` (restore all, not only the active one); floating → tiling re-applies the stack. Tree membership is kept in every mode, as today.
- Moving a stack member to another workspace/monitor takes only that window.
- `moveWorkspaceToMonitor` moves the tree, so stacks travel with it. Hidden tabs are minimized, so `meta_window_move_to_monitor` on them must not unhide them.
- Rules (`rules`) are unaffected; a rule could later add `"stack": "<id>"` to put matching windows into a shared stack.

## 4. Tab bar UI (separate step)

Build stacks **without** a tab bar first: the dump shows `(S A1 [A2] A3)` and tabs are driven by commands only. The tab bar is a later, purely visual layer:

- A strip of titles drawn by the plugin above the stack's rect (a Clutter actor on the window group, below the active window's frame, above the desktop), one cell per tab, active cell highlighted, using the colours/fonts already used by `window-border.c`.
- The stack's rect must reserve header height (`tab_height`, default ~28 px) so the strip does not cover the active window: `arrange` gives members `rect` minus the header.
- Hit testing for clicks to select a tab; middle-click closes; drag reorder later.
- Open question: draw with Cairo/Pango into a `ClutterCanvas`, or reuse the border effect code. Decide when starting the UI step; it does not affect the tree or manager design.

## 5. Suggested implementation order

1. Tree: stack node, invariants, dump, unit tests (incl. randomized). No manager changes; everything stays green.
2. Manager: `hidden_by_stack`, arrange reconciliation, the visibility traps in section 3.1, `toggleStack`/`stackWindow*`/`unstackWindow`/`focusTab`. Headless test script `agents/test-layout-stacks.sh` that checks via `layoutDump` that exactly one tab per stack is visible after: creation, workspace switch away and back, slide, mode toggle, alt-tab (external unminimize) and closing the active tab.
3. Focus integration (section 3.3) and spill.
4. Tab bar UI (section 4).
5. Rule `"stack"` and `stack_new_windows`.

## Known gaps

Everything above is unimplemented. Non-goals for v1: nested stacks, stacks in floating workspaces, tab drag-and-drop, a stack of splits.

## Agent notes

- **Risk:** visibility is the whole difficulty. Three independent causes of "minimized" (user, inactive workspace, inactive tab) must stay consistent; add the headless check before building UI on top.
- Hidden tabs are minimized windows, so they show as minimized to taskbars/foreign-toplevel clients (same caveat as hidden workspaces, see [LAYOUT.md](LAYOUT.md) agent notes).
- Wayland clients get configures only for the active tab; a tab activated later must be resized before it is shown to avoid a flash at the old size (order: activate, arrange, unminimize).
- Decision: `swapWindow*`/`moveWindow*` act on the focused window only, not the whole stack (a tab leaves its stack when moved out).
- Open: tab bar via Cairo/Pango `ClutterCanvas` or reuse border effect code; decide when starting the UI step, it does not affect tree/manager design.
- Origin: deferred from the layout phase plan; modelled on COSMIC stacking groups.
