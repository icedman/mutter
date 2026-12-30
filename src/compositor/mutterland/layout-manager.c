/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/layout-manager.h"

#include <json-glib/json-glib.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "compositor/mutterland/commands.h"
#include "compositor/mutterland/layout-anim.h"
#include "compositor/mutterland/layout-pan.h"
#include "compositor/mutterland/plugin-config.h"
#include "compositor/mutterland/plugin-events.h"
#include "compositor/mutterland/session-lock.h"
#include "compositor/mutterland/layout-tree.h"
#include "compositor/mutterland/layout-focus.h"
#include "compositor/mutterland/layout-tabbar.h"
#include "clutter/clutter.h"
#include "meta/compositor.h"
#include "meta/display.h"
#include "meta/meta-background-actor.h"
#include "meta/meta-background-group.h"
#include "meta/meta-window-actor.h"
#include "meta/meta-backend.h"
#include "meta/meta-context.h"
#include "meta/meta-monitor-manager.h"
#include "meta/meta-workspace-manager.h"
#include "meta/workspace.h"

#define QUIET_AFTER_SWITCH_US (800 * 1000)
/* The spring is for window create, destroy, orientation change and resize
 * only; those open this window of time for the rearrange they cause. */
#define SPRING_WINDOW_US (500 * 1000)

/* A window this close to its column's size is shown in a peek as it is. */
#define PEEK_SIZE_SLACK 48
#define SKIP_ANIMATION_KEY "mutterland-layout-skip-animation"

typedef struct _LWin LWin;
static gboolean lwin_is_hidden (LWin *lw);

/* One entry of the top-level "rules" array. */
typedef struct
{
  char *app_id;         /* exact match on app id / WM class, or NULL */
  GRegex *title;        /* regex on the title, or NULL */
  int floating;         /* -1 unset, 0, 1 */
  int workspace;        /* 0-based, -1 unset */
  char *stack;          /* windows with the same id share one stack, or NULL */
} LRule;

typedef struct
{
  MetaLayoutMode mode;
  GList *windows; /* LWin*, most recently focused first */
  LayoutTree *tree; /* LWin* leaves; kept current in every mode, only
                     * applied to windows while mode is TILING */
  int last_scroll;  /* scrolling: scroll offset at the previous arrange */
} LWorkspace;

/* TRUE when the workspace's tree decides window geometry (tiling and
 * scrolling); FALSE for floating. */
#define ws_uses_tree(ws) ((ws)->mode != META_LAYOUT_MODE_FLOATING)

const char *
meta_layout_mode_name (MetaLayoutMode mode)
{
  switch (mode)
    {
    case META_LAYOUT_MODE_TILING:
      return "tiling";
    case META_LAYOUT_MODE_SCROLLING:
      return "scrolling";
    case META_LAYOUT_MODE_FLOATING:
    default:
      return "floating";
    }
}

gboolean
meta_layout_mode_from_name (const char     *name,
                            MetaLayoutMode *out)
{
  if (!name)
    return FALSE;
  if (g_str_equal (name, "floating"))
    *out = META_LAYOUT_MODE_FLOATING;
  else if (g_str_equal (name, "tiling"))
    *out = META_LAYOUT_MODE_TILING;
  else if (g_str_equal (name, "scrolling"))
    *out = META_LAYOUT_MODE_SCROLLING;
  else
    return FALSE;
  return TRUE;
}

typedef struct
{
  GPtrArray *workspaces; /* LWorkspace* */
  int active;
  int previous;          /* workspace active before the last switch, -1 none */
  LayoutPan *pan;        /* running scroll animation, or NULL */
} LMonitor;

struct _LWin
{
  MetaLayoutManager *manager;
  MetaWindow *window;
  int monitor;
  int workspace;

  /* Minimize bookkeeping, see on_minimized_changed(). */
  gboolean expected_minimized;   /* what we believe Mutter's state to be */
  gboolean hidden_by_layout;     /* on an inactive virtual workspace */
  gboolean hidden_by_view;       /* scrolling: column not fully in view, see SCROLLING.md */
  gboolean hidden_by_stack;      /* inactive tab of a stack, see STACKS.md */
  gboolean user_minimized;       /* minimized by the user, stays hidden */

  MtkRectangle float_rect;
  gboolean has_float_rect;

  gboolean rule_floating_set;
  char *stack_id;           /* from a "stack" rule, or NULL */
  gboolean floating;   /* kept out of the tree (user toggle / can't resize) */
  gboolean was_tiled;  /* a tiled rect was applied; restore float_rect later */
  gboolean placed;     /* has been laid out once; later changes may animate */
  LayoutWatch watch;   /* the watchdog's memory of this window */
  LayoutSizeLimits learned; /* sizes it would not go beyond, see lwin_learn() */
  gboolean closing;    /* being unmanaged: still in the tree, not to be moved */
  MtkRectangle view;   /* scrolling: rect at the last arrange, also off view */

  gulong minimized_id;
  gulong unmanaging_id;
  gulong unmanaged_id;
  gulong position_id;
  gulong size_id;
  gulong max_h_id;
  gulong max_v_id;
  gulong full_id;
};

#define GRAB_PANELS 3

/* Interactive / animated slide between the virtual workspaces of one monitor:
 * clones of the windows of the previous, current and next workspace live in
 * three panels, one monitor-width apart (one monitor-height, stacked top to
 * bottom, when the slide starts on a scrolling workspace), inside a clipped
 * container. */
typedef struct
{
  gboolean active;
  int monitor;
  gboolean vertical;
  MtkRectangle rect;
  ClutterActor *clip;
  ClutterActor *panels[GRAB_PANELS];
  GList *hidden;            /* real actors hidden while their clones show */
  float offset;
  float base;               /* carried-over offset when re-grabbing a running slide */
  int direction;            /* -1/0/1: where the running slide is going */
  int force_dir;            /* jump slides: side the target panel sits on */
  int focus_dir;            /* -1, or LayoutDirection to enter the target workspace with */
  int focus_cross;
  int target;               /* workspace to switch to when the slide ends */
  gboolean running;         /* the commit/cancel animation is in progress */
} LGrab;

struct _MetaLayoutManager
{
  MetaPlugin *plugin;
  MetaDisplay *display;
  MetaMonitorManager *monitor_manager;
  LWin *closing_focus;      /* focused window being unmanaged, or NULL */

  int n_workspaces;
  gboolean wrap;
  gint64 spring_until;       /* monotonic us: FLIP uses the spring before this */
  gint64 quiet_until;        /* monotonic us: no FLIP before this (after a workspace switch) */
  int anim_suppress;         /* >0: geometry changes are applied without animation */
  MetaLayoutMode default_mode;
  int gap;
  int outer_gap;
  int min_size;
  int watchdog_retries;      /* corrections per burst of activity; 0 disables */
  double min_ratio;
  LayoutWorkspaceAxis ws_axis;
  gboolean spill_skip_empty;
  int step;                  /* px for floating nudge / resize */
  int new_split;             /* -1 auto, else LayoutOrientation */
  int tab_height;            /* stack tab bar height in px, 0: no tab bars */
  double column_width;       /* scrolling: default column width as a share of the view */
  gboolean center_single_column; /* scrolling: a lone column sits in the middle */
  gboolean stack_new_windows; /* new windows join the focused window's stack */
  GPtrArray *tabbars;        /* ClutterActor*, "monitor" data = LMonitor index */
  GPtrArray *peeks;          /* the same for partly visible scrolling columns */

  GPtrArray *rules;          /* LRule* */
  GPtrArray *monitors;       /* LMonitor* */
  GHashTable *windows;       /* MetaWindow* -> LWin* */

  LGrab grab;

  int explicit_monitor;      /* focused monitor while no window has focus, or -1 */
  int restore_monitor;       /* explicit_monitor to return to, or -1 */
  gulong captured_id;
  ClutterActor *stage;

  gulong focus_id;
  gulong restacked_id;
  gulong entered_monitor_id;
  gulong monitors_changed_id;
  gulong workareas_id;
  guint events_id;           /* plugin event bus (config reload) */

  guint watchdog_id;         /* debounce timer, see watchdog_check() */
};

static MetaLayoutManager *default_manager;

static void
lrule_free (LRule *r)
{
  g_free (r->app_id);
  g_free (r->stack);
  g_clear_pointer (&r->title, g_regex_unref);
  g_free (r);
}

/* Parses the top-level "rules" array. Individual bad entries are skipped
 * with a warning. Returns the rule list (possibly empty); *valid is FALSE
 * if "rules" is present but not an array (the list is then empty). */
static GPtrArray *
parse_rules (JsonParser *parser,
             gboolean   *valid)
{
  JsonNode *root = json_parser_get_root (parser);
  GPtrArray *rules = g_ptr_array_new_with_free_func ((GDestroyNotify) lrule_free);
  JsonObject *obj;
  JsonArray *arr;
  guint i;

  *valid = TRUE;

  if (!root || !JSON_NODE_HOLDS_OBJECT (root))
    return rules;
  obj = json_node_get_object (root);
  if (!json_object_has_member (obj, "rules"))
    return rules;
  if (!JSON_NODE_HOLDS_ARRAY (json_object_get_member (obj, "rules")))
    {
      g_warning ("'rules' must be an array");
      *valid = FALSE;
      return rules;
    }

  arr = json_object_get_array_member (obj, "rules");
  for (i = 0; i < json_array_get_length (arr); i++)
    {
      JsonObject *o, *match;
      LRule *r;
      const char *app_id, *title;
      g_autoptr (GError) error = NULL;

      if (!JSON_NODE_HOLDS_OBJECT (json_array_get_element (arr, i)))
        continue;
      o = json_array_get_object_element (arr, i);

      if (!json_object_has_member (o, "match") ||
          !JSON_NODE_HOLDS_OBJECT (json_object_get_member (o, "match")))
        {
          g_warning ("rules[%u]: needs a 'match' object", i);
          continue;
        }
      match = json_object_get_object_member (o, "match");
      app_id = json_object_get_string_member_with_default (match, "app_id", NULL);
      title = json_object_get_string_member_with_default (match, "title", NULL);

      if (!app_id && !title)
        {
          g_warning ("rules[%u]: 'match' needs app_id and/or title", i);
          continue;
        }

      r = g_new0 (LRule, 1);
      r->floating = -1;
      r->workspace = -1;
      r->app_id = g_strdup (app_id);
      if (title)
        {
          r->title = g_regex_new (title, 0, 0, &error);
          if (!r->title)
            {
              g_warning ("rules[%u]: bad title regex: %s", i, error->message);
              lrule_free (r);
              continue;
            }
        }

      if (json_object_has_member (o, "floating"))
        r->floating = json_object_get_boolean_member_with_default (o, "floating", FALSE);
      if (json_object_has_member (o, "workspace"))
        r->workspace = (int) json_object_get_int_member_with_default (o, "workspace", 0) - 1;

      if (json_object_has_member (o, "stack"))
        {
          const char *id = json_object_get_string_member_with_default (o, "stack", NULL);

          if (id && *id)
            r->stack = g_strdup (id);
          else
            g_warning ("rules[%u]: 'stack' must be a non-empty string", i);
        }

      if (r->floating < 0 && r->workspace < 0 && !r->stack)
        {
          g_warning ("rules[%u]: needs 'floating', 'workspace' and/or 'stack'", i);
          lrule_free (r);
          continue;
        }

      g_ptr_array_add (rules, r);
    }

  return rules;
}

static gboolean
rule_matches (LRule      *r,
              MetaWindow *window)
{
  if (r->app_id)
    {
      const char *wm_class = meta_window_get_wm_class (window);
      const char *sandboxed = meta_window_get_sandboxed_app_id (window);

      if (g_strcmp0 (r->app_id, wm_class) != 0 &&
          g_strcmp0 (r->app_id, sandboxed) != 0)
        return FALSE;
    }

  if (r->title)
    {
      const char *title = meta_window_get_title (window);

      if (!title || !g_regex_match (r->title, title, 0, NULL))
        return FALSE;
    }

  return TRUE;
}

/* --- model helpers ----------------------------------------------------- */

static LWorkspace *
lworkspace_new (MetaLayoutMode mode)
{
  LWorkspace *ws = g_new0 (LWorkspace, 1);

  ws->mode = mode;
  ws->tree = layout_tree_new ();
  return ws;
}

static void
lworkspace_free (LWorkspace *ws)
{
  g_list_free (ws->windows);
  layout_tree_free (ws->tree);
  g_free (ws);
}

static LMonitor *
lmonitor_new (int n_workspaces,
              MetaLayoutMode mode)
{
  LMonitor *m = g_new0 (LMonitor, 1);
  int i;

  m->previous = -1;
  m->workspaces = g_ptr_array_new_with_free_func ((GDestroyNotify) lworkspace_free);
  for (i = 0; i < n_workspaces; i++)
    g_ptr_array_add (m->workspaces, lworkspace_new (mode));
  return m;
}

static void
lmonitor_free (LMonitor *m)
{
  g_clear_pointer (&m->pan, layout_pan_free);
  g_ptr_array_free (m->workspaces, TRUE);
  g_free (m);
}

static LWorkspace *
lwin_workspace (MetaLayoutManager *self,
                LWin              *lw)
{
  LMonitor *m = g_ptr_array_index (self->monitors, lw->monitor);

  return g_ptr_array_index (m->workspaces, lw->workspace);
}

static LMonitor *
get_monitor (MetaLayoutManager *self,
             int                index)
{
  if (index < 0 || index >= (int) self->monitors->len)
    return NULL;
  return g_ptr_array_index (self->monitors, index);
}

/* Windows smaller than this at map time are focus-stealing helpers (wl-copy
 * opens an invisible 1x1 toplevel, as Mutter has no data-control protocol),
 * not something to give a tile to. */
#define TINY_WINDOW_PX 48

static gboolean
is_eligible (MetaWindow *window)
{
  MtkRectangle r;

  meta_window_get_frame_rect (window, &r);
  g_debug ("layout: map '%s' app_id=%s %dx%d", meta_window_get_title (window),
           meta_window_get_wm_class (window), r.width, r.height);
  if (r.width < TINY_WINDOW_PX || r.height < TINY_WINDOW_PX)
    return FALSE;

  return meta_window_get_window_type (window) == META_WINDOW_NORMAL &&
         !meta_window_is_override_redirect (window) &&
         !meta_window_get_transient_for (window) &&
         !meta_window_is_skip_taskbar (window) &&
         meta_window_can_minimize (window);
}

static gboolean
window_is_minimized (MetaWindow *window)
{
  gboolean minimized = FALSE;

  g_object_get (window, "minimized", &minimized, NULL);
  return minimized;
}

/* --- tiling ------------------------------------------------------------ */

/* Move/resize a window, animating the visual change (FLIP): the real frame
 * jumps to @r at once, the actor is offset/scaled back to where it visually
 * was and eased to identity. Wayland clients commit asynchronously, so real
 * size can't be animated. Starts from the current visual state, so a new
 * request while one is running never snaps. */
static void
lwin_apply_rect (MetaLayoutManager  *self,
                 LWin               *lw,
                 const MtkRectangle *r)
{
  MetaWindowActor *wa = META_WINDOW_ACTOR (meta_window_get_compositor_private (lw->window));
  ClutterActor *actor = wa ? CLUTTER_ACTOR (wa) : NULL;
  gboolean animate;
  MtkRectangle cur;
  float tx = 0, ty = 0, sx = 1, sy = 1;
  float vx, vy, vw, vh;

  animate = actor && lw->placed && layout_anim_enabled () &&
            self->anim_suppress == 0 && !self->grab.active &&
            g_get_monotonic_time () >= self->quiet_until &&
            !lwin_is_hidden (lw) && clutter_actor_is_mapped (actor) &&
            !clutter_actor_get_transition (actor, "opacity") && /* map/destroy running */
            !meta_display_is_grabbed (self->display) &&
            r->width > 0 && r->height > 0;

  meta_window_get_frame_rect (lw->window, &cur);
  if (animate)
    {
      clutter_actor_get_translation (actor, &tx, &ty, NULL);
    }

  meta_window_move_resize_frame (lw->window, FALSE, r->x, r->y, r->width, r->height);

  if (!animate)
    return;

  {
    double dsx, dsy;

    clutter_actor_get_scale (actor, &dsx, &dsy);
    sx = (float) dsx;
    sy = (float) dsy;
  }

  /* Where the window visually is now (frame rect plus any running transform) */
  vx = cur.x + tx;
  vy = cur.y + ty;
  vw = cur.width * sx;
  vh = cur.height * sy;

  if (fabsf (vx - r->x) < 1 && fabsf (vy - r->y) < 1 &&
      fabsf (vw - r->width) < 1 && fabsf (vh - r->height) < 1)
    return;

  clutter_actor_set_pivot_point (actor, 0, 0);
  clutter_actor_set_translation (actor, vx - r->x, vy - r->y, 0);
  clutter_actor_set_scale (actor, vw / r->width, vh / r->height);

  layout_anim_spring_allow (g_get_monotonic_time () < self->spring_until);
  layout_anim_actor_to (actor, CLUTTER_EASE_OUT_QUAD,
                        layout_anim_spring_enabled () ? layout_anim_spring_duration ()
                                                      : layout_anim_duration (),
                        NULL, NULL,
                        "translation-x", 0.f, "translation-y", 0.f,
                        "scale-x", 1.0, "scale-y", 1.0, NULL);
  layout_anim_spring_allow (FALSE);
}

