# Roadmap

Where Mutterland goes next: what already exists, what is already planned, and what is proposed. Compositor comparison is kept at the end as reference.

**Status:** proposal. Nothing here is implemented unless the "Done" column says so. Statements about the current tree come from the feature documents linked below; re-check the document before building on one.

## Aims

1. **Add bling.** Rounded corners, shadows, blur, nicer motion. Mutterland should look as good as Hyprland or niri.
2. **Keep it stable.** It is a daily-driver session ([MUTTERLAND.md](MUTTERLAND.md)). Visual features must not be able to take the session down.
3. **Layout flexibility.** More than one way to arrange windows, chosen per workspace, without a second layout engine to maintain.

### Stability rules for every item below

- **Plugin first.** Keep work in `src/compositor/mutterland/`. A Mutter core change is allowed only as a small generic hook ([MUTTERLAND.md](MUTTERLAND.md) agent notes). Deep Clutter/Cogl changes make every upstream merge ([UPDATE_MUTTER.md](UPDATE_MUTTER.md)) and every `mutterland-gNN` branch ([VERSIONS.md](VERSIONS.md)) more expensive.
- **Off by default, one switch each.** A new visual or layout feature gets a config key that defaults to off until it has been used for a while. Turning it off must restore today's behaviour exactly.
- **State first, visuals second.** Follow the animation principle ([ANIMATION.md](ANIMATION.md)): layout state is applied at once, effects only change actor visuals and are discardable.
- **Pure logic is unit-tested.** Layout logic stays in GLib-only files with tests in `tests/layout-tests.c`; the manager only wires it up.
- **Every feature gets a headless test** (`agents/test-*.sh`) that checks end state, plus a manual visual checklist where the feature is visual. Do not claim "verified" without evidence.
- **Visual effects need a kill switch under load.** Effects that cost GPU time (blur, shadows) must be skippable per window and globally, and must degrade, not fail, when a shader does not compile.

## What exists and what is planned

| Area | Done | Planned or designed | Not planned yet |
|---|---|---|---|
| Layout | Tree tiling, floating, per-monitor virtual workspaces, directional focus and spill, swap/move/resize/rotate, rules (`floating`, `workspace`), watchdog ([LAYOUT.md](LAYOUT.md)) | Stacks / tabbed groups ([STACKS.md](STACKS.md)); interactive swap mode; designed-but-unread keys (`dynamic_workspaces`, `new_window_monitor`, per-monitor `monitors[]`; `workspaceBackAndForth` is done) | Scrolling column layout, other built-in layouts, per-workspace layout persistence |
| Animation | FLIP geometry, map/destroy, gesture-driven workspace slide with velocity ([ANIMATION.md](ANIMATION.md)) | Multi-panel slide for jumps over one workspace | Configurable curves, spring physics, per-effect switches |
| Decoration | Shader border with radius, focus colour, resize handles, drag strip ([XDG-DECORATION.md](XDG-DECORATION.md)) | Visual verification of what exists | Compositor drop shadow, gradient border, inactive dimming, window opacity |
| Blur | `ext-background-effect` blur for clients that ask ([DMS.md](DMS.md)) | | Compositor-side blur for chosen windows or layers |
| Config and IPC | JSON config, D-Bus, JSON socket, i3 socket, Wayland bridges, `ReloadConfig` only for wallpaper ([CONFIG.md](CONFIG.md), [IPC.md](IPC.md)) | `ext-workspace-v1` for virtual workspaces | Full config hot reload, richer rule criteria and actions |
| Session and shell | Layer-shell, session lock, idle, screencopy, portals, DMS ([DMS.md](DMS.md)) | Missing `wlr-output-power-management` for `dms dpms` | Screencast block-out rule, window overview |
| Input | Keybindings with variables, gestures | | Binding submaps (modes) |

## Phase 0: stabilise what exists

The best "bling" investment is making the current visuals trustworthy before stacking more on top. All of these are gaps the documents already name.

