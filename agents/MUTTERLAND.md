# Mutterland — feature inventory and modular-integration plan

> **Reference only.** Mutterland is not being integrated into this tree. This document is an inventory of ideas to borrow (feature list, config shape, modularity pattern); new Mutter work (e.g. `agents/XDG-DECORATION.md`, `agents/LAYER_SHELL.md`) is implemented in-tree and does not depend on it. Mutterland's layer-shell proxy (`layershell.c`) is explicitly disregarded.

Source: `/home/iceman/Developer/gnome/mutterland` (separate repo, branch state as of 2026-12-14; `layershell.c` and several other files have uncommitted edits).

Mutterland is an out-of-tree **Mutter plugin** (`libmutterland.so`, a `shared_module`) that turns Mutter into a keyboard-driven tiling compositor (scrollable-tiling / dwl-style). It is loaded with `mutter --wayland --mutter-plugin <path>/libmutterland.so` (see `mutter-kitty.sh`, `mutterland.desktop`). It is built against installed `libmutter-18` (`meson.build`: `mutter_api_version = '18'`), not against this tree.

Goal of this document: (1) enumerate what exists, (2) describe how it is wired, (3) define how to make each feature compile-time optional and how to integrate it with this Mutter tree.

---

## 1. Architecture today

`plugin.c` defines `MetaDefaultPlugin` (a `MetaPlugin` subclass via `META_PLUGIN_DECLARE_WITH_CODE`). It overrides `start`, `map`, `minimize`, `destroy`, `switch_workspace`, `kill_switch_workspace`, `keybinding_filter`, `xevent_filter`.

Each feature is a C file pair exposing `<name>_init(void *plugin)` / `<name>_cleanup(void)` and keeping its own file-static `MetaPlugin *mutterland`. `plugin.h` includes **every** feature header unconditionally, and `start()` calls every `*_init` unconditionally, in this order:

```
settings_init → animator_init → commands_init → effects_init → gestures_init
→ keybindings_init → layout_init → dbus_init   (layershell_init, xdgdecoration_init: commented out)
```
then `load_struts()`, `load_keybindings()`, `load_autostart()`, idle watch.

Shared state lives in `MetaDefaultPluginPrivate` (`window_list`, `gap`, `idle_seconds`, `background_image`, workspace-switch timelines/actors) and per-window `WindowPrivate` (qdata on the `MetaWindowActor`: `floating`, `anchored`, `anchor`, `noBorder`, map/minimize/destroy timelines, `border_effect`). Features reach into these directly — this is the main coupling to untangle (§4).

`meson.build` lists all sources in one `shared_module`; no options, no `config.h`.

## 2. Feature inventory (current behavior)