static void
restore_float_rect (LWin *lw)
{
  lw->was_tiled = FALSE;

  if (lw->has_float_rect && !meta_window_is_fullscreen (lw->window))
    lwin_apply_rect (lw->manager, lw, &lw->float_rect);
}

/* Not on screen for a reason of ours (inactive workspace or inactive tab). */
static gboolean
lwin_is_hidden (LWin *lw)
{
  return lw->hidden_by_layout || lw->hidden_by_stack || lw->hidden_by_view;
}

static gboolean
lwin_tiled (MetaLayoutManager *self,
            LWin              *lw)
{
  LMonitor *mon = get_monitor (self, lw->monitor);
  LWorkspace *ws;

  if (!mon)
    return FALSE;

  ws = g_ptr_array_index (mon->workspaces, lw->workspace);
  return ws_uses_tree (ws) &&
         layout_tree_contains (ws->tree, lw);
}

static gboolean get_work_area_for (MetaLayoutManager *self,
                                   int                monitor,
                                   MtkRectangle      *area);

/* How much smaller than its tile a window may stay (terminal cell grids). */
#define WATCHDOG_CELL_SLACK 48

/* What the client declares, tightened by what it has shown. */
static void
lwin_limits (LWin             *lw,
             LayoutSizeLimits *l)
{
  *l = (LayoutSizeLimits) { 0 };
  meta_window_get_min_size (lw->window, &l->min_width, &l->min_height);
  meta_window_get_max_size (lw->window, &l->max_width, &l->max_height);

  l->min_width = MAX (l->min_width, lw->learned.min_width);
  l->min_height = MAX (l->min_height, lw->learned.min_height);
  if (lw->learned.max_width > 0)
    l->max_width = lw->learned.max_width;
  if (lw->learned.max_height > 0)
    l->max_height = lw->learned.max_height;
}

/* @lw was placed at @tile and stayed at @cur: size its tile to what it takes
 * from now on. @height too unless the tile is shared with a tab bar. TRUE if
 * that is news. */
static gboolean
lwin_learn (LWin               *lw,
            const LayoutRect   *tile,
            const MtkRectangle *cur,
            gboolean            height)
{
  LayoutSizeLimits old = lw->learned;

  if (cur->width > tile->width)
    lw->learned.min_width = cur->width;
  else if (cur->width < tile->width - WATCHDOG_CELL_SLACK)
    lw->learned.max_width = cur->width;

  if (height && cur->height > tile->height)
    lw->learned.min_height = cur->height;
  else if (height && cur->height < tile->height - WATCHDOG_CELL_SLACK)
    lw->learned.max_height = cur->height;

  return memcmp (&old, &lw->learned, sizeof (old)) != 0;
}

/* A window that turns out to manage a size it had refused is no longer held
 * to it. */
static void
lwin_unlearn (LWin *lw)
{
  LayoutSizeLimits *l = &lw->learned;
  MtkRectangle cur;

  meta_window_get_frame_rect (lw->window, &cur);
  if (cur.width < l->min_width)
    l->min_width = 0;
  if (l->max_width > 0 && cur.width > l->max_width)
    l->max_width = 0;
  if (cur.height < l->min_height)
    l->min_height = 0;
  if (l->max_height > 0 && cur.height > l->max_height)
    l->max_height = 0;
}

static void
ws_prepare_tree (MetaLayoutManager *self,
                 int                monitor,
                 LWorkspace        *ws)
{
  MtkRectangle area;
  LayoutRect r;

  layout_tree_set_scrolling (ws->tree, ws->mode == META_LAYOUT_MODE_SCROLLING,
                             self->column_width);
  layout_tree_set_center_single (ws->tree, self->center_single_column);
  layout_tree_set_min_ratio (ws->tree, self->min_ratio);
  layout_tree_set_min_size (ws->tree, self->min_size);

  for (GList *l = ws->windows; l; l = l->next)
    {
      LWin *lw = l->data;
      LayoutSizeLimits limits;

      if (!layout_tree_contains (ws->tree, lw))
        continue;

      lwin_limits (lw, &limits);
      layout_tree_set_limits (ws->tree, lw, &limits);
    }

  if (!get_work_area_for (self, monitor, &area))
    return;

  r = (LayoutRect) { area.x, area.y, area.width, area.height };
  layout_tree_set_geometry (ws->tree, &r, self->gap, self->outer_gap);
}

/* Puts @lw into its workspace's tree next to the most recently focused
 * window. If there is no room it becomes floating instead. */
static void
lwin_tree_add (MetaLayoutManager *self,
               LWin              *lw)
{
  LWorkspace *ws = lwin_workspace (self, lw);
  LayoutOrientation orientation;
  LWin *near = NULL;
  GList *l;

  if (lw->floating || lw->user_minimized || layout_tree_contains (ws->tree, lw))
    return;

  if (ws->mode == META_LAYOUT_MODE_SCROLLING)
    {
      /* A new column after the one it is opened from; never lacks room. The
       * view pans to it, it is about to get the focus. */
      for (l = ws->windows; l; l = l->next)
        {
          if (l->data != lw && layout_tree_contains (ws->tree, l->data))
            {
              near = l->data;
              break;
            }
        }
      ws_prepare_tree (self, lw->monitor, ws);
      if (!lw->placed && near)
        layout_tree_note_opening (ws->tree, lw, near);
      layout_tree_insert_column (ws->tree, lw, near);
      layout_tree_scroll_to (ws->tree, lw, FALSE);
      return;
    }

  for (l = ws->windows; l; l = l->next)
    {
      if (l->data != lw && layout_tree_contains (ws->tree, l->data))
        {
          near = l->data;
          break;
        }
    }

  /* A "stack" rule joins the stack of an earlier window with the same id;
   * stack_new_windows joins the stack of the window it would split. Both
   * need no room. */
  {
    LWin *target = NULL;

    if (lw->stack_id)
      for (l = ws->windows; l; l = l->next)
        {
          LWin *o = l->data;

          if (o != lw && o->stack_id && g_str_equal (o->stack_id, lw->stack_id) &&
              layout_tree_contains (ws->tree, o))
            {
              target = o;
              break;
            }
        }
    if (!target && self->stack_new_windows)
      target = near;

    if (target && layout_tree_insert_tab (ws->tree, lw, target))
      return;
  }

  ws_prepare_tree (self, lw->monitor, ws);
  orientation = self->new_split >= 0 ? (LayoutOrientation) self->new_split
                                     : layout_tree_auto_orientation (ws->tree, near);

  if (!layout_tree_insert (ws->tree, lw, near, orientation))
    lw->floating = TRUE;
}

static void watchdog_kick (MetaLayoutManager *self);
static void ws_sync_stacks (LWorkspace *ws, gboolean show_only, gboolean hide_only);
static void arrange_workspace (MetaLayoutManager *self, int monitor, int index);
static void activate_lwin (MetaLayoutManager *self, LWin *lw);
static void on_focus_window_changed (MetaDisplay *display, GParamSpec *pspec,
                                     MetaLayoutManager *self);
static gboolean stack_changed (MetaLayoutManager *self, LWin *lw, LWin *focus);

static int arranging; /* >0 while we change maximize state ourselves */

/* A stacked tile gives its top strip to the tab bar: stores that strip in
 * @bar and shrinks the leaf's rect to what is left for the window. */
static gboolean
stack_header_split (MetaLayoutManager *self,
                    LWorkspace        *ws,
                    LayoutLeafRect    *leaf,
                    MtkRectangle      *bar)
{
  if (self->tab_height <= 0 || !layout_tree_is_stacked (ws->tree, leaf->window))
    return FALSE;

  *bar = (MtkRectangle) { leaf->rect.x, leaf->rect.y, leaf->rect.width,
                          MIN (self->tab_height, leaf->rect.height / 2) };
  leaf->rect.y += bar->height;
  leaf->rect.height -= bar->height;
  return TRUE;
}

/* --- stack tab bars ------------------------------------------------------ */

static void
tabbars_clear (MetaLayoutManager *self,
               int                monitor)
{
  guint i;

  for (i = self->peeks->len; i > 0; i--)
    {
      ClutterActor *peek = g_ptr_array_index (self->peeks, i - 1);

      if (monitor < 0 ||
          GPOINTER_TO_INT (g_object_get_data (G_OBJECT (peek), "monitor")) == monitor)
        {
          g_ptr_array_remove_index (self->peeks, i - 1);
          clutter_actor_destroy (peek);
        }
    }

  for (i = self->tabbars->len; i > 0; i--)
    {
      ClutterActor *bar = g_ptr_array_index (self->tabbars, i - 1);

      if (monitor < 0 ||
          GPOINTER_TO_INT (g_object_get_data (G_OBJECT (bar), "monitor")) == monitor)
        {
          g_ptr_array_remove_index (self->tabbars, i - 1);
          clutter_actor_destroy (bar);
        }
    }
}

static void
tabbars_set_visible (MetaLayoutManager *self,
                     gboolean           visible)
{
  guint i;

  for (i = 0; i < self->peeks->len; i++)
    {
      ClutterActor *peek = g_ptr_array_index (self->peeks, i);

      if (visible)
        clutter_actor_show (peek);
      else
        clutter_actor_hide (peek);
    }

  for (i = 0; i < self->tabbars->len; i++)
    {
      ClutterActor *bar = g_ptr_array_index (self->tabbars, i);

      if (visible)
        clutter_actor_show (bar);
      else
        clutter_actor_hide (bar);
    }
}

static void
on_tab_clicked (gpointer    user_data,
                MetaWindow *window,
                guint       button)
{
  MetaLayoutManager *self = user_data;
  LWin *lw = g_hash_table_lookup (self->windows, window);
  LWorkspace *ws;

  if (!lw)
    return;

  if (button == 2)
    {
      meta_window_delete (window, meta_display_get_current_time_roundtrip (self->display));
      return;
    }

  ws = lwin_workspace (self, lw);
  if (layout_tree_stack_activate (ws->tree, lw))
    arrange_workspace (self, lw->monitor, lw->workspace);
  activate_lwin (self, lw);
}

/* Builds the bar of the stack @active_lw is the visible tab of. */
static void
tabbar_add (MetaLayoutManager *self,
            LWorkspace        *ws,
            int                monitor,
            LWin              *active_lw,
            const MtkRectangle *rect)
{
  MetaCompositor *compositor = meta_display_get_compositor (self->display);
  ClutterActor *group = meta_compositor_get_window_group (compositor);
  g_autoptr (GPtrArray) windows = g_ptr_array_new ();
  GList *tabs = layout_tree_get_stack (ws->tree, active_lw), *l;
  ClutterActor *bar;

  for (l = tabs; l; l = l->next)
    g_ptr_array_add (windows, ((LWin *) l->data)->window);
  g_list_free (tabs);

  bar = layout_tabbar_new (rect, windows, active_lw->window, on_tab_clicked, self);
  g_object_set_data (G_OBJECT (bar), "monitor", GINT_TO_POINTER (monitor));
  clutter_actor_insert_child_above (group, bar,
                                    CLUTTER_ACTOR (meta_window_get_compositor_private (active_lw->window)));
  g_ptr_array_add (self->tabbars, bar);
}

/* --- scrolling pan ----------------------------------------------------- */

/* Ends the pan of @monitor at once; the real windows show where they are. */
/* --- peeks --------------------------------------------------------------- */

/* A scrolling column that is only partly in view is minimized like any other
 * out of view: Mutter keeps real windows on screen. What should be seen of it
 * is a clipped clone, which focuses the window when clicked. */

static gboolean
on_peek_pressed (ClutterActor *peek,
                 ClutterEvent *event,
                 gpointer      user_data)
{
  MetaLayoutManager *self = user_data;
  LWin *lw = g_hash_table_lookup (self->windows,
                                  g_object_get_data (G_OBJECT (peek), "window"));

  if (lw && clutter_event_get_button (event) == 1)
    activate_lwin (self, lw);

  return CLUTTER_EVENT_STOP;
}

/* Each peek sits where its window is in the stack. */
static void
peeks_restack (MetaLayoutManager *self)
{
  guint i;

  for (i = 0; i < self->peeks->len; i++)
    {
      ClutterActor *peek = g_ptr_array_index (self->peeks, i);
      MetaWindow *window = g_object_get_data (G_OBJECT (peek), "window");
      ClutterActor *real = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
      ClutterActor *group = real ? clutter_actor_get_parent (real) : NULL;

      if (group && group == clutter_actor_get_parent (peek))
        clutter_actor_set_child_above_sibling (group, peek, layout_pan_floor (real));
    }

  for (i = 0; i < self->monitors->len; i++)
    if (get_monitor (self, i)->pan)
      layout_pan_restack (get_monitor (self, i)->pan);
}

/* Shows the part of @rect, where @lw would be, that is on the monitor. */
static void
peek_add (MetaLayoutManager  *self,
          int                 monitor,
          LWin               *lw,
          const MtkRectangle *rect)
{
  ClutterActor *real = CLUTTER_ACTOR (meta_window_get_compositor_private (lw->window));
  ClutterActor *group = real ? clutter_actor_get_parent (real) : NULL;
  ClutterActor *peek, *clone;
  MtkRectangle area, seen, frame;
  float x, y, sx, sy;

  meta_display_get_monitor_geometry (self->display, monitor, &area);
  if (!group || !mtk_rectangle_intersect (rect, &area, &seen))
    return;

  meta_window_get_frame_rect (lw->window, &frame);
  clutter_actor_get_position (real, &x, &y);
  /* A size that is only snapped to cells is left unscaled, to stay sharp. */
  sx = abs (rect->width - frame.width) <= PEEK_SIZE_SLACK ?
       1.0f : (float) rect->width / MAX (frame.width, 1);
  sy = abs (rect->height - frame.height) <= PEEK_SIZE_SLACK ?
       1.0f : (float) rect->height / MAX (frame.height, 1);

  peek = clutter_actor_new ();
  clutter_actor_set_position (peek, seen.x, seen.y);
  clutter_actor_set_size (peek, seen.width, seen.height);
  clutter_actor_set_clip_to_allocation (peek, TRUE);
  clutter_actor_set_reactive (peek, TRUE);
  g_object_set_data (G_OBJECT (peek), "monitor", GINT_TO_POINTER (monitor));
  g_object_set_data_full (G_OBJECT (peek), "window",
                          g_object_ref (lw->window), g_object_unref);
  g_signal_connect (peek, "button-press-event", G_CALLBACK (on_peek_pressed), self);

  clone = clutter_clone_new (real);
  clutter_actor_set_pivot_point (clone, 0, 0);
  clutter_actor_set_scale (clone, sx, sy);
  clutter_actor_set_position (clone,
                              rect->x + (x - frame.x) * sx - seen.x,
                              rect->y + (y - frame.y) * sy - seen.y);
  clutter_actor_add_child (peek, clone);

  clutter_actor_insert_child_above (group, peek, layout_pan_floor (real));
  g_ptr_array_add (self->peeks, peek);
}

/* The columns of @leaves that are partly inside the view. */
static void
peeks_add (MetaLayoutManager *self,
           int                monitor,
           LWorkspace        *ws,
           GArray            *leaves)
{
  LMonitor *mon = get_monitor (self, monitor);
  MtkRectangle view;
  guint i;

  if (ws->mode != META_LAYOUT_MODE_SCROLLING ||
      !get_work_area_for (self, monitor, &view))
    return;

  view.x += self->outer_gap;
  view.width -= 2 * self->outer_gap;

  /* Nothing over a fullscreen window. */
  for (i = 0; i < leaves->len; i++)
    {
      LayoutLeafRect *leaf = &g_array_index (leaves, LayoutLeafRect, i);
      LWin *lw = leaf->window;

      if (!leaf->offscreen && !leaf->hidden &&
          meta_window_is_fullscreen (lw->window))
        return;
    }

  for (i = 0; i < leaves->len; i++)
    {
      LayoutLeafRect leaf = g_array_index (leaves, LayoutLeafRect, i);
      LWin *lw = leaf.window;
      MtkRectangle rect, bar;

      if (!leaf.offscreen || leaf.hidden || lw->closing || !lw->hidden_by_view)
        continue;

      /* A tabbed column is drawn without its tab bar, below where it is. */
      stack_header_split (self, ws, &leaf, &bar);
      rect = (MtkRectangle) { leaf.rect.x, leaf.rect.y,
                              leaf.rect.width, leaf.rect.height };
      if (mtk_rectangle_overlap (&rect, &view))
        peek_add (self, monitor, lw, &rect);
    }

  /* A pan or a slide is showing its own clones. */
  if (mon->pan || (self->grab.active && self->grab.monitor == monitor))
    for (i = 0; i < self->peeks->len; i++)
      {
        ClutterActor *peek = g_ptr_array_index (self->peeks, i);

        if (GPOINTER_TO_INT (g_object_get_data (G_OBJECT (peek), "monitor")) == monitor)
          clutter_actor_hide (peek);
      }
}

static void
pan_finish (MetaLayoutManager *self,
            int                monitor)
{
  LMonitor *mon = get_monitor (self, monitor);

  if (!mon || !mon->pan)
    return;

  g_clear_pointer (&mon->pan, layout_pan_free);
  tabbars_set_visible (self, TRUE);
}

static void
on_pan_done (LayoutPan *pan,
             gpointer   user_data)
{
  MetaLayoutManager *self = user_data;
  guint m;

  for (m = 0; m < self->monitors->len; m++)
    if (get_monitor (self, m)->pan == pan)
      pan_finish (self, m);
}