- **Visual verification** of the border (colour, radius, HiDPI, focus swap) and of FLIP, slide and map/destroy on a real touchpad and real output. Today the scripts check end states only ([ANIMATION.md](ANIMATION.md), [XDG-DECORATION.md](XDG-DECORATION.md)). Record results in those documents.
- **Border and animation interplay:** shadows and borders ride on the actor transform; confirm FLIP plus border looks right.
- **Tiled-window drag snaps back** on the next arrange ([LAYOUT.md](LAYOUT.md) known gaps). Decide: interactive move that re-inserts into the tree, or an explicit no-op with feedback.
- **Xwayland** is untested for layout and animation; run the layout scripts with an X11 client. *Deferred.*
- **Close the designed-but-unread config keys** or delete them from the docs, so documentation and code agree.
- **Persist** per-workspace mode and tree across restarts (open question in [LAYOUT.md](LAYOUT.md)). Useful beyond restarts: it enables crash recovery. *Deferred.*
- **`wlr-output-power-management`** so `dms dpms` works ([DMS.md](DMS.md)).
- **Config validation and reload:** extend `ReloadConfig` to bindings, layout options and rules, with all-or-nothing apply: parse into a new object, swap only if it is valid, otherwise keep the old values and report. A typo in the config must never leave a half-applied state.

### Phase 0 progress

Baseline (2026-12-18): `meson test layout-tests` and all `agents/test-*.sh` scripts exit 0. Expected warnings only: headless logind lookup, the deliberate bad regex and unknown command in the rules and IPC scripts.