| Feature | Files | What it does now | Hard deps on other features |
|---|---|---|---|
| **Core plugin** | `plugin.c/.h` | Lifecycle, background group (random-colour per-monitor `MetaBackgroundActor`, rebuilt on `monitors-changed`), 150 ms `update` tick, idle watch (`idle_seconds`, default 300 s) that fires the `idle` event, window list maintenance on map/destroy, loads xkb keymap on Wayland. `minimize` is a no-op completion. | all (orchestrator) |
| **Tiling layout** | `layout.c/.h` | `layout_workspace()` re-tiles the active workspace on map/destroy/workspace-switch: 1 window = full work area; ≥2 = master on left (work-area width × 0.6) + stack on right split evenly. Honors `gap`. Skips floating/anchored/non-top-level windows; raises floating ones. Anchored windows (top/bottom) are positioned as bars. `is_window_top_level()` = NORMAL, no transient parent, not skip-taskbar. `layout_set_struts/clear_struts` set Mutter builtin struts per workspace. `LayoutMode` enum (`TILING/FLOATING/MONOCLE`) exists but `layout_set_mode()` is a stub. Contains heavy debug `g_print` (incl. per-window JSON every pass). | settings (`apply_window_rules`), utils (JSON), plugin priv |
| **Keybindings** | `keybindings.c/.h` | Config-driven accelerators: `meta_display_grab_accelerator` + `accelerator-activated` → looks up the action string → `commands_dispatch`. Overrides Mutter's `toggle-tiled-left/right`, `maximize`, `unmaximize` bindings to focus-left/right/top/bottom. "Custom keys" table for media keys (matched by name, e.g. `audioMute`) and an events table (`idle`). A low-level `captured-event` key handler (media/brightness keys, mostly `g_print`) exists but is **not connected** (commented out). `keybinding_filter` in `plugin.c` only logs. | commands, settings, utils |
| **Commands** | `commands.c/.h`, `wiki/commands.md` | Command dispatcher. Names: `focusWindow{Left,Right,Top,Bottom}`, `swapWindow{Left,Right,Top,Bottom}`, and `exec <cmd…>` (spawns a process). Geometric neighbour search for focus/swap. `get_windows()` returns JSON of top-level windows. `wiki/commands.md` is a **wishlist** (niri `Action` enum), not what is implemented. | layout (`is_window_top_level`), utils |
| **Gestures** | `gestures.c/.h` | Touchpad gestures via stage `captured-event::touchpad`. 4-finger horizontal swipe drags the workspace-switch animation (`grab_switch_animation`), and on end activates previous/next workspace or snaps back (threshold = max(100 px, 10 % screen width) incl. velocity term). 3-finger enum exists, unused. `gestures_spawn/autostart` declared, not defined. | animator |
| **Animator** | `animator.c/.h` | Window map animation; workspace-switch animation with interactive grab/run/kill (`prepare/grab/run_switch_animation`, `kill_switch_animations`); honors `MUTTER_DEBUG_DISABLE_ANIMATIONS=1`. `animate_destroy` declared, not wired. | plugin priv (timelines) |
| **Effects** | `effects.c/.h`, `shader.glsl` | `ClutterBorderEffect` — a GLSL (Cogl snippet, `xxd`-embedded as `shader.h`) window border applied to top-level windows on map; honors `noBorder` rule; `effects_queue_redraw_window_border`. | settings rules (`noBorder`), generated shader |
| **Settings / rules** | `settings.c/.h` | JSON config `~/.config/mutterland/config.json`, watched with `GFileMonitor` (hot reload of scalars only). Keys: `background`, `idle_seconds`, `gap`, `vars` (`$VAR` substitution into `keys`/`dispatch`/`exec`), `bindings[] {keys\|event, dispatch}`, `autostart[] {exec}`, `struts[] {anchor,x,y,width,height}`, `rules[] {match:[{title\|app_id\|class\|description}] , floating, noBorder, anchor}` (`^` prefix = substring match). A rule with `anchor` rewrites the window's type to `META_WINDOW_DOCK` by poking a **private copy of the `MetaWindow` struct layout** (`_MetaWindow`) — fragile across Mutter versions. `background` is stored but not applied. | layout, keybindings, commands, plugin priv |
| **D-Bus** | `dbus.c/.h` | Session bus name `com.dwl.DBus`, path `/com/dwl/DBus`, interface `com.dwl.DBus.Interface`. Methods: `FocusWindow, MoveWindow, ResizeWindow, MoveWindowToWorkspace, SwitchWorkspace, CloseWindow, QuitApp, GetWindows` (window id strings in/out). Properties: `Message` (rw), `Count`, `WorkspacesCount`. Signals: `WindowFocused, WindowOpened, WindowClosed` (`dbus_emit_client_signal`, called from `plugin.c`). | utils (JSON), plugin priv |
| **Layer-shell (client-proxy PoC)** | `layershell.c/.h`, `layershell_.c` | *Disregarded.* Proxy-`xdg_toplevel` experiment; superseded by this tree's native `src/compositor/plugins/layer-shell.c`. | — |
| **xdg-decoration** | `xdgdecoration.c/.h` | Server-side `zxdg_decoration_manager_v1` (force SSD/CSD policy). Disabled in both `plugin.c` and `meson.build`. | — |
| **Utils** | `utils.c/.h` | `get_window_json`, `gstring_append_window_json`, `split_string` (whitespace tokeniser). `utils.c` is listed **twice** in `meson.build` sources. | — |

### Known issues worth fixing while modularizing

- `plugin.c` calls `dbus_emit_client_signal`, `effects_add_window_border`, `layout_workspace` etc. unconditionally from `map/destroy`.
- `keybindings.c`: `emit_event()` has no return on the not-found path (UB); `on_accelerator_override` casts `user_data` through `int` (64-bit truncation warning); `keybindings_cleanup` uses `g_free` on `GHashTable`s.
- `layout.c`: unconditional `g_print` of window JSON every layout pass; `ww` hard-coded as `1.8/3`.
- `settings.c`: `apply_window_rules` is called from `layout_workspace` for every window on every pass (re-parses rules each time); `strstr(...) >= title` is not a valid "found" test (should be `!= NULL`); `json_object_get_*_member` on missing members (e.g. `bindings`, `vars`) can warn/crash when absent.

---

## 3. Goal: compile-time modularity

Every feature above must be switchable at build time such that a disabled feature contributes **no source, no dependency, no symbol, and no call site**. Requirements:

1. Per-feature Meson option; sane dependency graph (enabling `gestures` implies `animator`, etc., enforced in `meson.build`).
2. No `#ifdef` soup in `plugin.c`: use a feature registry so the orchestrator is unaware of which features exist.
3. Cross-feature calls go through small hook points (events), not direct calls to another feature's functions.
4. Defaults: everything on except experimental features (`layershell-proxy`, `xdg-decoration`).