/* TRUE when this arrange scrolls @ws, or a pan is already running. */
static gboolean
pan_wanted (MetaLayoutManager *self,
            LMonitor          *mon,
            LWorkspace        *ws,
            GArray            *leaves)
{
  guint i;

  if (ws->mode != META_LAYOUT_MODE_SCROLLING || !layout_anim_enabled () ||
      layout_anim_duration () == 0 || /* a timeline of 0 ms never completes */
      self->anim_suppress != 0 || self->grab.active ||
      g_get_monotonic_time () < self->quiet_until ||
      meta_display_is_grabbed (self->display))
    return FALSE;

  if (mon->pan || layout_tree_get_scroll (ws->tree) != ws->last_scroll)
    return TRUE;

  for (i = 0; i < leaves->len; i++)
    {
      LayoutLeafRect *leaf = &g_array_index (leaves, LayoutLeafRect, i);
      LWin *lw = leaf->window;

      if (lw->placed && !leaf->hidden && leaf->offscreen != lw->hidden_by_view)
        return TRUE;
    }

  return FALSE;
}

/* Puts every column that is in view at some point of the move into the pan of
 * @monitor. */
static void
pan_update (MetaLayoutManager *self,
            int                monitor,
            GArray            *leaves)
{
  LMonitor *mon = get_monitor (self, monitor);
  MetaCompositor *compositor = meta_display_get_compositor (self->display);
  MtkRectangle area;
  GList *l;

  meta_display_get_monitor_geometry (self->display, monitor, &area);
  if (mon->pan)
    layout_pan_begin (mon->pan);

  /* Bottom to top, so clones keep the stacking order. */
  for (l = meta_compositor_get_window_actors (compositor); l; l = l->next)
    {
      MetaWindowActor *actor = l->data;
      LayoutLeafRect *leaf = NULL;
      MtkRectangle from, to, swept;
      LWin *lw;
      guint i;

      lw = g_hash_table_lookup (self->windows,
                                meta_window_actor_get_meta_window (actor));
      for (i = 0; lw && i < leaves->len; i++)
        {
          if (g_array_index (leaves, LayoutLeafRect, i).window == lw)
            leaf = &g_array_index (leaves, LayoutLeafRect, i);
        }

      /* Floated, minimized, moved away or otherwise off the strip since it
       * joined: the real window shows again. */
      if (!leaf || leaf->hidden || lw->closing ||
          meta_window_is_fullscreen (lw->window))
        {
          if (mon->pan)
            layout_pan_remove (mon->pan, actor);
          continue;
        }

      /* A new window stays transparent until its map effect has run; it
       * is left to that. */
      if (!lw->placed || lw->view.width <= 0 ||
          clutter_actor_get_transition (CLUTTER_ACTOR (actor), "opacity"))
        continue;

      /* Transparent because it is already in this pan, or not to be touched. */
      if (clutter_actor_get_opacity (CLUTTER_ACTOR (actor)) < 255 &&
          !(mon->pan && layout_pan_contains (mon->pan, actor)))
        continue;

      from = lw->view;
      to = (MtkRectangle) { leaf->rect.x, leaf->rect.y,
                            leaf->rect.width, leaf->rect.height };
      mtk_rectangle_union (&from, &to, &swept);
      if (!mon->pan && !mtk_rectangle_overlap (&swept, &area))
        continue;

      if (!mon->pan)
        mon->pan = layout_pan_new (&area, on_pan_done, self);
      layout_pan_add (mon->pan, actor, &from, &to, !leaf->offscreen);
    }

  if (mon->pan)
    layout_pan_run (mon->pan, layout_anim_duration ());
}

static void
arrange_workspace (MetaLayoutManager *self,
                   int                monitor,
                   int                index)
{
  LMonitor *mon = get_monitor (self, monitor);
  g_autoptr (GArray) leaves = NULL;
  gboolean pan;
  LWorkspace *ws;
  guint i;

  meta_plugin_events_emit (META_PLUGIN_EVENT_LAYOUT_CHANGED);
  watchdog_kick (self);

  if (!mon || index != mon->active)
    return;

  tabbars_clear (self, monitor);

  ws = g_ptr_array_index (mon->workspaces, index);
  if (!ws_uses_tree (ws))
    {
      pan_finish (self, monitor);
      ws_sync_stacks (ws, FALSE, FALSE);
      return;
    }

  ws_prepare_tree (self, monitor, ws);
  leaves = g_array_new (FALSE, FALSE, sizeof (LayoutLeafRect));
  layout_tree_arrange (ws->tree, leaves);

  /* While panning, clones do the moving and the real windows just go where
   * they belong. */
  pan = pan_wanted (self, mon, ws, leaves);
  if (pan)
    self->anim_suppress++;
  else
    pan_finish (self, monitor);

  /* A stack's members share one rect; only the active tab is placed. A tab
   * that becomes active is shown after it has its geometry. */
  for (i = 0; i < leaves->len; i++)
    {
      LayoutLeafRect *leaf = &g_array_index (leaves, LayoutLeafRect, i);
      LWin *lw = leaf->window;
      MtkRectangle cur, bar;

      if (leaf->hidden || leaf->offscreen)
        continue;

      /* Closing hands the focus on, and so arranges, while the window is
       * still in the tree. Moving it then crashes Mutter. */
      if (lw->closing)
        continue;

      if (meta_window_is_fullscreen (lw->window))
        continue;

      if (stack_header_split (self, ws, leaf, &bar))
        tabbar_add (self, ws, monitor, lw, &bar);

      if (meta_window_is_maximized (lw->window))
        {
          arranging++;
          meta_window_unmaximize (lw->window);
          arranging--;
        }

      lw->was_tiled = TRUE;
      meta_window_get_frame_rect (lw->window, &cur);
      if (cur.x == leaf->rect.x && cur.y == leaf->rect.y &&
          cur.width == leaf->rect.width && cur.height == leaf->rect.height)
        continue;

      {
        MtkRectangle target = { leaf->rect.x, leaf->rect.y,
                                leaf->rect.width, leaf->rect.height };
        LayoutSizeLimits limits;

        /* Don't ask for what the window is known not to do. */
        lwin_limits (lw, &limits);
        if (limits.max_width > 0)
          target.width = MIN (target.width, limits.max_width);
        if (limits.max_height > 0)
          target.height = MIN (target.height, limits.max_height);
        target.width = MAX (target.width, limits.min_width);
        target.height = MAX (target.height, limits.min_height);
        if (cur.x == target.x && cur.y == target.y &&
            cur.width == target.width && cur.height == target.height)
          continue;

        lwin_apply_rect (self, lw, &target);
      }
    }

  if (pan)
    {
      self->anim_suppress--;
      pan_update (self, monitor, leaves);
      /* The clones do not show tab bars. */
      if (mon->pan)
        tabbars_set_visible (self, FALSE);
    }

  ws->last_scroll = layout_tree_get_scroll (ws->tree);
  /* A window out of the tree has no place on the strip to pan from. */
  for (GList *l = ws->windows; l; l = l->next)
    ((LWin *) l->data)->view = (MtkRectangle) { 0 };
  for (i = 0; i < leaves->len; i++)
    {
      LayoutLeafRect *leaf = &g_array_index (leaves, LayoutLeafRect, i);

      ((LWin *) leaf->window)->view = (MtkRectangle) {
        leaf->rect.x, leaf->rect.y, leaf->rect.width, leaf->rect.height
      };
    }

  ws_sync_stacks (ws, TRUE, FALSE);
  ws_sync_stacks (ws, FALSE, TRUE);
  peeks_add (self, monitor, ws, leaves);
}

/* --- watchdog ----------------------------------------------------------
 *
 * Every event that can move or size a window (map, unmap, geometry/state
 * changes, arranging) re-arms a short timer. When it finally fires with
 * nothing animating or grabbed, each visible tiling workspace is checked and
 * re-arranged if any window is not where the tree says. Clients that cannot
 * take the requested size are given up on after a few tries. */

#define WATCHDOG_MS 250

static gboolean watchdog_cb (gpointer data);

static void
watchdog_kick (MetaLayoutManager *self)
{
  if (!self->monitors || self->watchdog_retries <= 0)
    return;

  g_clear_handle_id (&self->watchdog_id, g_source_remove);
  self->watchdog_id = g_timeout_add (WATCHDOG_MS, watchdog_cb, self);
}

static gboolean
window_is_animating (MetaWindow *window)
{
  MetaWindowActor *wa = META_WINDOW_ACTOR (meta_window_get_compositor_private (window));
  ClutterActor *actor = wa ? CLUTTER_ACTOR (wa) : NULL;

  return actor && (clutter_actor_get_transition (actor, "opacity") ||
                   clutter_actor_get_transition (actor, "translation-x") ||
                   clutter_actor_get_transition (actor, "scale-x"));
}

static gboolean
watchdog_busy (MetaLayoutManager *self)
{
  GHashTableIter iter;
  gpointer key;
  guint m;

  if (self->grab.active || meta_display_is_grabbed (self->display))
    return TRUE;

  for (m = 0; m < self->monitors->len; m++)
    if (get_monitor (self, m)->pan)
      return TRUE;

  g_hash_table_iter_init (&iter, self->windows);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    if (window_is_animating (key))
      return TRUE;

  return FALSE;
}

/* TRUE if a window of the visible tiling workspace of @monitor is off and
 * worth correcting (see layout_watch_check()). */
static gboolean
workspace_misplaced (MetaLayoutManager *self,
                     int                monitor)
{
  LMonitor *mon = get_monitor (self, monitor);
  g_autoptr (GArray) leaves = NULL;
  LWorkspace *ws;
  gboolean misplaced = FALSE;
  guint i;

  if (!mon)
    return FALSE;

  ws = g_ptr_array_index (mon->workspaces, mon->active);
  if (!ws_uses_tree (ws))
    return FALSE;

  ws_prepare_tree (self, monitor, ws);
  leaves = g_array_new (FALSE, FALSE, sizeof (LayoutLeafRect));
  layout_tree_arrange (ws->tree, leaves);

  for (i = 0; i < leaves->len; i++)
    {
      LayoutLeafRect *leaf = &g_array_index (leaves, LayoutLeafRect, i);
      LWin *lw = leaf->window;
      MtkRectangle cur, bar;
      LayoutRect now_rect;
      LayoutSizeLimits limits;
      LayoutWatchResult result;
      gboolean shares_tile;

      /* Maximized is the user's choice; leave it alone. */
      if (lw->hidden_by_layout || leaf->hidden || leaf->offscreen ||
          meta_window_is_fullscreen (lw->window) ||
          meta_window_is_maximized (lw->window))
        continue;

      shares_tile = stack_header_split (self, ws, leaf, &bar);
      meta_window_get_frame_rect (lw->window, &cur);
      lwin_limits (lw, &limits);
      now_rect = (LayoutRect) { cur.x, cur.y, cur.width, cur.height };

      /* Clients with a resize increment (terminals) round the size down to
       * their cell grid, hence the slack. Every window is looked at: each has
       * its own answer and budget. */
      result = layout_watch_check (&lw->watch, &leaf->rect, &now_rect, &limits,
                                   WATCHDOG_CELL_SLACK, self->watchdog_retries,
                                   g_get_monotonic_time ());
      /* Nothing else may happen in the meantime: come back by ourselves. */
      if (result == LAYOUT_WATCH_WAIT)
        watchdog_kick (self);

      if (result == LAYOUT_WATCH_FIX ||
          (result == LAYOUT_WATCH_REFUSED &&
           lwin_learn (lw, &leaf->rect, &cur, !shares_tile)))
        {
          g_debug ("layout watchdog: %s at %d,%d %dx%d, expected %d,%d %dx%d%s",
                   meta_window_get_title (lw->window),
                   cur.x, cur.y, cur.width, cur.height,
                   (int) leaf->rect.x, (int) leaf->rect.y,
                   (int) leaf->rect.width, (int) leaf->rect.height,
                   result == LAYOUT_WATCH_REFUSED ? " (keeping its size)" : "");
          misplaced = TRUE;
        }
    }

  return misplaced;
}

static gboolean
watchdog_cb (gpointer data)
{
  MetaLayoutManager *self = data;
  guint m;

  self->watchdog_id = 0;

  if (watchdog_busy (self))
    {
      watchdog_kick (self);
      return G_SOURCE_REMOVE;
    }

  for (m = 0; m < self->monitors->len; m++)
    {
      LMonitor *mon = g_ptr_array_index (self->monitors, m);

      if (workspace_misplaced (self, m))
        arrange_workspace (self, m, mon->active);
    }

  return G_SOURCE_REMOVE;
}

static void
arrange_all (MetaLayoutManager *self)
{
  guint m;

  for (m = 0; m < self->monitors->len; m++)
    {
      LMonitor *mon = g_ptr_array_index (self->monitors, m);

      arrange_workspace (self, m, mon->active);
    }
}

/* --- showing / hiding -------------------------------------------------- */

static void
mark_skip_animation (MetaWindow *window)
{
  g_object_set_data (G_OBJECT (window), SKIP_ANIMATION_KEY, GINT_TO_POINTER (1));
}

gboolean
meta_layout_manager_skip_animation (MetaWindow *window)
{
  gboolean skip = g_object_get_data (G_OBJECT (window), SKIP_ANIMATION_KEY) != NULL;

  if (skip)
    g_object_set_data (G_OBJECT (window), SKIP_ANIMATION_KEY, NULL);
  return skip;
}

static void
lwin_hide (LWin *lw)
{
  lw->hidden_by_layout = TRUE;

  if (!lw->expected_minimized)
    {
      lw->expected_minimized = TRUE;
      mark_skip_animation (lw->window);
      meta_window_minimize (lw->window);
    }
}

static void
lwin_show (LWin *lw)
{
  lw->hidden_by_layout = FALSE;

  if (lw->expected_minimized && !lw->user_minimized &&
      !lw->hidden_by_stack && !lw->hidden_by_view)
    {
      lw->expected_minimized = FALSE;
      meta_window_unminimize (lw->window);
    }
}

/* Hides @lw for the reason @flag (stack tab or out of the scrolling view)
 * and shows it again once no reason is left. Both use the minimize path of
 * workspace hiding, so on_minimized_changed keeps telling our own changes
 * from the user's. */
static void
lwin_flag_hide (LWin     *lw,
                gboolean *flag)
{
  *flag = TRUE;

  if (!lw->expected_minimized)
    {
      lw->expected_minimized = TRUE;
      mark_skip_animation (lw->window);
      meta_window_minimize (lw->window);
    }
}

static void
lwin_flag_show (LWin     *lw,
                gboolean *flag)
{
  *flag = FALSE;

  if (!lwin_is_hidden (lw) && lw->expected_minimized && !lw->user_minimized)
    {
      lw->expected_minimized = FALSE;
      meta_window_unminimize (lw->window);
    }
}

/* Brings the stack- and view-hidden state of the windows of @ws in line with
 * its tree: inactive tabs and columns outside the scrolling view are hidden,
 * everything else (also all of floating mode) is shown. @show_only /
 * @hide_only split the work around the geometry step so a window is placed
 * while still minimized and only then shown, and the old ones go last. */
static void
ws_sync_stacks (LWorkspace *ws,
                gboolean    show_only,
                gboolean    hide_only)
{
  GList *l;

  for (l = ws->windows; l; l = l->next)
    {
      LWin *lw = l->data;
      gboolean tab = ws_uses_tree (ws) && layout_tree_is_hidden (ws->tree, lw);
      gboolean off = ws_uses_tree (ws) && layout_tree_is_offscreen (ws->tree, lw);

      if (tab && !lw->hidden_by_stack && !show_only)
        lwin_flag_hide (lw, &lw->hidden_by_stack);
      else if (!tab && lw->hidden_by_stack && !hide_only)
        lwin_flag_show (lw, &lw->hidden_by_stack);

      if (off && !lw->hidden_by_view && !show_only)
        lwin_flag_hide (lw, &lw->hidden_by_view);
      else if (!off && lw->hidden_by_view && !hide_only)
        lwin_flag_show (lw, &lw->hidden_by_view);
    }
}

/* --- switching --------------------------------------------------------- */

/* Focus @monitor without a window, so that commands continue from there. */
static void
focus_windowless (MetaLayoutManager *self,
                  int                monitor)
{
  meta_display_unset_input_focus (self->display,
                                  meta_display_get_current_time_roundtrip (self->display));
  self->explicit_monitor = monitor;
}

/* TRUE if the focused window is one shown on @monitor, managed or not (a
 * dialog, say). */
static gboolean
focus_is_on (MetaLayoutManager *self,
             int                monitor)
{
  MetaWindow *focus = meta_display_get_focus_window (self->display);
  LMonitor *mon = get_monitor (self, monitor);
  LWin *lw;

  if (!focus || !mon ||
      meta_window_get_window_type (focus) == META_WINDOW_DESKTOP)
    return FALSE;

  lw = g_hash_table_lookup (self->windows, focus);
  if (lw)
    return lw->monitor == monitor && lw->workspace == mon->active;

  return meta_window_get_monitor (focus) == monitor;
}

/* Gives the focus to the active workspace of @mon. If there is nothing to
 * focus there the monitor keeps it, rather than whatever Mutter picked from
 * another one. */