| Item | State |
|---|---|
| Tiled-window drag | Decided: keep snap-back, documented in [LAYOUT.md](LAYOUT.md) |
| Designed-but-unread keys | `workspaceBackAndForth` implemented; `dynamic_workspaces`, `new_window_monitor`, `monitors[]` stay documented as not read |
| xdg-shell `configure_sent` warning in `test-layout-rules.sh` | Found. Flaky (2 of 5 runs), logged at teardown when the script kills the clients, with a window hidden on workspace 3. Stock `meta-wayland-xdg-shell.c:1050` check, not yet fixed or reproduced outside the test |
| `wlr-output-power-management` | Done ([DMS.md](DMS.md)): global DPMS mapping, `agents/test-output-power.sh`. Not yet tried with `dms dpms` on real hardware |
| Config reload | Done ([CONFIG.md](CONFIG.md#reloading)): layout options, rules, bindings, animations; all or nothing; `reloadConfig` command; `agents/test-config-reload.sh`. Gestures, border, window behavior and protocols still need a restart |
| Xwayland | **Deferred**, documented in [LAYOUT.md](LAYOUT.md) known gaps with the steps to close it |
| Tree persistence | **Deferred**, documented in [LAYOUT.md](LAYOUT.md) known gaps with the open questions |
| Visual verification | Border verified headless at scale 1 (`test-visual.sh`); HiDPI, motion and touchpad need hardware, see [VISUAL-CHECKS.md](VISUAL-CHECKS.md) |

## Phase 1: layout flexibility

Principle: **one tree engine, several arrangement policies**, chosen per workspace. Do not build separate engines. The tree, focus, spill, rules and hiding logic are the expensive, well-tested parts; new layouts reuse them.

### 1a. Stacks (done: tree, manager, focus, tab bar, rule, `stack_new_windows`; open: vertical header, styling, drag)

Implement [STACKS.md](STACKS.md) in its own order: tree node and unit tests, then manager and the three hiding reasons, then focus, then tab bar, then rules. Do this before anything else in this phase: the hiding machinery it needs (a third reason a window can be minimized) is also what a scrolling layout needs for off-screen columns.

### 1b. Scrolling (niri-style) workspace mode

**Status: v1 implemented** ([SCROLLING.md](SCROLLING.md)): columns, view offset, hidden off-view columns, column width, consume/expel, move column. Not done: animated pan, 3-finger pan gesture, two-monitor and hardware checks. The text below is the original plan.

Add a third workspace mode next to `tiling` and `floating`: **`scrolling`**. Windows are columns on a horizontal strip wider than the monitor; the view pans to keep the focused column visible. A column holds one or more windows stacked vertically, so a column is simply a vertical SPLIT (or a STACK once 1a lands) under a root horizontal split.

Why it fits the tree:

- The tree already represents "horizontal split of vertical splits". Scrolling is an **arrange policy**: leaf extents are not constrained to the work area, and a **view offset** is applied.
- Directional focus, move, swap, resize, rules and workspace spill work unchanged; spill triggers at the strip ends.
- Windows outside the view are hidden with the same mechanism as hidden workspaces (or kept mapped but off-screen; decide in a spike, see risks).

Needed:

| Piece | Notes |
|---|---|
| `layoutSet scrolling`, `layoutToggle` cycle | Existing mode commands |
| View offset in the workspace | Pure and unit-tested: given focus and widths, compute the offset ("centre focused column", "keep in view") |
| Column widths | Presets (1/3, 1/2, 2/3, 1) and a `columnWidth` command; config `scroll_column_width` |
| Commands | `focusColumn{Left,Right}`, `moveColumn{Left,Right}`, `consumeIntoColumn`, `expelFromColumn`, `centerColumn`, `setColumnWidth` |
| Animation | Offset change uses the existing slide/FLIP helpers; a short eased pan first, springs later (Phase 2) |
| Gesture | Horizontal 3-finger swipe pans the strip, reusing the workspace-grab velocity logic |

Risks to spike first: off-screen windows still receive frame callbacks or not (power, and Wayland clients behave differently when unmapped); Xwayland windows far off-screen; interaction with layer-shell exclusive zones; and the misplacement watchdog, which must understand that an off-screen rect is correct.

### 1c. Cheap extra built-in layouts

Each is a pure function from (window list, work area, ratios) to rects, applied as an arrange policy on the same tree. Candidates, in value order:

1. **Master and stack** (one main area, the rest stacked beside it, with `master_ratio`, `master_count`). The retired prototype had this, so it is also a regression.
2. **Dwindle** (alternating splits). The `new_split` option mostly gives this already; check before building.
3. **Monocle** (one window fills the work area, others hidden), which is a stack of everything and so comes from 1a.

Switching a workspace between policies keeps the tree, as tiling and floating already do ("tree membership is kept in every mode").

### 1d. Workspace features users expect

- **Scratchpad** (a hidden floating workspace per monitor, toggled by command). It reuses the hide mechanism and floating mode.
- **Dynamic workspaces** and **per-monitor defaults**: the keys are already designed ([LAYOUT.md](LAYOUT.md) known gaps).
- **Per-workspace pinned names and layouts**, as designed.
- **`ext-workspace-v1`** exposure, so DMS shows workspaces ([DMS.md](DMS.md) lists "no workspace widget data").
- **Richer rules.** Today: `app_id` exact and `title` regex, with actions `floating` and `workspace`. Add `app_id` regex, `monitor`, `size`, `position`, `opacity`, `stack`, `scratchpad`, `block_out_from_screencast`, and re-evaluation on title change as an opt-in.

### 1e. External layout hook (late, optional)

River's model, where an external program computes geometry, is possible but it is a large API to keep stable. Only consider it after 1a to 1c exist. The cheaper route to flexibility is a documented JSON command set over the existing socket ([IPC.md](IPC.md)), so scripts can already drive `layoutSet`, `setOption` and focus. Recommendation: do not build it unless a concrete user needs it.

## Phase 2: bling

All of it is off by default, plugin-side, and per-window switchable through rules.

### 2a. Window decoration

| Feature | Approach | Notes |
|---|---|---|
| **Drop shadow** | An effect or sibling actor on the window actor; configurable radius, offset, colour; separate focused/unfocused | [XDG-DECORATION.md](XDG-DECORATION.md) says there is no shadow today. Mutter's own shadow code exists for the stock desktop; check whether it is reusable before writing a shader |
| **Gradient and animated border** | Extend the border shader with two colours and an angle | Cheap; same effect |
| **Rounded corners everywhere** | The border already clips to a radius; make clipping also apply when the border is off | Common request; reuses the clip code |
| **Inactive dim and opacity** | `opacity` and `inactive_opacity` through a rule | A simple actor property |
| **Focus ring on stack tabs** | Style the tab bar ([STACKS.md](STACKS.md) section 4) with the same colours | Do after 1a |

Resolve first: the border overlay covers client edge pixels, so shadows from client-side decorated apps may double up with a compositor shadow ([XDG-DECORATION.md](XDG-DECORATION.md) known gaps). Provide per-rule `shadow: false`.

### 2b. Blur

Client-requested blur exists (`ext-background-effect`, `blur-effect.c`). Add **compositor-side blur** for windows chosen by rule and for layer-shell namespaces (for example a bar or launcher), reusing the same effect.

- Prefer a Dual-Kawase pass over the existing implementation if it is not already; check `blur-effect.c` for the current algorithm and cost.
- Budget: blur behind a moving or animating window re-renders the backdrop each frame. Provide `blur.enabled`, `passes`, `radius`, and a rule to skip, and disable blur automatically while a workspace slide runs.

### 2c. Motion

Today: one global duration, `OUT_QUAD`, fixed 150 ms map/destroy, and a velocity-aware slide.

- **Named curves.** A small table: `ease-out-quad`, `ease-out-cubic`, `ease-out-expo`, plus user cubic Bezier points, selectable per effect (`geometry`, `map`, `destroy`, `workspace`, `scroll`).
- **Springs: first version done** (`animations.spring`, geometry and map; see [ANIMATION.md](ANIMATION.md)). Remaining: feed release velocity into the spring for gestures, per-effect switches.
- **Springs for gesture-driven motion** (workspace slide and scrolling pan): critically damped spring, which turns release velocity into natural continuation instead of the current `3 * distance / velocity` formula. Do it in a pure, unit-tested helper (`layout-anim.c`), then use it only where the input is a gesture; keep eased curves elsewhere.
- **Per-effect switches** (listed as a gap in [ANIMATION.md](ANIMATION.md)).
- Effects: workspace-switch style options (slide, fade), window open styles (popin, slide).
- **FLIP text blur** while resizing is accepted today. Optional: crossfade to the new buffer when it arrives.

### 2d. Overview (stretch)

A zoomed-out view of the current workspace's windows (and, later, the whole workspace stack), built from `ClutterClone`s the way the slide is. Clicking or pressing a key focuses a window. Start with a read-only "window picker" for one workspace; drag-and-drop is a later step. DMS has overview widgets that currently get no data ([DMS.md](DMS.md)).

## Phase 3: privacy, gaming, input

- **Screencast block-out:** rule `block_out_from_screencast: true`. The window is painted black or hidden in `screencopy` and portal captures but visible on screen. This needs a hook in the capture paths: `screencopy.c` is plugin-side, portal casts go through Mutter's screencast code and may need a small generic core hook, so scope it first.
- **VRR, tearing, direct scanout:** Mutter already has some of these in its KMS layer. The work is policy and exposure: per-monitor VRR config, a `tearing` rule for games, fullscreen direct-scanout checks. Verify what Mutter supports at the current GNOME version first.
- **Binding submaps** (modal bindings, for resize mode and the like), in `keybindings.c`; needs the `mode` event in the i3 bridge too ([IPC.md](IPC.md) known gaps).
- **IPC polish:** geometry signal rate limit and `Idle` signal (designed, not built), layer-shell surfaces in `GetState`.

## Suggested order

1. **Phase 0** (stabilise), in particular visual verification and safe config reload.
2. **1a Stacks.** It is designed, it exercises the hiding machinery, and 1b and 2a depend on it.
3. **1b Scrolling mode** after a spike on off-screen windows.
4. **2a/2c** decoration and curves (small, visible, low risk), then **2b** blur.
5. **1c, 1d** extra layouts and workspace features as time allows.
6. **Phase 3** items by demand. **1e** and **2d** only when something concrete asks for them.

Each step ships on its own, behind its own config key, with its own document update ([MUTTERLAND.md](MUTTERLAND.md) docs convention) and its own headless test.

## Compositor comparison

A reference of what other compositors do well, kept so that proposals can be checked against prior art. This is a summary from general knowledge of those projects, not from their source; check the project's documentation before copying a behaviour.

### Hyprland (eye candy and gaming)

- **Animations and shaders:** configurable cubic Bezier curves for all transitions, Dual-Kawase background blur, drop shadows, rounded corners, animated gradient borders.
- **Tiling and workspaces:** built-in `dwindle` (Fibonacci) and `master` layouts, tab groups, floating windows, special workspaces (scratchpads).
- **Gaming and performance:** screen tearing (`immediate` presentation), explicit sync, per-monitor and per-window VRR, fullscreen direct scanout.
- **Extensibility:** C++ plugin system, live-reloading plaintext config, UNIX socket IPC (`hyprctl`), declarative window rules.

### River (minimalism and scriptability)

- **External layout generators:** no hardcoded layouts; exposes `river-layout-v3` so an external program computes window geometry.
- **Tag-based workspaces:** bitmask tags (1 to 32); a window can be on several tags and a monitor can show several tags.
- **Pure runtime IPC:** configured by an executable script calling `riverctl`; no built-in config parser.
- **Input discipline:** multi-seat support, strict pointer/keyboard focus separation, modal keybinding submaps.

### Niri (scrollable tiling and modern ergonomics)

- **Infinite horizontal strip:** windows open as columns on a strip per monitor, panning without shrinking existing windows.
- **Per-monitor dynamic workspaces:** an independent vertical stack of workspaces per display.
- **Overview:** zoomed-out view of the strip and workspace stack with drag-and-drop column management.
- **Privacy and physics:** `block-out-from: screencast` window flag, spring physics for 1:1 trackpad gestures, KDL config with hot reload and validation.

### COSMIC (already used as prior art here)

Per-workspace optional tiling, tree of groups, stacks, directional focus with workspace spill, swap mode. See [LAYOUT.md](LAYOUT.md) and [STACKS.md](STACKS.md).

### Where Mutterland stands

| Capability | Hyprland | River | Niri | Mutterland |
|---|---|---|---|---|
| Tree/dwindle tiling | yes | via generator | no (columns) | yes |
| Scrolling columns | plugin | via generator | yes | v1 (1b), no animated pan yet |
| Tabbed groups | yes | no | yes (tabbed columns) | designed (1a) |
| Scratchpad | yes | via tags | no | planned (1d) |
| Window rules | yes | partial | yes | basic (`floating`, `workspace`) |
| Config hot reload | yes | n/a | yes | wallpaper only |
| Socket IPC | yes | yes | yes | yes (D-Bus, JSON, i3) |
| Blur | yes | no | yes | client-requested only |
| Shadow, rounded corners | yes | no | yes | border radius only |
| Spring or curve animation | curves | no | springs | fixed ease |
| Overview | plugin | no | yes | no |
| Screencast block-out | partial | no | yes | no |
| Gestures | yes | no | yes | workspace swipe, swipe commands |
| VRR, tearing | yes | partial | VRR | Mutter default |
| Mature input/accessibility/HDR | partial | partial | partial | inherited from Mutter |

What Mutter gives for free and the others must build: DRM/KMS backends, libinput and tablet handling, AT-SPI accessibility, mature Xwayland, and HDR/colour management. That is the reason to stay on Mutter; the roadmap above is the cost of catching up on the compositor-shell side.

## Agent notes

- **Origin.** The first version of this comparison suggested three headline items (pluggable layout engine plus scrollable strip, native IPC plus rules, spring physics plus shader pipeline in Clutter/Cogl). Checking the tree showed the IPC and basic rules already exist, so they became "extend" items, and the Clutter/Cogl work was narrowed to plugin-side effects to protect upstream merges.
- **Why one tree, many policies.** Scrolling, master/stack and monocle are arrangement policies over the same tree, not new engines. Keep the focus, spill, rules and hiding code single-sourced.
- **Why stacks first.** Both stacks and scrolling add a new reason for a window to be hidden. Solving it once, with the headless check from [STACKS.md](STACKS.md), de-risks the scrolling work.
- **Unverified here.** Dual-Kawase vs the current blur algorithm, Mutter's reusable shadow code, Mutter's VRR and direct-scanout status at the current GNOME version, and whether off-screen Wayland windows keep receiving frame callbacks. Each is a spike to run before committing to the item.
- **Comparison facts** are from general knowledge of the other projects and may be out of date.
- **Update this file** when an item ships: move it to "Done" in the table, and put the detail in the feature's own document.