### 3.1 Meson options (`meson_options.txt`)

```meson
option('tiling',        type: 'feature', value: 'enabled',  description: 'Auto-tiling layout engine')
option('keybindings',   type: 'feature', value: 'enabled',  description: 'Config-driven accelerators + events')
option('commands',      type: 'feature', value: 'enabled',  description: 'Command dispatcher (focus/swap/exec)')
option('gestures',      type: 'feature', value: 'enabled',  description: 'Touchpad workspace-swipe')
option('animations',    type: 'feature', value: 'enabled',  description: 'Map + workspace-switch animations')
option('effects',       type: 'feature', value: 'enabled',  description: 'Window border shader')
option('dbus',          type: 'feature', value: 'enabled',  description: 'com.dwl.DBus control interface')
option('config',        type: 'feature', value: 'enabled',  description: 'JSON config, rules, autostart, struts')
option('xdg-decoration',type: 'feature', value: 'disabled', description: 'xdg-decoration server policy')
```
Use `feature` options so `auto`/`enabled`/`disabled` semantics and `required:` checks work. Resolve once at the top of `meson.build`:

```meson
features = {
  'tiling':      get_option('tiling').enabled(),
  'keybindings': get_option('keybindings').enabled(),
  ...
}
conf = configuration_data()
foreach name, on : features
  conf.set10('MUTTERLAND_HAS_' + name.underscorify().to_upper(), on)
endforeach
configure_file(output: 'mutterland-config.h', configuration: conf)
```

Dependency rules (fail at configure time, `error()` with a clear message):

| Feature | Requires |
|---|---|
| gestures | animations |
| keybindings | commands |
| commands | (tiling only for neighbour geometry — degrade to `exec` only when tiling off) |
| config rules (`floating/anchor`) | tiling (otherwise rules parse but are ignored) |
| effects | config optional (`noBorder` rule ignored without it) |

### 3.2 Per-feature source sets

Replace the single flat `sources:` list with per-feature lists appended conditionally; dependencies likewise:

```meson
sources = files('plugin.c', 'feature.c', 'utils.c')   # core: always
deps    = [glib_dep, mutter_dep, clutter_dep]

if features['tiling']
  sources += files('layout.c')
endif
if features['effects']
  sources += files('effects.c') + generated_shader   # xxd only runs when enabled
endif
if features['config']
  sources += files('settings.c')
  deps += json_glib_dep
endif
# wayland_scanner / xxd found only inside the branches that need them
```

`json-glib` and `wayland-*` must become conditional; today they are hard dependencies even though only `settings.c` / the layer-shell PoC use them.

### 3.3 Feature registry (removes `#ifdef`s from `plugin.c`)

Add `feature.h`:

```c
typedef struct {
  const char *name;
  int  (*init)(MetaPlugin *plugin);
  void (*cleanup)(void);
  /* optional hooks — NULL if unused */
  void (*window_mapped)(MetaWindow *w);     /* after rules applied */
  void (*window_destroyed)(MetaWindow *w);
  void (*layout_changed)(MetaDisplay *d);   /* request relayout */
  void (*config_reloaded)(void);
  void (*idle)(void);
} MutterlandFeature;

#define MUTTERLAND_FEATURE(sym) const MutterlandFeature sym
void feature_register_all(void);          /* defined once, see below */
void feature_foreach_window_mapped(MetaWindow *w);  /* etc. */
```

Each feature file exports exactly one descriptor, guarded by its own `#if MUTTERLAND_HAS_X` or (preferably) by simply not being compiled:

```c
/* layout.c */
const MutterlandFeature feature_tiling = {
  .name = "tiling", .init = layout_init, .cleanup = layout_cleanup,
  .window_mapped = layout_on_window_mapped, .window_destroyed = layout_on_window_destroyed,
};
```

`features.c.in` (via `configure_file`) or a Meson-generated array lists only the enabled descriptors in dependency order:

```meson
active = []                      # filled alongside sources, in init order
...
feature_list = configure_file(input: 'features.c.in', ...)  # or a custom_target emitting the table
```
`plugin.c::start()` then becomes `for each feature: init()`, and `map/destroy/idle` iterate hooks. Order: config → animations → commands → effects → gestures → keybindings → tiling → dbus → layer-shell/xdg-decoration (config reload must run `load_*` of enabled features via `config_reloaded`).

Behavioural contract: a feature **must not** call into another feature's header. Allowed shared surface = `plugin.h` core types + `utils.h` + hook table.

### 3.4 Decoupling work needed before the switch is real