static void
focus_workspace_window (MetaLayoutManager *self,
                        LMonitor          *mon)
{
  LWorkspace *ws = g_ptr_array_index (mon->workspaces, mon->active);
  GList *l;

  for (l = ws->windows; l; l = l->next)
    {
      LWin *lw = l->data;

      if (!lw->closing && !lw->user_minimized &&
          !lw->hidden_by_stack && !lw->hidden_by_view)
        {
          self->explicit_monitor = -1;
          meta_window_activate (lw->window,
                                meta_display_get_current_time_roundtrip (self->display));
          return;
        }
    }

  for (guint i = 0; i < self->monitors->len; i++)
    {
      if (g_ptr_array_index (self->monitors, i) == mon)
        focus_windowless (self, i);
    }
}

static int focused_monitor (MetaLayoutManager *self);
static gboolean workspace_has_focusable (LWorkspace *ws);

static gboolean
switch_workspace (MetaLayoutManager *self,
                  int                monitor,
                  int                index)
{
  LMonitor *mon = get_monitor (self, monitor);
  LWorkspace *old_ws, *new_ws;
  gboolean had_focus;
  GList *l;

  meta_plugin_events_emit (META_PLUGIN_EVENT_LAYOUT_CHANGED);

  if (!mon || index < 0 || index >= (int) mon->workspaces->len)
    return FALSE;

  if (index == mon->active)
    return TRUE;

  /* Ask before hiding: Mutter moves the focus off a hidden window. */
  had_focus = focused_monitor (self) == monitor;

  pan_finish (self, monitor);
  old_ws = g_ptr_array_index (mon->workspaces, mon->active);
  new_ws = g_ptr_array_index (mon->workspaces, index);

  for (l = old_ws->windows; l; l = l->next)
    lwin_hide (l->data);

  mon->previous = mon->active;
  mon->active = index;

  for (l = new_ws->windows; l; l = l->next)
    lwin_show (l->data);

  /* No window motion while the workspace changes (the slide is the only
   * animation), including the late rearranges when clients take their size. */
  self->quiet_until = g_get_monotonic_time () + QUIET_AFTER_SWITCH_US;
  self->spring_until = 0;
  self->anim_suppress++;
  arrange_workspace (self, monitor, index);
  self->anim_suppress--;
  /* Switching another monitor to an empty workspace leaves the focus alone. */
  if (had_focus || workspace_has_focusable (new_ws))
    focus_workspace_window (self, mon);
  return TRUE;
}

static int
focused_monitor (MetaLayoutManager *self)
{
  MetaWindow *focus = meta_display_get_focus_window (self->display);
  LWin *lw = focus ? g_hash_table_lookup (self->windows, focus) : NULL;

  if (lw)
    return lw->monitor;

  if (get_monitor (self, self->explicit_monitor))
    return self->explicit_monitor;

  return CLAMP (meta_display_get_current_monitor (self->display),
                0, (int) self->monitors->len - 1);
}

static LWin *
focused_lwin (MetaLayoutManager *self)
{
  MetaWindow *focus = meta_display_get_focus_window (self->display);

  return focus ? g_hash_table_lookup (self->windows, focus) : NULL;
}

/* --- ownership --------------------------------------------------------- */

/* With @focus, @lw is the focused window closing on a scrolling workspace:
 * @focus gets the window that should be focused next (NULL: no opinion). */
static void
lwin_detach (MetaLayoutManager *self,
             LWin              *lw,
             LWin             **focus)
{
  LWorkspace *ws = lwin_workspace (self, lw);
  int monitor = lw->monitor, workspace = lw->workspace;
  gboolean was_active_tab = layout_tree_is_stacked (ws->tree, lw) &&
                            !layout_tree_is_hidden (ws->tree, lw);
  GList *peers = was_active_tab && !focus ?
                 layout_tree_get_stack (ws->tree, lw) : NULL;

  /* Leaving the tree also leaves the stack. The caller decides about
   * visibility again (lwin_assign) or the window goes away. */
  lw->hidden_by_stack = FALSE;
  lw->hidden_by_view = FALSE;

  ws->windows = g_list_remove (ws->windows, lw);
  if (focus)
    {
      gboolean tab = layout_tree_is_stacked (ws->tree, lw);
      LWin *next = layout_tree_close (ws->tree, lw);
      int column = next ? layout_tree_get_column (ws->tree, next, NULL) : -1;
      GList *l;

      /* The most recently focused window of that column, unless a tab took
       * over. */
      for (l = ws->windows; next && !tab && l; l = l->next)
        {
          LWin *other = l->data;

          if (layout_tree_contains (ws->tree, other) &&
              !layout_tree_is_hidden (ws->tree, other) &&
              layout_tree_get_column (ws->tree, other, NULL) == column)
            {
              next = other;
              break;
            }
        }
      *focus = next;
      arrange_workspace (self, monitor, workspace);
    }
  else if (layout_tree_remove (ws->tree, lw))
    arrange_workspace (self, monitor, workspace);

  /* The previous tab took over: give it the focus the window had. */
  if (peers && focused_lwin (self) != NULL)
    {
      GList *l;

      for (l = peers; l; l = l->next)
        {
          LWin *peer = l->data;

          if (peer != lw && layout_tree_contains (ws->tree, peer) &&
              !layout_tree_is_hidden (ws->tree, peer) &&
              !lwin_is_hidden (peer) && !peer->user_minimized)
            {
              meta_window_activate (peer->window,
                                    meta_display_get_current_time_roundtrip (self->display));
              break;
            }
        }
    }
  g_list_free (peers);
}

/* Puts @lw on @workspace of @monitor (its current monitor's active one if
 * @workspace < 0), showing or hiding it accordingly. */
static void
lwin_assign (MetaLayoutManager *self,
             LWin              *lw,
             int                monitor,
             int                workspace)
{
  LMonitor *mon = get_monitor (self, monitor);
  LWorkspace *ws;

  if (!mon)
    return;

  meta_plugin_events_emit (META_PLUGIN_EVENT_LAYOUT_CHANGED);

  if (workspace < 0)
    workspace = mon->active;

  lw->monitor = monitor;
  lw->workspace = workspace;
  ws = lwin_workspace (self, lw);
  ws->windows = g_list_prepend (ws->windows, lw);

  if (workspace == mon->active)
    lwin_show (lw);
  else
    lwin_hide (lw);

  lwin_tree_add (self, lw);

  if (ws_uses_tree (ws))
    arrange_workspace (self, monitor, workspace);
  else if (lw->was_tiled)
    restore_float_rect (lw);
}

static void
on_minimized_changed (MetaWindow *window,
                      GParamSpec *pspec,
                      LWin       *lw)
{
  MetaLayoutManager *self = lw->manager;
  gboolean minimized = window_is_minimized (window);

  /* A change we made ourselves. */
  if (minimized == lw->expected_minimized)
    return;

  lw->expected_minimized = minimized;

  if (!minimized && (lw->hidden_by_stack || lw->hidden_by_view) &&
      !lw->hidden_by_layout)
    {
      /* Alt-tab, focus movement or a client activated an inactive tab or a
       * column outside the view: it becomes the tab / the view pans to it. */
      LWorkspace *ws = lwin_workspace (self, lw);

      layout_tree_stack_activate (ws->tree, lw);
      ws_prepare_tree (self, lw->monitor, ws);
      layout_tree_scroll_to (ws->tree, lw, FALSE);
      arrange_workspace (self, lw->monitor, lw->workspace);
      return;
    }

  if (minimized)
    {
      LWorkspace *ws = lwin_workspace (self, lw);
      LMonitor *mon = get_monitor (self, lw->monitor);
      MetaWindow *focus = meta_display_get_focus_window (self->display);
      /* Mutter only moves the focus once it hides the window, so it is still
       * on the window (or its dialog) here. */
      gboolean had_focus = mon && lw->workspace == mon->active && focus &&
        (focus == window ||
         meta_window_is_ancestor_of_transient (window, focus));

      lw->user_minimized = TRUE;
      if (layout_tree_remove (ws->tree, lw))
        arrange_workspace (self, lw->monitor, lw->workspace);
      /* Choose before Mutter does: it could pick another monitor's window. */
      if (had_focus)
        focus_workspace_window (self, mon);
      return;
    }

  lw->user_minimized = FALSE;
  lwin_tree_add (self, lw);
  if (!lw->hidden_by_layout)
    arrange_workspace (self, lw->monitor, lw->workspace);

  /* Something (alt-tab, xdg-activation, a notification…) brought a window of
   * an inactive virtual workspace back: follow it there. */
  if (lw->hidden_by_layout)
    switch_workspace (self, lw->monitor, lw->workspace);
}

static void
record_float_rect (MetaWindow *window,
                   LWin       *lw)
{
  /* Tiled rects are not the window's own choice. The signals arrive after the
   * client acks the configure, so this has to depend on state, not timing. */
  if (meta_window_is_fullscreen (window) ||
      meta_window_is_maximized (window) ||
      lwin_is_hidden (lw) || window_is_minimized (window) ||
      lwin_tiled (lw->manager, lw))
    return;

  meta_window_get_frame_rect (window, &lw->float_rect);
  lw->has_float_rect = TRUE;
}

static void
on_window_geometry_changed (MetaWindow *window,
                            LWin       *lw)
{
  record_float_rect (window, lw);
  lwin_unlearn (lw);
  watchdog_kick (lw->manager);
}

/* Leaving maximized/fullscreen: Mutter restores the old size on its own and
 * nothing else would ask the layout to place the window again. */
static void
on_window_state_changed (MetaWindow *window,
                         GParamSpec *pspec,
                         LWin       *lw)
{
  if (arranging > 0 || lwin_is_hidden (lw) ||
      meta_window_is_fullscreen (window) || meta_window_is_maximized (window))
    return;

  if (lwin_tiled (lw->manager, lw))
    arrange_workspace (lw->manager, lw->monitor, lw->workspace);
}

static void
on_window_unmanaged (MetaWindow *window,
                     LWin       *lw)
{
  MetaLayoutManager *self = lw->manager;
  LWin *next = NULL;
  gboolean closing_focus = self->closing_focus == lw;
  gboolean scrolling = lwin_tiled (self, lw) &&
    lwin_workspace (self, lw)->mode == META_LAYOUT_MODE_SCROLLING;
  int monitor = lw->monitor;

  self->spring_until = g_get_monotonic_time () + SPRING_WINDOW_US;
  if (closing_focus)
    self->closing_focus = NULL;
  lwin_detach (self, lw,
               closing_focus && scrolling ? &next : NULL);
  watchdog_kick (self);
  g_hash_table_remove (self->windows, window);

  if (closing_focus)
    {
      LMonitor *mon = get_monitor (self, monitor);

      /* The focus stays on this monitor, whatever Mutter picked. */
      if (next)
        activate_lwin (self, next);
      else if (mon && !focus_is_on (self, monitor))
        focus_workspace_window (self, mon);

      /* No notify if Mutter had picked the same window: record it anyway. */
      on_focus_window_changed (self->display, NULL, self);
    }
}

static void
on_window_unmanaging (MetaWindow *window,
                      LWin       *lw)
{
  LMonitor *mon = get_monitor (lw->manager, lw->monitor);
  MetaWindowActor *actor =
    META_WINDOW_ACTOR (meta_window_get_compositor_private (window));

  lw->closing = TRUE;

  /* Mutter is about to hand the focus to the most recently used window, on
   * any monitor. We choose instead, once this one has left. */
  if (window == meta_display_get_focus_window (lw->manager->display))
    lw->manager->closing_focus = lw;

  /* The destroy effect needs the real window. */
  if (mon && mon->pan && actor)
    layout_pan_remove (mon->pan, actor);
}

static void
lwin_free (LWin *lw)
{
  if (lw->unmanaging_id)
    g_signal_handler_disconnect (lw->window, lw->unmanaging_id);
  if (lw->minimized_id)
    g_signal_handler_disconnect (lw->window, lw->minimized_id);
  if (lw->unmanaged_id)
    g_signal_handler_disconnect (lw->window, lw->unmanaged_id);
  if (lw->position_id)
    g_signal_handler_disconnect (lw->window, lw->position_id);
  if (lw->size_id)
    g_signal_handler_disconnect (lw->window, lw->size_id);
  if (lw->max_h_id)
    g_signal_handler_disconnect (lw->window, lw->max_h_id);
  if (lw->max_v_id)
    g_signal_handler_disconnect (lw->window, lw->max_v_id);
  if (lw->full_id)
    g_signal_handler_disconnect (lw->window, lw->full_id);
  g_free (lw->stack_id);
  g_free (lw);
}

static void on_other_unmanaging (MetaWindow *window, MetaLayoutManager *self);
static void on_other_unmanaged (MetaWindow *window, MetaLayoutManager *self);

void
meta_layout_manager_window_mapped (MetaLayoutManager *self,
                                   MetaWindow        *window)
{
  LWin *lw;
  int monitor;

  if (g_hash_table_contains (self->windows, window))
    return;

  if (!is_eligible (window))
    {
      if (!g_signal_handler_find (window, G_SIGNAL_MATCH_FUNC, 0, 0, NULL,
                                  on_other_unmanaging, NULL))
        {
          g_signal_connect (window, "unmanaging",
                            G_CALLBACK (on_other_unmanaging), self);
          g_signal_connect (window, "unmanaged",
                            G_CALLBACK (on_other_unmanaged), self);
        }
      return;
    }

  monitor = CLAMP (meta_window_get_monitor (window), 0, (int) self->monitors->len - 1);

  lw = g_new0 (LWin, 1);
  lw->manager = self;
  lw->window = window;
  lw->expected_minimized = window_is_minimized (window);
  lw->user_minimized = lw->expected_minimized;
  g_hash_table_insert (self->windows, window, lw);
  self->spring_until = g_get_monotonic_time () + SPRING_WINDOW_US;

  /* Present on every Mutter workspace so Mutter's own workspace switching
   * can never hide it; visibility is ours to manage. */
  meta_window_stick (window);

  lw->minimized_id = g_signal_connect (window, "notify::minimized",
                                       G_CALLBACK (on_minimized_changed), lw);
  lw->unmanaging_id = g_signal_connect (window, "unmanaging",
                                        G_CALLBACK (on_window_unmanaging), lw);
  lw->unmanaged_id = g_signal_connect (window, "unmanaged",
                                       G_CALLBACK (on_window_unmanaged), lw);

  lw->position_id = g_signal_connect (window, "position-changed",
                                      G_CALLBACK (on_window_geometry_changed), lw);
  lw->size_id = g_signal_connect (window, "size-changed",
                                  G_CALLBACK (on_window_geometry_changed), lw);
  lw->max_h_id = g_signal_connect (window, "notify::maximized-horizontally",
                                   G_CALLBACK (on_window_state_changed), lw);
  lw->max_v_id = g_signal_connect (window, "notify::maximized-vertically",
                                   G_CALLBACK (on_window_state_changed), lw);
  lw->full_id = g_signal_connect (window, "notify::fullscreen",
                                  G_CALLBACK (on_window_state_changed), lw);
  record_float_rect (window, lw);

  /* Can't be sized by us: keep it out of the tree. meta_window_allows_resize()
   * is FALSE for any maximized/fullscreen window, which is how many clients
   * (kitty, firefox...) map, so that state must not count against it; the
   * arrange step unmaximizes tiled windows. */
  if (!meta_window_allows_resize (window) &&
      !meta_window_is_maximized (window) && !meta_window_is_fullscreen (window))
    lw->floating = TRUE;

  /* Rules: the first match setting a field wins for that field. */
  {
    int rule_ws = -1;
    guint i;

    for (i = 0; i < self->rules->len; i++)
      {
        LRule *r = g_ptr_array_index (self->rules, i);

        if (!rule_matches (r, window))
          continue;
        if (r->floating >= 0 && !lw->rule_floating_set)
          {
            lw->floating = r->floating;
            lw->rule_floating_set = TRUE;
          }
        if (r->workspace >= 0 && rule_ws < 0)
          rule_ws = r->workspace;
        if (r->stack && !lw->stack_id)
          lw->stack_id = g_strdup (r->stack);
      }

    if (rule_ws >= (int) get_monitor (self, monitor)->workspaces->len)
      rule_ws = -1;

    lwin_assign (self, lw, monitor, rule_ws);
  }

  lw->placed = TRUE;
}

/* TRUE when @window was just put in a tiling tree on a visible workspace, so
 * its client is about to be resized. */
gboolean
meta_layout_manager_window_awaiting_placement (MetaLayoutManager *self,
                                               MetaWindow        *window)
{
  LWin *lw = g_hash_table_lookup (self->windows, window);

  return lw && !lwin_is_hidden (lw) && lwin_tiled (self, lw);
}

/* --- display / monitor signals ----------------------------------------- */

static void
on_focus_window_changed (MetaDisplay       *display,
                         GParamSpec        *pspec,
                         MetaLayoutManager *self)
{
  MetaWindow *focus = meta_display_get_focus_window (display);
  LWin *lw = focus ? g_hash_table_lookup (self->windows, focus) : NULL;
  LWorkspace *ws;

  /* A closing window's successor is not chosen by Mutter, see
   * on_window_unmanaging(). */
  if (!lw || self->closing_focus)
    return;

  self->explicit_monitor = -1;

  /* Most recently focused first. */
  ws = lwin_workspace (self, lw);
  ws->windows = g_list_remove (ws->windows, lw);
  ws->windows = g_list_prepend (ws->windows, lw);

  if (ws->mode == META_LAYOUT_MODE_SCROLLING)
    layout_tree_note_focus (ws->tree, lw);

  /* Scrolling: the view follows the focus. Only pan when the window is not
   * already fully in view, so that focus changes in view are free. */
  if (ws->mode == META_LAYOUT_MODE_SCROLLING &&
      layout_tree_contains (ws->tree, lw) && !lw->hidden_by_layout)
    {
      ws_prepare_tree (self, lw->monitor, ws);
      layout_tree_scroll_to (ws->tree, lw, FALSE);
      arrange_workspace (self, lw->monitor, lw->workspace);
    }
}

static void
on_window_entered_monitor (MetaDisplay       *display,
                           int                monitor,
                           MetaWindow        *window,
                           MetaLayoutManager *self)
{
  LWin *lw = g_hash_table_lookup (self->windows, window);

  if (!lw || lw->monitor == monitor || !get_monitor (self, monitor))
    return;

  /* Dragged (or otherwise moved) to another monitor: it joins that monitor's
   * active workspace. */
  lwin_detach (self, lw, NULL);
  lwin_assign (self, lw, monitor, -1);
}

static void
rebuild_monitors (MetaLayoutManager *self)
{
  int n = MAX (meta_display_get_n_monitors (self->display), 1);
  GHashTableIter iter;
  gpointer value;

  while ((int) self->monitors->len < n)
    g_ptr_array_add (self->monitors, lmonitor_new (self->n_workspaces, self->default_mode));

  if ((int) self->monitors->len == n)
    return;

  /* Monitors went away: their windows move to the last remaining monitor. */
  g_hash_table_iter_init (&iter, self->windows);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      LWin *lw = value;

      if (lw->monitor >= n)
        {
          lwin_detach (self, lw, NULL);
          lwin_assign (self, lw, n - 1, -1);
        }
    }

  g_ptr_array_set_size (self->monitors, n);
}

static void
on_monitors_changed (MetaMonitorManager *manager,
                     MetaLayoutManager  *self)
{
  rebuild_monitors (self);
  arrange_all (self);
}

static void
on_workareas_changed (MetaDisplay       *display,
                      MetaLayoutManager *self)
{
  arrange_all (self);
}


/* --- slide animation --------------------------------------------------- */

/* Scrolling workspaces pan sideways, so a monitor that has one stacks all its
 * workspaces vertically: Up is the previous workspace, Down the next. It is
 * one choice per monitor, so that the way back is the way you came even when
 * the workspaces differ in mode. */
static gboolean
monitor_is_vertical (MetaLayoutManager *self,
                     int                monitor)
{
  LMonitor *mon = get_monitor (self, monitor);
  guint i;

  if (!mon)
    return FALSE;

  for (i = 0; i < mon->workspaces->len; i++)
    {
      LWorkspace *ws = g_ptr_array_index (mon->workspaces, i);

      if (ws->mode == META_LAYOUT_MODE_SCROLLING)
        return TRUE;
    }

  return FALSE;
}

static LayoutWorkspaceAxis
workspace_axis (MetaLayoutManager *self,
                int                monitor)
{
  return monitor_is_vertical (self, monitor) ? LAYOUT_WS_AXIS_VERTICAL
                                             : self->ws_axis;
}

/* The distance between two panels of the slide. */
static float
grab_span (const LGrab *g)
{
  return g->vertical ? g->rect.height : g->rect.width;
}

static void
grab_place_panel (LGrab *g,
                  int    i,
                  float  offset)
{
  float pos = (i - 1) * grab_span (g) + offset;

  clutter_actor_set_translation (g->panels[i],
                                 g->vertical ? 0 : pos,
                                 g->vertical ? pos : 0, 0);
}

static void
grab_read_offset (LGrab *g,
                  float *offset)
{
  float x = 0, y = 0;

  clutter_actor_get_translation (g->panels[1], &x, &y, NULL);
  *offset = g->vertical ? y : x;
}

static gboolean
resolve_step (MetaLayoutManager *self,
              int                monitor,
              int                step,
              int               *out)
{
  LMonitor *mon = get_monitor (self, monitor);
  int n, target;

  if (!mon)
    return FALSE;

  n = mon->workspaces->len;
  target = mon->active + step;

  if (target < 0 || target >= n)
    {
      if (!self->wrap || n <= 1)
        return FALSE;
      target = ((target % n) + n) % n;
    }

  *out = target;
  return TRUE;
}

static void
grab_release (MetaLayoutManager *self)
{
  LGrab *g = &self->grab;
  GList *l, *hidden;
  ClutterActor *clip;

  if (!g->active)
    return;

  hidden = g->hidden;
  clip = g->clip;

  /* Reset first: destroying the panels stops their transitions, whose
   * completion callback would re-enter here via grab_finish(). */
  memset (g, 0, sizeof (*g));

  for (l = hidden; l; l = l->next)
    {
      MetaWindowActor *actor = l->data;
      LWin *lw;

      /* Weak pointers nulled by the actor going away are left in place. */
      if (!actor)
        continue;

      lw = g_hash_table_lookup (self->windows,
                                meta_window_actor_get_meta_window (actor));
      if (lw && !lwin_is_hidden (lw) && !window_is_minimized (lw->window))
        clutter_actor_show (CLUTTER_ACTOR (actor));
      g_object_remove_weak_pointer (G_OBJECT (actor), (gpointer *) &l->data);
    }
  g_list_free (hidden);
  tabbars_set_visible (self, TRUE);

  if (clip)
    clutter_actor_destroy (clip);
}

static LWin    *workspace_entry  (MetaLayoutManager *self, int monitor,
                                  LWorkspace *ws, LayoutDirection dir, int cross_pos);

/* Complete the running slide at once: switch the real windows (and focus the
 * entry window of a focus spill), then drop the overlay. */
static void
grab_finish (MetaLayoutManager *self)
{
  LGrab *g = &self->grab;
  int monitor = g->monitor, target = g->target;
  int focus_dir = g->focus_dir, focus_cross = g->focus_cross;
  if (!g->active)
    return;

  if (target >= 0 && switch_workspace (self, monitor, target))
    {
      if (focus_dir >= 0)
        {
          LMonitor *mon = get_monitor (self, monitor);
          LWin *entry = workspace_entry (self, monitor,
                                         g_ptr_array_index (mon->workspaces, target),
                                         focus_dir, focus_cross);

          if (entry)
            activate_lwin (self, entry);
        }
    }
  grab_release (self);
}

static void
on_slide_done (ClutterActor *panel,
               gboolean      is_finished,
               gpointer      user_data)
{
  MetaLayoutManager *self = user_data;

  /* Stale callback of a slide that was re-grabbed or released meanwhile */
  if (!self->grab.active || !self->grab.running)
    return;

  /* Switch the real windows first, then drop the overlay in the same main
   * loop iteration so nothing flashes. */
  grab_finish (self);
}

static void
slide_run (MetaLayoutManager *self,
           int                target,
           float              velocity)
{
  LGrab *g = &self->grab;
  LMonitor *mon = get_monitor (self, g->monitor);
  int direction = 0, i;
  float width = grab_span (g), final_offset, remaining;
  unsigned int duration;

  if (target >= 0 && g->force_dir != 0)
    {
      direction = g->force_dir;
    }
  else if (target >= 0)
    {
      /* Which side does the target lie on? (wrap makes this non-numeric) */
      int n = mon->workspaces->len, d = target - mon->active;

      if (d == 1 || d == -(n - 1))
        direction = 1;
      else if (d == -1 || d == n - 1)
        direction = -1;
    }

  g->target = direction != 0 ? target : -1;
  g->direction = direction;
  final_offset = -direction * width;
  remaining = fabsf (final_offset - g->offset) / width;
  g->running = TRUE;

  duration = (unsigned int) (remaining * 250);
  /* Continue at the release speed: OUT_CUBIC starts three times faster than
   * its average speed, so duration = 3 * distance / velocity. */
  if (direction != 0 && velocity > 0.2f)
    duration = (unsigned int) (3 * remaining * width / velocity);
  duration = CLAMP (duration, layout_anim_slide_min (), layout_anim_slide_max ());

  /* Panels 0 and 2 just follow; the middle one reports completion and goes
   * last: with animations disabled the helper finishes synchronously and the
   * callback releases (destroys) the panels. */
  layout_anim_spring_no_overshoot (TRUE);
  for (i = 0; i < GRAB_PANELS; i++)
    {
      int p = (i + 2) % GRAB_PANELS; /* 2, 0, 1 */

      layout_anim_actor_to (g->panels[p],
                            direction != 0 ? CLUTTER_EASE_OUT_CUBIC : CLUTTER_EASE_OUT_QUAD,
                            duration,
                            p == 1 ? on_slide_done : NULL, self,
                            g->vertical ? "translation-y" : "translation-x",
                            (p - 1) * width + final_offset,
                            NULL);
    }
  layout_anim_spring_no_overshoot (FALSE);
}

static gboolean
grab_begin_internal (MetaLayoutManager *self,
                     int                want_monitor,
                     int                jump_target,
                     int                jump_dir)
{
  LGrab *g = &self->grab;
  MetaCompositor *compositor = meta_display_get_compositor (self->display);
  ClutterActor *stage = CLUTTER_ACTOR (meta_compositor_get_stage (compositor));
  int monitor;
  LMonitor *mon;
  int target_ws[GRAB_PANELS];
  int step, i;
  float carry = 0;
  GList *l;

  if (g->active)
    {
      /* A new drag while a commit/cancel slide runs: finish that switch and
       * pick the content up where it visually is, so nothing snaps. */
      float live = 0;
      int pending = g->target, d = g->direction;
      float width = grab_span (g);

      if (!g->running)
        return FALSE;

      grab_read_offset (g, &live);
      g->running = FALSE;
      grab_finish (self);
      if (pending >= 0)
        live += d * width;
      carry = live;
    }

  monitor = want_monitor >= 0 ? want_monitor : focused_monitor (self);
  mon = get_monitor (self, monitor);
  if (!mon)
    return FALSE;

  pan_finish (self, monitor);

  /* The clones do not show tab bars; hide them while the slide runs. */
  tabbars_set_visible (self, FALSE);

  memset (g, 0, sizeof (*g));
  g->active = TRUE;
  g->monitor = monitor;
  g->vertical = monitor_is_vertical (self, monitor);
  g->target = -1;
  g->focus_dir = -1;
  g->base = carry;
  g->offset = carry;
  meta_display_get_monitor_geometry (self->display, monitor, &g->rect);

  g->clip = clutter_actor_new ();
  clutter_actor_set_position (g->clip, g->rect.x, g->rect.y);
  clutter_actor_set_size (g->clip, g->rect.width, g->rect.height);
  clutter_actor_set_clip_to_allocation (g->clip, TRUE);
  clutter_actor_add_child (stage, g->clip);

  for (i = 0; i < GRAB_PANELS; i++)
    {
      step = i - 1;
      target_ws[i] = -1;
      if (step == 0)
        target_ws[i] = mon->active;
      else if (jump_dir != 0)
        target_ws[i] = step == jump_dir ? jump_target : -1;
      else
        resolve_step (self, monitor, step, &target_ws[i]);

      g->panels[i] = clutter_actor_new ();
      clutter_actor_set_size (g->panels[i], g->rect.width, g->rect.height);
      grab_place_panel (g, i, carry);
      clutter_actor_add_child (g->clip, g->panels[i]);
    }

  /* Bottom to top, so clones keep the stacking order. */
  for (l = meta_compositor_get_window_actors (compositor); l; l = l->next)
    {
      MetaWindowActor *actor = l->data;
      LWin *lw = g_hash_table_lookup (self->windows,
                                      meta_window_actor_get_meta_window (actor));
      float x, y;

      if (!lw || lw->monitor != monitor || lw->user_minimized ||
          lw->hidden_by_stack || lw->hidden_by_view)
        continue;

      for (i = 0; i < GRAB_PANELS; i++)
        {
          ClutterActor *clone;

          if (target_ws[i] != lw->workspace)
            continue;

          clone = clutter_clone_new (CLUTTER_ACTOR (actor));
          clutter_actor_get_position (CLUTTER_ACTOR (actor), &x, &y);
          clutter_actor_set_position (clone, x - g->rect.x, y - g->rect.y);
          clutter_actor_add_child (g->panels[i], clone);

          if (i == 1 && clutter_actor_is_visible (CLUTTER_ACTOR (actor)))
            {
              clutter_actor_hide (CLUTTER_ACTOR (actor));
              g->hidden = g_list_prepend (g->hidden, actor);
              g_object_add_weak_pointer (G_OBJECT (actor),
                                         (gpointer *) &g->hidden->data);
            }
        }
    }

  return TRUE;
}

static int
pointer_monitor (MetaLayoutManager *self)
{
  return CLAMP (meta_display_get_current_monitor (self->display),
                0, (int) self->monitors->len - 1);
}

gboolean
meta_layout_manager_grab_is_vertical (MetaLayoutManager *self)
{
  return monitor_is_vertical (self, pointer_monitor (self));
}

gboolean
meta_layout_manager_grab_begin (MetaLayoutManager *self)
{
  /* A swipe acts on the monitor the pointer is on, not on where keyboard
   * focus happens to be: with an empty workspace there, Mutter focuses a
   * window of another monitor, which must not be the one that slides. */
  return grab_begin_internal (self, pointer_monitor (self), -1, 0);
}

/* Animated slide to @target (any workspace of the focused monitor) on the
 * side given by @direction (-1 / 1). Returns FALSE if it can't slide. */
static gboolean
slide_to (MetaLayoutManager *self,
          int                target,
          int                direction)
{
  if (!layout_anim_enabled () || direction == 0 ||
      !grab_begin_internal (self, focused_monitor (self), target, direction))
    return FALSE;

  self->grab.force_dir = direction;
  self->grab.focus_dir = -1;
  slide_run (self, target, 0);
  return TRUE;
}

void
meta_layout_manager_grab_update (MetaLayoutManager *self,
                                 float              offset)
{
  LGrab *g = &self->grab;
  int target, i;

  if (!g->active || g->running)
    return;

  offset += g->base;

  /* Rubber band where there is no workspace to go to. */
  if (!resolve_step (self, g->monitor, offset > 0 ? -1 : 1, &target))
    offset *= 0.25f;

  g->offset = offset;
  for (i = 0; i < GRAB_PANELS; i++)
    grab_place_panel (g, i, offset);
}

void
meta_layout_manager_grab_end (MetaLayoutManager *self,
                              int                direction,
                              float              velocity)
{
  LGrab *g = &self->grab;
  int target = -1;

  if (!g->active || g->running)
    return;

  if (direction != 0)
    resolve_step (self, g->monitor, direction, &target);

  slide_run (self, target, velocity);
}

/* --- commands ---------------------------------------------------------- */

gboolean
meta_layout_manager_workspace (MetaLayoutManager *self,
                               int                index)
{
  int monitor = focused_monitor (self);
  LMonitor *mon = get_monitor (self, monitor);

  if (self->grab.active)
    grab_finish (self);

  if (mon && index >= 0 && index < (int) mon->workspaces->len &&
      index != mon->active && slide_to (self, index, index > mon->active ? 1 : -1))
    return TRUE;

  return switch_workspace (self, monitor, index);
}

/* Switch the focused monitor back to the workspace it showed before its
 * last switch. FALSE if there is none yet. */
gboolean
meta_layout_manager_workspace_back_and_forth (MetaLayoutManager *self)
{
  LMonitor *mon = get_monitor (self, focused_monitor (self));

  if (!mon || mon->previous < 0 ||
      mon->previous >= (int) mon->workspaces->len ||
      mon->previous == mon->active)
    return FALSE;

  return meta_layout_manager_workspace (self, mon->previous);
}

gboolean
meta_layout_manager_workspace_step (MetaLayoutManager *self,
                                    int                step)
{
  int monitor = focused_monitor (self);
  int target;

  if (!resolve_step (self, monitor, step, &target))
    return FALSE;

  /* A slide in progress is cut short. */
  if (self->grab.active)
    {
      grab_finish (self);
      if (!resolve_step (self, monitor, step, &target))
        return FALSE;
    }

  if ((step == 1 || step == -1) && layout_anim_enabled () &&
      grab_begin_internal (self, monitor, -1, 0))
    {
      meta_layout_manager_grab_end (self, step, 0);
      return TRUE;
    }

  return switch_workspace (self, monitor, target);
}

gboolean
meta_layout_manager_move_window_to_workspace (MetaLayoutManager *self,
                                              int                index,
                                              gboolean           follow)
{
  LWin *lw = focused_lwin (self);
  LMonitor *mon;

  if (!lw)
    return FALSE;

  mon = get_monitor (self, lw->monitor);
  if (index < 0 || index >= (int) mon->workspaces->len)
    return FALSE;

  if (index != lw->workspace)
    {
      int monitor = lw->monitor;

      lwin_detach (self, lw, NULL);
      lwin_assign (self, lw, monitor, index);

      if (follow)
        switch_workspace (self, monitor, index);
      else
        focus_workspace_window (self, mon);
    }

  return TRUE;
}

gboolean
meta_layout_manager_move_window_to_workspace_step (MetaLayoutManager *self,
                                                   int                step,
                                                   gboolean           follow)
{
  LWin *lw = focused_lwin (self);
  int target;

  return lw && resolve_step (self, lw->monitor, step, &target) &&
         meta_layout_manager_move_window_to_workspace (self, target, follow);
}