1. **Split `WindowPrivate`**: keep only generic fields in core; move `floating/anchored/anchor` to tiling, `noBorder/border_effect` to effects, timelines to animator, each accessed via their own qdata key (`tiling_window_data()`, …). Removes the config → plugin-priv coupling.
2. **Rules engine returns data, not side effects**: `settings.c` exposes `config_match_rules(window, MutterlandRuleResult *out)`; tiling/effects consume `out`. Without `config`, a stub header-only inline returns defaults. (Replace the `_MetaWindow` struct hack with a supported mechanism — e.g. a DOCK request via core API/this tree's external-shell role, or keep the hack in a single `compat-window-type.c` under the tiling feature.)
3. **Hook out `plugin.c`**: replace direct calls (`dbus_emit_client_signal`, `effects_add_window_border`, `layout_workspace`, `animate_map`) with registry dispatch. Without `animations`, `map` must still call `meta_plugin_map_completed` (and `destroy`, `switch_workspace` the corresponding `*_completed`) — the core provides this fallback.
4. **Per-feature private state** instead of `MetaDefaultPluginPrivate` fields (`gap` → tiling, `idle_seconds` → core/config, workspace-switch actors → animator).
5. Fix the issues in §2 that would otherwise get copied into every stub.

Static-stub alternative (smaller diff): keep direct calls but provide header-inline no-op stubs under `#if !MUTTERLAND_HAS_X`. Acceptable as an intermediate step; the registry is the target.

### 3.5 CI / verification

- Meson test matrix: all-on, all-off (core only: plugin must still map/unmap windows and complete effects), and each feature enabled alone — each must `meson compile` with `-Dwerror=true` and no unused-symbol warnings.
- `nm -D libmutterland.so | grep -c <symbols>` smoke checks that disabled features are absent.
- Run `mutter --wayland --mutter-plugin …` nested (`agents/test-run.sh`) for the all-on and core-only builds and spawn a client.

---

## 4. Integrating Mutterland with this Mutter tree

Two deployment options; pick one per build:

**A. Out-of-tree (current, recommended).** Mutterland stays a separate repo, links against installed/uninstalled `libmutter-18`. Point `PKG_CONFIG_PATH` at the build tree's `meson-uninstalled/` (or install to a prefix) so it builds against *this* branch (this tree is a 50.x-era base, the repo still pins API `18` and `version '47.3'` — verify `mutter_api_version`, `glib_req`, and that `META_PLUGIN_DECLARE_WITH_CODE`/`meta_plugin_get_display` etc. still match). Launch: `mutter --wayland --mutter-plugin /path/libmutterland.so`. Note `agents/test-run.sh` gives the nested-devkit recipe to try it safely next to a running gnome-shell.

**B. In-tree subproject.** Copy/subtree mutterland as `src/compositor/plugins/mutterland/` (or a meson `subproject()`), built as a second `shared_module` next to `default` (see `src/compositor/plugins/meson.build`, which installs to `pkglibdir / 'plugins'`). Expose the same Meson options through `meson_options.txt` of Mutter prefixed `mutterland_*` and add `-Dmutterland=false` default so stock builds are unaffected. Mutterland must use only installed-style headers (`meta/...`); anything private (e.g. `_MetaWindow` layout poke) must go away first.

In both options **do not** replace `default.c`; Mutterland is a *selectable* plugin (`--mutter-plugin`), which is the isolation boundary.

## 5. Layer-shell

Out of scope here: this tree's native implementation (`src/compositor/plugins/layer-shell.c`, `agents/LAYER_SHELL.md`) is the only one; Mutterland's proxy approach is disregarded. For xdg-decoration see `agents/XDG-DECORATION.md`.

## 6. Suggested implementation order

1. Add `meson_options.txt`, `mutterland-config.h`, conditional sources/deps (no code change; all defaults on) — verify identical behaviour.
2. Fix duplicate `utils.c`, the `emit_event` UB, `strstr` checks, missing-JSON-member handling, debug `g_print`s.
3. Introduce `feature.h` + generated table; migrate `plugin.c` to hooks; add core fallbacks for `*_completed`.
4. Split `WindowPrivate`/plugin private state per feature; make rules return data.
5. Add all-off/each-alone CI matrix.
6. Wire `xdg-decoration` behind its option (design: `agents/XDG-DECORATION.md`).
7. Update `wiki/` docs: replace the niri-style `commands.md` wishlist with a real "implemented vs planned" table.

## 7. Open questions for the owner

- Which Mutter API version/branch is the target (repo pins 47/`18`; this tree is newer)?
- Option A (out-of-tree) or B (in-tree plugin)? B enables native layer-shell directly but ties Mutterland to Mutter's release cadence.
- Is `com.dwl.DBus` a stable public name, or should it be renamed (e.g. `org.mutterland.Control`) before anyone depends on it?