gboolean
meta_layout_manager_set_wrap (MetaLayoutManager *self,
                              gboolean           wrap)
{
  self->wrap = wrap;
  return TRUE;
}

static gboolean
get_work_area_for (MetaLayoutManager *self,
                   int                monitor,
                   MtkRectangle      *area)
{
  MetaWorkspaceManager *wm = meta_display_get_workspace_manager (self->display);
  MetaWorkspace *ws = meta_workspace_manager_get_active_workspace (wm);

  if (!get_monitor (self, monitor) || !ws)
    return FALSE;

  meta_workspace_get_work_area_for_monitor (ws, monitor, area);
  return TRUE;
}

gboolean
meta_layout_manager_get_work_area (MetaLayoutManager *self,
                                   int                monitor,
                                   MtkRectangle      *area)
{
  return get_work_area_for (self, monitor, area);
}

gboolean
meta_layout_manager_get_float_rect (MetaLayoutManager *self,
                                    MetaWindow        *window,
                                    MtkRectangle      *rect)
{
  LWin *lw = g_hash_table_lookup (self->windows, window);

  if (!lw || !lw->has_float_rect)
    return FALSE;

  *rect = lw->float_rect;
  return TRUE;
}

gboolean
meta_layout_manager_set_mode (MetaLayoutManager *self,
                              MetaLayoutMode     mode)
{
  int monitor = focused_monitor (self);
  LMonitor *mon = get_monitor (self, monitor);
  LWorkspace *ws;
  GList *l;

  if (!mon)
    return FALSE;

  ws = g_ptr_array_index (mon->workspaces, mon->active);
  if (ws->mode == mode)
    return TRUE;

  ws->mode = mode;
  meta_plugin_events_emit (META_PLUGIN_EVENT_LAYOUT_CHANGED);

  if (mode != META_LAYOUT_MODE_FLOATING)
    {
      /* Windows opened or un-floated meanwhile are already in the tree. */
      arrange_workspace (self, monitor, mon->active);
    }
  else
    {
      /* Every tab is a window of its own again. */
      ws_sync_stacks (ws, FALSE, FALSE);
      tabbars_clear (self, monitor);
      for (l = ws->windows; l; l = l->next)
        {
          LWin *lw = l->data;

          if (lw->was_tiled)
            restore_float_rect (lw);
        }
    }

  return TRUE;
}

gboolean
meta_layout_manager_toggle_mode (MetaLayoutManager *self)
{
  LMonitor *mon = get_monitor (self, focused_monitor (self));
  LWorkspace *ws;

  if (!mon)
    return FALSE;

  ws = g_ptr_array_index (mon->workspaces, mon->active);
  return meta_layout_manager_set_mode (self,
                                       ws_uses_tree (ws) ?
                                       META_LAYOUT_MODE_FLOATING :
                                       META_LAYOUT_MODE_TILING);
}

static gboolean
lwin_set_floating (MetaLayoutManager *self,
                   LWin              *lw,
                   gboolean           floating)
{
  LWorkspace *ws = lwin_workspace (self, lw);

  meta_plugin_events_emit (META_PLUGIN_EVENT_LAYOUT_CHANGED);

  if (lw->floating == floating)
    return TRUE;

  if (!floating)
    {
      lw->floating = FALSE;
      lwin_tree_add (self, lw);
      arrange_workspace (self, lw->monitor, lw->workspace);
    }
  else
    {
      lw->floating = TRUE;
      if (layout_tree_remove (ws->tree, lw))
        arrange_workspace (self, lw->monitor, lw->workspace);
      if (lw->was_tiled)
        restore_float_rect (lw);
      meta_window_raise (lw->window);
    }

  return TRUE;
}

gboolean
meta_layout_manager_toggle_floating (MetaLayoutManager *self)
{
  LWin *lw = focused_lwin (self);

  return lw && lwin_set_floating (self, lw, !lw->floating);
}

gboolean
meta_layout_manager_set_window_floating (MetaLayoutManager *self,
                                         MetaWindow        *window,
                                         gboolean           floating)
{
  LWin *lw = g_hash_table_lookup (self->windows, window);

  return lw && lwin_set_floating (self, lw, floating);
}

gboolean
meta_layout_manager_workspace_on (MetaLayoutManager *self,
                                  int                monitor,
                                  int                index)
{
  LMonitor *mon = get_monitor (self, monitor);

  if (!mon || index < 0 || index >= (int) mon->workspaces->len)
    return FALSE;

  if (monitor == focused_monitor (self))
    return meta_layout_manager_workspace (self, index);

  return switch_workspace (self, monitor, index);
}

/* @monitor < 0 keeps the window's monitor. */
gboolean
meta_layout_manager_move_window_to (MetaLayoutManager *self,
                                    MetaWindow        *window,
                                    int                monitor,
                                    int                index,
                                    gboolean           follow)
{
  LWin *lw = g_hash_table_lookup (self->windows, window);
  LMonitor *mon;

  if (!lw)
    return FALSE;

  if (monitor < 0)
    monitor = lw->monitor;
  mon = get_monitor (self, monitor);
  if (!mon || index < 0 || index >= (int) mon->workspaces->len)
    return FALSE;

  if (monitor != lw->monitor || index != lw->workspace)
    {
      lwin_detach (self, lw, NULL);
      lwin_assign (self, lw, monitor, index);
    }

  if (follow)
    {
      switch_workspace (self, monitor, index);
      meta_window_activate (window,
                            meta_display_get_current_time_roundtrip (self->display));
    }
  else
    focus_workspace_window (self, mon);

  return TRUE;
}

/* --- directional focus ------------------------------------------------- */

static gboolean
lwin_focusable (LWin *lw)
{
  return !lw->user_minimized && !lw->hidden_by_stack && !lw->hidden_by_view;
}

/* Frame rects of the focusable windows of @ws. */
static GArray *
workspace_rects (LWorkspace *ws)
{
  GArray *rects = g_array_new (FALSE, FALSE, sizeof (LayoutFocusRect));
  GList *l;

  for (l = ws->windows; l; l = l->next)
    {
      LWin *lw = l->data;
      LayoutFocusRect fr;
      MtkRectangle r;

      if (!lwin_focusable (lw))
        continue;

      meta_window_get_frame_rect (lw->window, &r);
      fr.window = lw;
      fr.rect = (LayoutRect) { r.x, r.y, r.width, r.height };
      g_array_append_val (rects, fr);
    }

  return rects;
}

static void
activate_lwin (MetaLayoutManager *self,
               LWin              *lw)
{
  meta_window_activate (lw->window,
                        meta_display_get_current_time_roundtrip (self->display));
}

/* The window of @ws to land on when entering it while moving in @dir. */
static LWin *
workspace_entry (MetaLayoutManager *self,
                 int                monitor,
                 LWorkspace        *ws,
                 LayoutDirection    dir,
                 int                cross_pos)
{
  LWin *lw = NULL;

  /* Coming from above or below, a scrolling workspace keeps its own column
   * (switching already focused it). */
  if (ws->mode == META_LAYOUT_MODE_SCROLLING &&
      (dir == LAYOUT_DIR_UP || dir == LAYOUT_DIR_DOWN))
    return NULL;

  if (ws_uses_tree (ws) &&
      layout_tree_get_n_windows (ws->tree) > 0)
    {
      ws_prepare_tree (self, monitor, ws);
      lw = layout_tree_entry_leaf (ws->tree, dir, cross_pos);
    }

  if (!lw)
    {
      g_autoptr (GArray) rects = workspace_rects (ws);

      lw = layout_focus_floating_entry ((LayoutFocusRect *) rects->data,
                                        rects->len, dir, cross_pos);
    }

  return lw;
}

gboolean
meta_layout_manager_focus_direction (MetaLayoutManager *self,
                                     int                dir)
{
  LWin *lw = focused_lwin (self);
  LMonitor *mon;
  LWorkspace *ws;
  LWin *target = NULL;
  MtkRectangle fr;
  LayoutRect from;
  gboolean *non_empty;
  int monitor, cur_ws, target_ws, i, cross;

  if (lw)
    {
      monitor = lw->monitor;
      cur_ws = lw->workspace;
    }
  else
    {
      /* Nothing focused (empty workspace): continue from the monitor. */
      monitor = focused_monitor (self);
      if (!get_monitor (self, monitor))
        return FALSE;
      cur_ws = ((LMonitor *) get_monitor (self, monitor))->active;
    }

  mon = get_monitor (self, monitor);
  ws = g_ptr_array_index (mon->workspaces, cur_ws);

  /* 1. Within the workspace. */
  if (!lw)
    target = NULL;
  else if (ws_uses_tree (ws) && layout_tree_contains (ws->tree, lw))
    {
      ws_prepare_tree (self, lw->monitor, ws);

      /* Inside a stack left/right walk the tabs; at either end fall through
       * to the neighbour search like any other tile. */
      if (layout_tree_is_stacked (ws->tree, lw) &&
          (dir == LAYOUT_DIR_LEFT || dir == LAYOUT_DIR_RIGHT))
        {
          GList *tabs = layout_tree_get_stack (ws->tree, lw);
          GList *at = g_list_find (tabs, lw);
          GList *next = at ? (dir == LAYOUT_DIR_LEFT ? at->prev : at->next) : NULL;
          LWin *tab = next ? next->data : NULL;

          g_list_free (tabs);
          if (tab && layout_tree_stack_activate (ws->tree, tab))
            return stack_changed (self, lw, tab);
        }

      target = layout_tree_neighbor (ws->tree, lw, dir);
    }
  else
    {
      g_autoptr (GArray) rects = workspace_rects (ws);

      target = layout_focus_floating_neighbor ((LayoutFocusRect *) rects->data,
                                               rects->len, lw, dir);
    }

  if (target)
    {
      activate_lwin (self, target);
      return TRUE;
    }

  /* 2. At the edge: spill to the neighbouring workspace of this monitor. */
  non_empty = g_new0 (gboolean, mon->workspaces->len);
  for (i = 0; i < (int) mon->workspaces->len; i++)
    {
      GList *l;

      for (l = ((LWorkspace *) g_ptr_array_index (mon->workspaces, i))->windows; l; l = l->next)
        {
          if (lwin_focusable (l->data))
            {
              non_empty[i] = TRUE;
              break;
            }
        }
    }

  if (!layout_focus_spill_target (dir,
                                  workspace_axis (self, monitor),
                                  cur_ws,
                                  mon->workspaces->len, self->wrap,
                                  self->spill_skip_empty, non_empty, &target_ws))
    {
      g_free (non_empty);
      return FALSE;
    }
  g_free (non_empty);

  if (lw)
    meta_window_get_frame_rect (lw->window, &fr);
  else
    meta_display_get_monitor_geometry (self->display, monitor, &fr);
  from = (LayoutRect) { fr.x, fr.y, fr.width, fr.height };
  cross = layout_focus_cross_pos (&from, dir);

  /* Slide there; the entry window is focused when the slide lands. */
  if (self->grab.active)
    grab_finish (self);
  {
    int n = mon->workspaces->len, d = target_ws - cur_ws, slide_dir;

    if (d == 1 || d == -(n - 1))
      slide_dir = 1;
    else if (d == -1 || d == n - 1)
      slide_dir = -1;
    else
      slide_dir = d > 0 ? 1 : -1;

    if (target_ws != mon->active && mon->active == cur_ws &&
        slide_to (self, target_ws, slide_dir))
      {
        self->grab.focus_dir = dir;
        self->grab.focus_cross = cross;
        return TRUE;
      }
  }

  if (!switch_workspace (self, monitor, target_ws))
    return FALSE;

  target = workspace_entry (self, monitor,
                            g_ptr_array_index (mon->workspaces, target_ws),
                            dir, cross);
  if (target)
    activate_lwin (self, target);

  return TRUE;
}

gboolean
meta_layout_manager_set_option (MetaLayoutManager *self,
                                const char        *name,
                                const char        *value)
{
  gboolean on = g_strcmp0 (value, "on") == 0 || g_strcmp0 (value, "true") == 0 ||
                g_strcmp0 (value, "1") == 0;
  gboolean off = g_strcmp0 (value, "off") == 0 || g_strcmp0 (value, "false") == 0 ||
                 g_strcmp0 (value, "0") == 0;
  gint64 n;

  if (!name || !value)
    return FALSE;

  if (g_str_equal (name, "wrap_workspaces") && (on || off))
    self->wrap = on;
  else if (g_str_equal (name, "spill_skip_empty") && (on || off))
    self->spill_skip_empty = on;
  else if (g_str_equal (name, "workspace_axis"))
    {
      if (g_str_equal (value, "horizontal"))
        self->ws_axis = LAYOUT_WS_AXIS_HORIZONTAL;
      else if (g_str_equal (value, "vertical"))
        self->ws_axis = LAYOUT_WS_AXIS_VERTICAL;
      else if (g_str_equal (value, "both"))
        self->ws_axis = LAYOUT_WS_AXIS_BOTH;
      else
        return FALSE;
    }
  else if (g_str_equal (name, "new_split"))
    {
      if (g_str_equal (value, "horizontal"))
        self->new_split = LAYOUT_ORIENT_HORIZONTAL;
      else if (g_str_equal (value, "vertical"))
        self->new_split = LAYOUT_ORIENT_VERTICAL;
      else if (g_str_equal (value, "auto"))
        self->new_split = -1;
      else
        return FALSE;
    }
  else if ((g_str_equal (name, "gap") || g_str_equal (name, "outer_gap") ||
            g_str_equal (name, "step")) &&
           g_ascii_string_to_signed (value, 10, 0, 200, &n, NULL))
    {
      if (g_str_equal (name, "step"))
        self->step = MAX (n, 1);
      else if (g_str_equal (name, "gap"))
        self->gap = n;
      else
        self->outer_gap = n;
      arrange_all (self);
    }
  else
    return FALSE;

  return TRUE;
}


/* --- monitors ---------------------------------------------------------- */

/* @spec: left|right|up|down (geometric), next|previous (cyclic) or a 1-based
 * index. Returns the monitor index or -1. */
static int
resolve_monitor (MetaLayoutManager *self,
                 int                from,
                 const char        *spec)
{
  int n = self->monitors->len;
  int target = -1;
  gint64 idx;

  if (!spec)
    return -1;

  if (g_str_equal (spec, "left"))
    target = meta_display_get_monitor_neighbor_index (self->display, from, META_DISPLAY_LEFT);
  else if (g_str_equal (spec, "right"))
    target = meta_display_get_monitor_neighbor_index (self->display, from, META_DISPLAY_RIGHT);
  else if (g_str_equal (spec, "up"))
    target = meta_display_get_monitor_neighbor_index (self->display, from, META_DISPLAY_UP);
  else if (g_str_equal (spec, "down"))
    target = meta_display_get_monitor_neighbor_index (self->display, from, META_DISPLAY_DOWN);
  else if (g_str_equal (spec, "next"))
    target = (from + 1) % n;
  else if (g_str_equal (spec, "previous"))
    target = (from + n - 1) % n;
  else if (g_ascii_string_to_signed (spec, 10, 1, n, &idx, NULL))
    target = idx - 1;

  if (target < 0 || target >= n || target == from)
    return -1;
  return target;
}

static gboolean
workspace_has_focusable (LWorkspace *ws)
{
  GList *l;

  for (l = ws->windows; l; l = l->next)
    {
      if (lwin_focusable (l->data))
        return TRUE;
    }
  return FALSE;
}

gboolean
meta_layout_manager_focus_monitor (MetaLayoutManager *self,
                                   const char        *spec)
{
  int target = resolve_monitor (self, focused_monitor (self), spec);

  if (target < 0)
    return FALSE;

  focus_workspace_window (self, get_monitor (self, target));
  return TRUE;
}

/* The desktop: nothing, the wallpaper, or a desktop-like (background layer)
 * surface. */
static gboolean
actor_is_desktop (ClutterActor *stage,
                  ClutterActor *actor)
{
  if (!actor || actor == stage ||
      META_IS_BACKGROUND_ACTOR (actor) || META_IS_BACKGROUND_GROUP (actor))
    return TRUE;

  for (; actor; actor = clutter_actor_get_parent (actor))
    {
      if (META_IS_WINDOW_ACTOR (actor))
        {
          MetaWindow *window =
            meta_window_actor_get_meta_window (META_WINDOW_ACTOR (actor));

          return window &&
                 meta_window_get_window_type (window) == META_WINDOW_DESKTOP;
        }
    }

  return FALSE;
}

/* A click on an empty desktop focuses that monitor. */
static gboolean
on_stage_captured_event (ClutterActor      *stage,
                         ClutterEvent      *event,
                         MetaLayoutManager *self)
{
  ClutterEventType type = clutter_event_type (event);
  MtkRectangle at;
  float x, y;
  int monitor;

  if ((type != CLUTTER_BUTTON_PRESS && type != CLUTTER_TOUCH_BEGIN) ||
      meta_session_lock_is_active ())
    return CLUTTER_EVENT_PROPAGATE;

  if (!actor_is_desktop (stage,
                         clutter_stage_get_event_actor (CLUTTER_STAGE (stage),
                                                        event)))
    return CLUTTER_EVENT_PROPAGATE;

  clutter_event_get_coords (event, &x, &y);
  at = (MtkRectangle) { (int) x, (int) y, 1, 1 };
  monitor = meta_display_get_monitor_index_for_rect (self->display, &at);
  if (!get_monitor (self, monitor))
    return CLUTTER_EVENT_PROPAGATE;

  /* Nothing to do if the focus is here already (e.g. a click in a gap). */
  if (!focus_is_on (self, monitor))
    focus_workspace_window (self, get_monitor (self, monitor));

  return CLUTTER_EVENT_PROPAGATE;
}

/* A window we don't manage (a launcher, say) closing while its monitor is
 * focused without a window: Mutter hands the focus to a window elsewhere,
 * take it back. */
static void
on_other_unmanaging (MetaWindow        *window,
                     MetaLayoutManager *self)
{
  if (window == meta_display_get_focus_window (self->display))
    self->restore_monitor = self->explicit_monitor;
}

static void
on_other_unmanaged (MetaWindow        *window,
                    MetaLayoutManager *self)
{
  int monitor = self->restore_monitor;
  LMonitor *mon = get_monitor (self, monitor);

  self->restore_monitor = -1;
  if (mon && !focus_is_on (self, monitor))
    focus_workspace_window (self, mon);
}

gboolean
meta_layout_manager_move_workspace_to_monitor (MetaLayoutManager *self,
                                               const char        *spec)
{
  int a_idx = focused_monitor (self);
  int b_idx = resolve_monitor (self, a_idx, spec);
  LMonitor *a = get_monitor (self, a_idx), *b = get_monitor (self, b_idx);
  LWorkspace *wa, *wb;
  MtkRectangle geo_a, geo_b;
  GList *l, *moved_a, *moved_b;

  if (b_idx < 0 || !a || !b)
    return FALSE;

  /* Cut a running slide short: its clones would show the old layout. */
  if (self->grab.active)
    {
      grab_finish (self);
    }

  /* The two monitors trade their active workspaces. */
  wa = g_ptr_array_index (a->workspaces, a->active);
  wb = g_ptr_array_index (b->workspaces, b->active);
  g_ptr_array_index (a->workspaces, a->active) = wb;
  g_ptr_array_index (b->workspaces, b->active) = wa;

  meta_display_get_monitor_geometry (self->display, a_idx, &geo_a);
  meta_display_get_monitor_geometry (self->display, b_idx, &geo_b);

  /* Update the model first, so that the windows entering their new monitor
   * (on_window_entered_monitor) are already where they belong. */
  moved_a = g_list_copy (wa->windows);   /* A -> B */
  moved_b = g_list_copy (wb->windows);   /* B -> A */

  for (l = moved_a; l; l = l->next)
    {
      LWin *lw = l->data;

      lw->monitor = b_idx;
      lw->workspace = b->active;
      lw->float_rect.x += geo_b.x - geo_a.x;
      lw->float_rect.y += geo_b.y - geo_a.y;
    }
  for (l = moved_b; l; l = l->next)
    {
      LWin *lw = l->data;

      lw->monitor = a_idx;
      lw->workspace = a->active;
      lw->float_rect.x += geo_a.x - geo_b.x;
      lw->float_rect.y += geo_a.y - geo_b.y;
    }

  for (l = moved_a; l; l = l->next)
    meta_window_move_to_monitor (((LWin *) l->data)->window, b_idx);
  for (l = moved_b; l; l = l->next)
    meta_window_move_to_monitor (((LWin *) l->data)->window, a_idx);

  g_list_free (moved_a);
  g_list_free (moved_b);

  arrange_workspace (self, a_idx, a->active);
  arrange_workspace (self, b_idx, b->active);
  return TRUE;
}

gboolean
meta_layout_manager_move_window_to_monitor (MetaLayoutManager *self,
                                            const char        *spec,
                                            gboolean           follow)
{
  LWin *lw = focused_lwin (self);
  int from, target;
  MtkRectangle old_geo, new_geo;

  if (!lw)
    return FALSE;

  from = lw->monitor;
  target = resolve_monitor (self, from, spec);
  if (target < 0)
    return FALSE;

  /* A remembered floating rect follows the window to the new monitor. */
  meta_display_get_monitor_geometry (self->display, from, &old_geo);
  meta_display_get_monitor_geometry (self->display, target, &new_geo);
  lw->float_rect.x += new_geo.x - old_geo.x;
  lw->float_rect.y += new_geo.y - old_geo.y;

  /* Normally this ends up in on_window_entered_monitor(). */
  meta_window_move_to_monitor (lw->window, target);
  if (lw->monitor != target)
    {
      lwin_detach (self, lw, NULL);
      lwin_assign (self, lw, target, -1);
    }

  if (follow)
    activate_lwin (self, lw);
  else
    focus_workspace_window (self, get_monitor (self, from));

  return TRUE;
}


/* --- tiling operations ------------------------------------------------- */

/* The focused window, if it sits in a tiling workspace's tree. */
static LWin *
focused_tiled (MetaLayoutManager *self,
               LWorkspace       **ws_out)
{
  LWin *lw = focused_lwin (self);
  LWorkspace *ws;

  if (!lw || !lwin_tiled (self, lw))
    return NULL;

  ws = lwin_workspace (self, lw);
  ws_prepare_tree (self, lw->monitor, ws);
  *ws_out = ws;
  return lw;
}

gboolean
meta_layout_manager_swap (MetaLayoutManager *self,
                          int                dir)
{
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);
  LWin *other;

  if (!lw)
    return FALSE;

  other = layout_tree_neighbor (ws->tree, lw, dir);
  if (!other || !layout_tree_swap (ws->tree, lw, other))
    return FALSE;

  arrange_workspace (self, lw->monitor, lw->workspace);
  return TRUE;
}

gboolean
meta_layout_manager_move (MetaLayoutManager *self,
                          int                dir)
{
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);

  if (lw)
    {
      LMonitor *mon = get_monitor (self, lw->monitor);
      int target;

      if (layout_tree_move (ws->tree, lw, dir))
        {
          arrange_workspace (self, lw->monitor, lw->workspace);
          return TRUE;
        }

      /* Past the edge: onto the neighbouring workspace. */
      return layout_focus_spill_target (dir, workspace_axis (self, lw->monitor), lw->workspace,
                                        mon->workspaces->len, self->wrap, FALSE,
                                        NULL, &target) &&
             meta_layout_manager_move_window_to_workspace (self, target, TRUE);
    }

  /* Floating: nudge. */
  lw = focused_lwin (self);
  if (lw)
    {
      MtkRectangle r;

      meta_window_get_frame_rect (lw->window, &r);
      switch (dir)
        {
        case LAYOUT_DIR_LEFT:  r.x -= self->step; break;
        case LAYOUT_DIR_RIGHT: r.x += self->step; break;
        case LAYOUT_DIR_UP:    r.y -= self->step; break;
        default:               r.y += self->step; break;
        }
      meta_window_move_frame (lw->window, TRUE, r.x, r.y);
      return TRUE;
    }

  return FALSE;
}

gboolean
meta_layout_manager_resize (MetaLayoutManager *self,
                            int                dir,
                            int                pixels)
{
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);

  if (pixels == 0)
    pixels = self->step;

  if (lw)
    {
      /* The user asking for a size: try the window again. */
      lw->learned = (LayoutSizeLimits) { 0 };
      lw->watch = (LayoutWatch) { 0 };
      ws_prepare_tree (self, lw->monitor, ws);

      if (!layout_tree_resize (ws->tree, lw, dir, pixels))
        return FALSE;
      self->spring_until = g_get_monotonic_time () + SPRING_WINDOW_US;
      arrange_workspace (self, lw->monitor, lw->workspace);
      return TRUE;
    }

  lw = focused_lwin (self);
  if (lw && meta_window_allows_resize (lw->window))
    {
      MtkRectangle r;

      meta_window_get_frame_rect (lw->window, &r);
      switch (dir)
        {
        case LAYOUT_DIR_LEFT:  r.x -= pixels; r.width += pixels; break;
        case LAYOUT_DIR_RIGHT: r.width += pixels; break;
        case LAYOUT_DIR_UP:    r.y -= pixels; r.height += pixels; break;
        default:               r.height += pixels; break;
        }
      if (r.width < 50 || r.height < 50)
        return FALSE;
      meta_window_move_resize_frame (lw->window, TRUE, r.x, r.y, r.width, r.height);
      return TRUE;
    }

  return FALSE;
}

gboolean
meta_layout_manager_rotate_group (MetaLayoutManager *self,
                                  gboolean           reverse)
{
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);

  if (!lw || !layout_tree_rotate (ws->tree, lw, reverse))
    return FALSE;

  arrange_workspace (self, lw->monitor, lw->workspace);
  return TRUE;
}

gboolean
meta_layout_manager_toggle_orientation (MetaLayoutManager *self)
{
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);

  if (!lw || !layout_tree_toggle_orientation (ws->tree, lw))
    return FALSE;

  self->spring_until = g_get_monotonic_time () + SPRING_WINDOW_US;
  arrange_workspace (self, lw->monitor, lw->workspace);
  return TRUE;
}


/* --- stacks -------------------------------------------------------------- */

/* Re-arranges after a tab change and focuses @focus (may be NULL). */
static gboolean
stack_changed (MetaLayoutManager *self,
               LWin              *lw,
               LWin              *focus)
{
  arrange_workspace (self, lw->monitor, lw->workspace);
  if (focus && !lwin_is_hidden (focus))
    activate_lwin (self, focus);
  return TRUE;
}

gboolean
meta_layout_manager_toggle_stack (MetaLayoutManager *self)
{
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);

  if (!lw || !layout_tree_toggle_stack (ws->tree, lw))
    return FALSE;

  return stack_changed (self, lw, lw);
}

gboolean
meta_layout_manager_stack_window (MetaLayoutManager *self,
                                  int                dir)
{
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);
  LWin *other;

  if (!lw)
    return FALSE;

  other = layout_tree_neighbor (ws->tree, lw, dir);
  if (!other || !layout_tree_stack (ws->tree, lw, other))
    return FALSE;

  return stack_changed (self, lw, lw);
}

gboolean
meta_layout_manager_unstack_window (MetaLayoutManager *self)
{
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);

  if (!lw || !layout_tree_unstack (ws->tree, lw, LAYOUT_ORIENT_HORIZONTAL))
    return FALSE;

  return stack_changed (self, lw, lw);
}

/* @index < 0: relative by @step; otherwise the @index'th tab (0-based). */
gboolean
meta_layout_manager_focus_tab (MetaLayoutManager *self,
                               int                step,
                               int                index)
{
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);
  LWin *target = NULL;

  if (!lw || !layout_tree_is_stacked (ws->tree, lw))
    return FALSE;

  if (index >= 0)
    {
      GList *tabs = layout_tree_get_stack (ws->tree, lw);

      target = g_list_nth_data (tabs, index);
      g_list_free (tabs);
      if (!target || !layout_tree_stack_activate (ws->tree, target))
        return target != NULL;
    }
  else
    {
      target = layout_tree_stack_cycle (ws->tree, lw, step);
      if (!target)
        return FALSE;
    }

  return stack_changed (self, lw, target);
}

gboolean
meta_layout_manager_move_tab (MetaLayoutManager *self,
                              int                step)
{
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);

  if (!lw || !layout_tree_move_tab (ws->tree, lw, step))
    return FALSE;

  return stack_changed (self, lw, NULL);
}

/* --- scrolling commands ------------------------------------------------- */

typedef enum
{
  SCROLL_WIDTH,
  SCROLL_CENTER,
  SCROLL_CONSUME,
  SCROLL_EXPEL,
  SCROLL_CONSUME_OR_EXPEL,
  SCROLL_MOVE,
  SCROLL_MOVE_TO_END,
  SCROLL_FULL_WIDTH,
  SCROLL_EXPAND,
  SCROLL_CENTER_VISIBLE,
} ScrollOp;

static gboolean
scroll_op (MetaLayoutManager *self,
           ScrollOp           op,
           double             arg)
{
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);
  gboolean ok = FALSE;

  if (!lw || ws->mode != META_LAYOUT_MODE_SCROLLING)
    return FALSE;

  ws_prepare_tree (self, lw->monitor, ws);
  switch (op)
    {
    case SCROLL_WIDTH:
      ok = layout_tree_set_column_width (ws->tree, lw, arg);
      break;
    case SCROLL_CENTER:
      ok = TRUE;
      break;
    case SCROLL_CONSUME:
      ok = layout_tree_consume (ws->tree, lw);
      break;
    case SCROLL_EXPEL:
      ok = layout_tree_expel (ws->tree, lw);
      break;
    case SCROLL_CONSUME_OR_EXPEL:
      ok = layout_tree_consume_or_expel (ws->tree, lw, (int) arg);
      break;
    case SCROLL_MOVE:
      ok = layout_tree_move_column (ws->tree, lw, (int) arg);
      break;
    case SCROLL_MOVE_TO_END:
      ok = layout_tree_move_column_to_end (ws->tree, lw, (int) arg);
      break;
    case SCROLL_FULL_WIDTH:
      ok = layout_tree_toggle_full_width (ws->tree, lw);
      break;
    case SCROLL_EXPAND:
      ok = layout_tree_expand_column (ws->tree, lw);
      break;
    case SCROLL_CENTER_VISIBLE:
      ok = layout_tree_center_visible (ws->tree, lw);
      break;
    }

  if (!ok)
    return FALSE;

  layout_tree_scroll_to (ws->tree, lw, op == SCROLL_CENTER);
  arrange_workspace (self, lw->monitor, lw->workspace);
  return TRUE;
}

gboolean
meta_layout_manager_set_column_width (MetaLayoutManager *self,
                                      double             frac)
{
  return scroll_op (self, SCROLL_WIDTH, CLAMP (frac, 0.1, 1.0));
}

gboolean
meta_layout_manager_adjust_column_width (MetaLayoutManager *self,
                                         double             delta)
{
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);

  if (!lw)
    return FALSE;
  return meta_layout_manager_set_column_width (
    self, layout_tree_get_column_width (ws->tree, lw) + delta);
}

/* The next (@step > 0) or previous preset width, wrapping. */
gboolean
meta_layout_manager_cycle_column_width (MetaLayoutManager *self,
                                        int                step)
{
  static const double presets[] = { 1.0 / 3, 0.5, 2.0 / 3, 1.0 };
  const int n = G_N_ELEMENTS (presets);
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);
  double cur, frac;
  int i;

  if (!lw)
    return FALSE;

  cur = layout_tree_get_column_width (ws->tree, lw);
  frac = presets[step > 0 ? 0 : n - 1];
  for (i = 0; i < n; i++)
    {
      double p = presets[step > 0 ? i : n - 1 - i];

      if (step > 0 ? p > cur + 0.01 : p < cur - 0.01)
        {
          frac = p;
          break;
        }
    }
  return meta_layout_manager_set_column_width (self, frac);
}

/* niri's focus-column-first/last. Focusing pans the view. */
gboolean
meta_layout_manager_focus_end_column (MetaLayoutManager *self,
                                      int                step)
{
  LWorkspace *ws;
  LWin *lw = focused_tiled (self, &ws);
  LWin *target;

  if (!lw || ws->mode != META_LAYOUT_MODE_SCROLLING)
    return FALSE;

  target = layout_tree_get_end_column_window (ws->tree, step);
  if (!target || layout_tree_get_column (ws->tree, target, NULL) ==
                 layout_tree_get_column (ws->tree, lw, NULL))
    return FALSE;

  activate_lwin (self, target);
  return TRUE;
}

gboolean meta_layout_manager_center_column (MetaLayoutManager *self)
{ return scroll_op (self, SCROLL_CENTER, 0); }
gboolean meta_layout_manager_consume_into_column (MetaLayoutManager *self)
{ return scroll_op (self, SCROLL_CONSUME, 0); }
gboolean meta_layout_manager_expel_from_column (MetaLayoutManager *self)
{ return scroll_op (self, SCROLL_EXPEL, 0); }
gboolean meta_layout_manager_move_column (MetaLayoutManager *self, int step)
{ return scroll_op (self, SCROLL_MOVE, step); }
gboolean meta_layout_manager_consume_or_expel (MetaLayoutManager *self, int step)
{ return scroll_op (self, SCROLL_CONSUME_OR_EXPEL, step); }
gboolean meta_layout_manager_move_column_to_end (MetaLayoutManager *self, int step)
{ return scroll_op (self, SCROLL_MOVE_TO_END, step); }
gboolean meta_layout_manager_maximize_column (MetaLayoutManager *self)
{ return scroll_op (self, SCROLL_FULL_WIDTH, 0); }
gboolean meta_layout_manager_expand_column (MetaLayoutManager *self)
{ return scroll_op (self, SCROLL_EXPAND, 0); }
gboolean meta_layout_manager_center_visible_columns (MetaLayoutManager *self)
{ return scroll_op (self, SCROLL_CENTER_VISIBLE, 0); }


MetaLayoutMode
meta_layout_manager_get_mode (MetaLayoutManager *self,
                              int                monitor,
                              int                workspace)
{
  LMonitor *mon = get_monitor (self, monitor);

  if (!mon || workspace < 0 || workspace >= (int) mon->workspaces->len)
    return META_LAYOUT_MODE_FLOATING;

  return ((LWorkspace *) g_ptr_array_index (mon->workspaces, workspace))->mode;
}

int
meta_layout_manager_get_n_workspaces (MetaLayoutManager *self)
{
  return self->n_workspaces;
}

gboolean
meta_layout_manager_get_window_info (MetaLayoutManager *self,
                                     MetaWindow        *window,
                                     int               *monitor,
                                     int               *workspace,
                                     gboolean          *floating,
                                     gboolean          *minimized)
{
  LWin *lw = g_hash_table_lookup (self->windows, window);

  if (!lw)
    return FALSE;

  if (monitor)
    *monitor = lw->monitor;
  if (workspace)
    *workspace = lw->workspace;
  if (floating)
    *floating = lw->floating;
  if (minimized)
    *minimized = lw->user_minimized;
  return TRUE;
}

gboolean
meta_layout_manager_get_window_position (MetaLayoutManager *self,
                                         MetaWindow        *window,
                                         int               *column,
                                         int               *row)
{
  LWin *lw = g_hash_table_lookup (self->windows, window);
  g_autoptr (GList) leaves = NULL;
  LWorkspace *ws;
  int target, previous = -1, n = 0, index = 0;
  GList *l;

  if (!lw || lw->floating)
    return FALSE;

  ws = lwin_workspace (self, lw);
  if (!ws_uses_tree (ws) || !layout_tree_contains (ws->tree, lw))
    return FALSE;

  target = layout_tree_get_column (ws->tree, lw, NULL);
  leaves = layout_tree_get_windows (ws->tree);
  for (l = leaves; l; l = l->next)
    {
      int c = layout_tree_get_column (ws->tree, l->data, NULL);

      index++;
      n = c == previous ? n + 1 : 1;
      previous = c;
      if (l->data != lw)
        continue;

      if (ws->mode == META_LAYOUT_MODE_SCROLLING)
        {
          *column = target + 1;
          *row = n;
        }
      else
        {
          *column = index;
          *row = 1;
        }
      return TRUE;
    }

  return FALSE;
}

int
meta_layout_manager_get_active_workspace (MetaLayoutManager *self,
                                          int                monitor)
{
  LMonitor *mon = get_monitor (self, monitor);

  return mon ? mon->active : -1;
}

int
meta_layout_manager_get_n_monitors (MetaLayoutManager *self)
{
  return self->monitors->len;
}

int
meta_layout_manager_focused_monitor (MetaLayoutManager *self)
{
  return focused_monitor (self);
}

static const char *
dump_name (gpointer window)
{
  return meta_window_get_title (((LWin *) window)->window);
}

void
meta_layout_manager_dump (MetaLayoutManager *self)
{
  MetaWindow *focus = meta_display_get_focus_window (self->display);
  guint m;
  int w;

  g_message ("LAYOUT focus='%s' wrap=%d bars=%u",
             focus ? meta_window_get_title (focus) : "(none)", self->wrap,
             self->tabbars->len);

  for (m = 0; m < self->monitors->len; m++)
    {
      LMonitor *mon = g_ptr_array_index (self->monitors, m);

      for (w = 0; w < (int) mon->workspaces->len; w++)
        {
          LWorkspace *ws = g_ptr_array_index (mon->workspaces, w);
          GString *s = g_string_new (NULL);
          GList *l;

          for (l = ws->windows; l; l = l->next)
            {
              LWin *lw = l->data;

              MtkRectangle r;

              meta_window_get_frame_rect (lw->window, &r);
              g_string_append_printf (s, " %s%s%s%s%s{%d,%d %dx%d}",
                                      meta_window_get_title (lw->window),
                                      lw->hidden_by_layout ? "(hidden)" : "",
                                      lw->hidden_by_stack ? "(tab)" : "",
                                      lw->hidden_by_view ? "(off)" : "",
                                      lw->floating ? "(float)" : "",
                                      r.x, r.y, r.width, r.height);
            }

          {
            g_autofree char *tree = layout_tree_dump (ws->tree, dump_name);

            g_message ("LAYOUT mon%u ws%d%s [%s] tree=%s:%s", m, w + 1,
                       (int) mon->active == w ? "*" : "",
                       meta_layout_mode_name (ws->mode),
                       tree, s->str);
          }
          g_string_free (s, TRUE);
        }
    }
}

/* --- debug script ------------------------------------------------------ */

/* MUTTER_LAYOUT_SCRIPT="2000:workspace 2;4000:layoutDump" dispatches the
 * given commands after the given delays (ms since start), for headless
 * testing where no key can be pressed. */
typedef struct
{
  MetaLayoutManager *manager;
  char *command;
} ScriptStep;

static gboolean
run_script_step (gpointer data)
{
  ScriptStep *step = data;

  if (meta_layout_manager_get () == step->manager)
    {
      g_message ("LAYOUT script: %s", step->command);
      meta_commands_dispatch (step->manager->plugin, step->command);
    }
  g_free (step->command);
  g_free (step);
  return G_SOURCE_REMOVE;
}

static void
schedule_script (MetaLayoutManager *self,
                 const char        *script)
{
  g_auto (GStrv) steps = g_strsplit (script, ";", -1);
  int i;

  for (i = 0; steps[i]; i++)
    {
      char *colon = strchr (steps[i], ':');
      ScriptStep *step;

      if (!colon)
        continue;

      step = g_new0 (ScriptStep, 1);
      step->manager = self;
      step->command = g_strdup (colon + 1);
      g_timeout_add_full (G_PRIORITY_DEFAULT, (guint) atoi (steps[i]),
                          run_script_step, step, NULL);
    }
}

/* --- lifecycle --------------------------------------------------------- */

static JsonObject *
get_layout_config (JsonParser *parser)
{
  JsonObject *root;

  if (!parser || !json_parser_get_root (parser) ||
      !JSON_NODE_HOLDS_OBJECT (json_parser_get_root (parser)))
    return NULL;

  root = json_node_get_object (json_parser_get_root (parser));
  if (!json_object_has_member (root, "layout") ||
      !JSON_NODE_HOLDS_OBJECT (json_object_get_member (root, "layout")))
    return NULL;

  return json_object_get_object_member (root, "layout");
}

/* Options that can be changed by a config reload. Pure parsing with
 * clamping: it cannot fail, so a reload applies it on a scratch copy first. */
static void
parse_options (MetaLayoutManager *self,
               JsonObject        *cfg)
{
  self->wrap = json_object_get_boolean_member_with_default (cfg, "wrap_workspaces", FALSE);
  self->gap = CLAMP ((int) json_object_get_int_member_with_default (cfg, "gap", 8), 0, 200);
  self->outer_gap = CLAMP ((int) json_object_get_int_member_with_default (cfg, "outer_gap", 8), 0, 200);
  self->min_size = CLAMP ((int) json_object_get_int_member_with_default (cfg, "min_size", 120), 1, 2000);
  self->watchdog_retries = CLAMP ((int) json_object_get_int_member_with_default (cfg, "watchdog_retries", 3), 0, 10);
  self->step = CLAMP ((int) json_object_get_int_member_with_default (cfg, "step", 40), 1, 1000);
  self->min_ratio = CLAMP (json_object_get_double_member_with_default (cfg, "min_ratio", 0.1), 0.01, 0.5);
  self->column_width = CLAMP (json_object_get_double_member_with_default (cfg, "scroll_column_width", 0.5), 0.1, 1.0);
  self->stack_new_windows = json_object_get_boolean_member_with_default (cfg, "stack_new_windows", FALSE);
  self->center_single_column = json_object_get_boolean_member_with_default (cfg, "center_single_column", FALSE);
  {
    const char *header = json_object_get_string_member_with_default (cfg, "stack_header", "horizontal");

    if (g_strcmp0 (header, "none") == 0)
      self->tab_height = 0;
    else
      {
        if (g_strcmp0 (header, "horizontal") != 0)
          g_message ("Layout: stack_header '%s' is not supported (horizontal, none); using horizontal", header);
        self->tab_height = CLAMP ((int) json_object_get_int_member_with_default (cfg, "tab_height", 28), 16, 100);
      }
  }
  {
    const char *split = json_object_get_string_member_with_default (cfg, "new_split", "auto");

    if (g_str_equal (split, "horizontal"))
      self->new_split = LAYOUT_ORIENT_HORIZONTAL;
    else if (g_str_equal (split, "vertical"))
      self->new_split = LAYOUT_ORIENT_VERTICAL;
    else
      self->new_split = -1;
  }

  {
    const char *axis = json_object_get_string_member_with_default (cfg, "workspace_axis", "horizontal");

    self->ws_axis = g_str_equal (axis, "vertical") ? LAYOUT_WS_AXIS_VERTICAL :
                    g_str_equal (axis, "both") ? LAYOUT_WS_AXIS_BOTH :
                    LAYOUT_WS_AXIS_HORIZONTAL;
  }
  self->spill_skip_empty = json_object_get_boolean_member_with_default (cfg, "spill_skip_empty", FALSE);

}

/* Re-reads the config file and applies what can change at runtime: the
 * layout options and the window rules. All or nothing: the file is parsed
 * into scratch values first and nothing changes unless it is valid.
 * "enabled", "workspaces" and "default" need a restart. Returns TRUE if the
 * new values were applied. Open windows keep the rules they were placed by
 * (rules only run at first map); gaps and sizes are re-applied at once. */
static gboolean
layout_reload_config (MetaLayoutManager *self)
{
  g_autoptr (JsonParser) parser = meta_plugin_config_load ();
  g_autoptr (GPtrArray) rules = NULL;
  g_autoptr (JsonObject) empty = json_object_new ();
  JsonObject *cfg = NULL, *root;
  MetaLayoutManager scratch;
  gboolean valid;

  if (!parser)
    {
      g_message ("Layout: config reload skipped (no valid config file), keeping current settings");
      return FALSE;
    }

  root = json_node_get_object (json_parser_get_root (parser));
  if (json_object_has_member (root, "layout"))
    {
      if (!JSON_NODE_HOLDS_OBJECT (json_object_get_member (root, "layout")))
        {
          g_warning ("Layout: config reload rejected: 'layout' must be an object");
          return FALSE;
        }
      cfg = json_object_get_object_member (root, "layout");
    }

  rules = parse_rules (parser, &valid);
  if (!valid)
    {
      g_warning ("Layout: config reload rejected, keeping current settings");
      return FALSE;
    }

  if (cfg)
    {
      int n = CLAMP ((int) json_object_get_int_member_with_default (cfg, "workspaces", 4), 1, 32);

      if (n != self->n_workspaces ||
          !json_object_get_boolean_member_with_default (cfg, "enabled", FALSE))
        g_message ("Layout: 'enabled' and 'workspaces' only take effect after a restart");
    }

  scratch = *self;
  parse_options (&scratch, cfg ? cfg : empty);
  /* Valid: commit. */
  self->wrap = scratch.wrap;
  self->gap = scratch.gap;
  self->outer_gap = scratch.outer_gap;
  self->min_size = scratch.min_size;
  self->watchdog_retries = scratch.watchdog_retries;
  self->step = scratch.step;
  self->min_ratio = scratch.min_ratio;
  self->new_split = scratch.new_split;
  self->tab_height = scratch.tab_height;
  self->column_width = scratch.column_width;
  self->stack_new_windows = scratch.stack_new_windows;
  self->center_single_column = scratch.center_single_column;
  self->ws_axis = scratch.ws_axis;
  self->spill_skip_empty = scratch.spill_skip_empty;

  g_ptr_array_unref (self->rules);
  self->rules = g_steal_pointer (&rules);

  layout_anim_configure (root);

  self->anim_suppress++;
  arrange_all (self);
  self->anim_suppress--;

  g_message ("Layout: config reloaded (%u rules)", self->rules->len);
  return TRUE;
}

static void
on_plugin_event (MetaPluginEventType type,
                 gpointer            user_data)
{
  if (type == META_PLUGIN_EVENT_CONFIG_RELOADED)
    layout_reload_config (user_data);
}

MetaLayoutManager *
meta_layout_manager_new (MetaPlugin *plugin)
{
  g_autoptr (JsonParser) parser = meta_plugin_config_load ();
  JsonObject *cfg = get_layout_config (parser);
  MetaLayoutManager *self;
  MetaContext *context;
  MetaBackend *backend;
  const char *script;

  layout_anim_configure (parser && json_parser_get_root (parser) &&
                         JSON_NODE_HOLDS_OBJECT (json_parser_get_root (parser)) ?
                         json_node_get_object (json_parser_get_root (parser)) : NULL);

  if (!cfg || !json_object_get_boolean_member_with_default (cfg, "enabled", FALSE))
    return NULL;

  self = g_new0 (MetaLayoutManager, 1);
  self->tabbars = g_ptr_array_new ();
  self->peeks = g_ptr_array_new ();
  self->explicit_monitor = -1;
  self->plugin = plugin;
  self->display = meta_plugin_get_display (plugin);
  context = meta_display_get_context (self->display);
  backend = meta_context_get_backend (context);
  self->monitor_manager = meta_backend_get_monitor_manager (backend);

  self->n_workspaces = CLAMP ((int) json_object_get_int_member_with_default (cfg, "workspaces", 4),
                              1, 32);
  self->default_mode = META_LAYOUT_MODE_FLOATING; /* anything unknown */
  meta_layout_mode_from_name (json_object_get_string_member_with_default (cfg, "default", "floating"),
                              &self->default_mode);

  parse_options (self, cfg);

  {
    gboolean valid;

    self->rules = parse_rules (parser, &valid);
  }

  self->monitors = g_ptr_array_new_with_free_func ((GDestroyNotify) lmonitor_free);
  self->windows = g_hash_table_new_full (NULL, NULL, NULL, (GDestroyNotify) lwin_free);
  rebuild_monitors (self);

  /* Emitted once the window actors are in their new order. */
  self->restacked_id =
    g_signal_connect_swapped (self->display, "restacked",
                              G_CALLBACK (peeks_restack), self);
  self->restore_monitor = -1;
  self->stage = meta_backend_get_stage (backend);
  g_object_add_weak_pointer (G_OBJECT (self->stage), (gpointer *) &self->stage);
  self->captured_id = g_signal_connect (self->stage, "captured-event",
                                        G_CALLBACK (on_stage_captured_event), self);
  self->focus_id = g_signal_connect (self->display, "notify::focus-window",
                                     G_CALLBACK (on_focus_window_changed), self);
  self->entered_monitor_id = g_signal_connect (self->display, "window-entered-monitor",
                                               G_CALLBACK (on_window_entered_monitor), self);
  self->monitors_changed_id = g_signal_connect (self->monitor_manager, "monitors-changed",
                                                G_CALLBACK (on_monitors_changed), self);

  self->workareas_id = g_signal_connect (self->display, "workareas-changed",
                                         G_CALLBACK (on_workareas_changed), self);

  self->events_id = meta_plugin_events_connect (on_plugin_event, self);
  default_manager = self;

  script = g_getenv ("MUTTER_LAYOUT_SCRIPT");
  if (script)
    schedule_script (self, script);

  g_message ("Layout: enabled (%d workspaces per monitor, wrap %s)",
             self->n_workspaces, self->wrap ? "on" : "off");
  return self;
}

void
meta_layout_manager_free (MetaLayoutManager *self)
{
  if (!self)
    return;

  if (default_manager == self)
    default_manager = NULL;

  grab_release (self);
  tabbars_clear (self, -1);
  g_clear_pointer (&self->tabbars, g_ptr_array_unref);
  g_clear_pointer (&self->peeks, g_ptr_array_unref);
  if (self->events_id)
    meta_plugin_events_disconnect (self->events_id);
  g_clear_signal_handler (&self->focus_id, self->display);
  if (self->stage)
    {
      g_clear_signal_handler (&self->captured_id, self->stage);
      g_object_remove_weak_pointer (G_OBJECT (self->stage),
                                    (gpointer *) &self->stage);
    }
  {
    GList *all = meta_display_list_all_windows (self->display), *l;

    for (l = all; l; l = l->next)
      g_signal_handlers_disconnect_by_data (l->data, self);
    g_list_free (all);
  }
  g_clear_signal_handler (&self->restacked_id, self->display);
  g_clear_signal_handler (&self->entered_monitor_id, self->display);
  g_clear_signal_handler (&self->monitors_changed_id, self->monitor_manager);
  g_clear_signal_handler (&self->workareas_id, self->display);
  g_clear_handle_id (&self->watchdog_id, g_source_remove);

  /* Leave no window hidden behind. */
  if (self->windows)
    {
      GHashTableIter iter;
      gpointer value;

      g_hash_table_iter_init (&iter, self->windows);
      while (g_hash_table_iter_next (&iter, NULL, &value))
        {
          LWin *lw = value;

          if (lwin_is_hidden (lw) && !lw->user_minimized)
            meta_window_unminimize (lw->window);
        }
    }

  g_clear_pointer (&self->windows, g_hash_table_destroy);
  g_clear_pointer (&self->monitors, g_ptr_array_unref);
  g_clear_pointer (&self->rules, g_ptr_array_unref);
  g_free (self);
}

MetaLayoutPlacement
meta_layout_manager_window_placement (MetaLayoutManager *self,
                                      MetaWindow        *window)
{
  LWin *lw = g_hash_table_lookup (self->windows, window);
  LWorkspace *ws;

  if (!lw || lw->floating)
    return META_LAYOUT_PLACEMENT_FLOATING;

  ws = lwin_workspace (self, lw);
  if (!ws || !ws_uses_tree (ws) || !layout_tree_contains (ws->tree, lw))
    return META_LAYOUT_PLACEMENT_FLOATING;

  if (self->tab_height > 0 && layout_tree_is_stacked (ws->tree, lw))
    return META_LAYOUT_PLACEMENT_STACKED;

  return META_LAYOUT_PLACEMENT_TILED;
}

MetaLayoutManager *
meta_layout_manager_get (void)
{
  return default_manager;
}
