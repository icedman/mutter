/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/commands.h"
#include "compositor/mutterland/layout-manager.h"
#include "compositor/mutterland/layout-tree.h"
#include "compositor/mutterland/plugin-events.h"
#include "compositor/mutterland/session-lock.h"

#include <math.h>
#include <stdlib.h>

#include "meta/compositor.h"
#include "meta/display.h"
#include "meta/meta-workspace-manager.h"
#include "meta/window.h"
#include "meta/workspace.h"

typedef gboolean (* CommandFunc) (MetaPlugin  *plugin,
                                  char       **argv);

typedef struct
{
  const char *name;
  CommandFunc func;
} Command;

static gboolean
cmd_exec (MetaPlugin  *plugin,
          char       **argv)
{
  g_autoptr (GError) error = NULL;

  if (!argv[1])
    {
      g_warning ("exec: missing command");
      return FALSE;
    }

  if (!g_spawn_async (NULL, &argv[1], NULL,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                      G_SPAWN_STDERR_TO_DEV_NULL | G_SPAWN_CLOEXEC_PIPES,
                      NULL, NULL, NULL, &error))
    {
      g_warning ("exec: failed to run '%s': %s", argv[1], error->message);
      return FALSE;
    }

  return TRUE;
}

static gboolean
cmd_focus_direction (MetaPlugin  *plugin,
                     char       **argv,
                     int          dx,
                     int          dy)
{
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaCompositor *compositor = meta_display_get_compositor (display);
  MetaWorkspaceManager *wm = meta_display_get_workspace_manager (display);
  MetaWorkspace *workspace = meta_workspace_manager_get_active_workspace (wm);
  MetaWindow *focus = meta_display_get_focus_window (display);
  MetaWindow *target = NULL;
  MtkRectangle f;
  float best = 0;
  GList *l;

  if (!focus)
    return FALSE;

  meta_window_get_frame_rect (focus, &f);

  for (l = meta_compositor_get_window_actors (compositor); l; l = l->next)
    {
      MetaWindow *w = meta_window_actor_get_meta_window (l->data);
      MtkRectangle r;
      float ahead, perp, score;

      if (w == focus ||
          meta_window_get_window_type (w) != META_WINDOW_NORMAL ||
          meta_window_is_skip_taskbar (w) ||
          meta_window_is_hidden (w) ||
          !meta_window_located_on_workspace (w, workspace))
        continue;

      meta_window_get_frame_rect (w, &r);

      if (dx != 0)
        {
          ahead = dx * ((r.x + r.width / 2.0f) - (f.x + f.width / 2.0f));
          perp = fabsf ((r.y + r.height / 2.0f) - (f.y + f.height / 2.0f));
        }
      else
        {
          ahead = dy * ((r.y + r.height / 2.0f) - (f.y + f.height / 2.0f));
          perp = fabsf ((r.x + r.width / 2.0f) - (f.x + f.width / 2.0f));
        }

      if (ahead <= 0)
        continue;

      /* Prefer windows that are close along the axis and well aligned. */
      score = ahead + 2 * perp;
      if (!target || score < best)
        {
          target = w;
          best = score;
        }
    }

  if (!target)
    return FALSE;

  meta_window_activate (target, meta_display_get_current_time_roundtrip (display));
  return TRUE;
}

static gboolean
cmd_focus_dir (MetaPlugin *p, char **a, int dx, int dy, int layout_dir)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();

  if (layout)
    return meta_layout_manager_focus_direction (layout, layout_dir);
  return cmd_focus_direction (p, a, dx, dy);
}

static gboolean
cmd_focus_left (MetaPlugin *p, char **a)  { return cmd_focus_dir (p, a, -1, 0, LAYOUT_DIR_LEFT); }
static gboolean
cmd_focus_right (MetaPlugin *p, char **a) { return cmd_focus_dir (p, a, 1, 0, LAYOUT_DIR_RIGHT); }
static gboolean
cmd_focus_top (MetaPlugin *p, char **a)   { return cmd_focus_dir (p, a, 0, -1, LAYOUT_DIR_UP); }
static gboolean
cmd_focus_bottom (MetaPlugin *p, char **a){ return cmd_focus_dir (p, a, 0, 1, LAYOUT_DIR_DOWN); }

static gboolean
cmd_set_option (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();

  return layout && argv[1] && argv[2] &&
         meta_layout_manager_set_option (layout, argv[1], argv[2]);
}

static MetaWindow *
get_focus (MetaPlugin *plugin)
{
  return meta_display_get_focus_window (meta_plugin_get_display (plugin));
}

static gboolean
cmd_close_window (MetaPlugin *plugin, char **argv)
{
  MetaWindow *w = get_focus (plugin);

  if (!w)
    return FALSE;
  meta_window_delete (w, meta_display_get_current_time_roundtrip (
                           meta_plugin_get_display (plugin)));
  return TRUE;
}

/* Debug aid: knock the focused window out of place (watchdog test). */
static gboolean
cmd_debug_misplace (MetaPlugin *plugin, char **argv)
{
  MetaWindow *w = get_focus (plugin);
  MtkRectangle r;

  if (!w)
    return FALSE;
  meta_window_get_frame_rect (w, &r);
  meta_window_move_resize_frame (w, FALSE, r.x + 40, r.y + 30,
                                 r.width - 50, r.height - 20);
  return TRUE;
}

static gboolean
cmd_toggle_maximize (MetaPlugin *plugin, char **argv)
{
  MetaWindow *w = get_focus (plugin);

  if (!w)
    return FALSE;
  if (meta_window_is_maximized (w))
    meta_window_unmaximize (w);
  else if (meta_window_can_maximize (w))
    meta_window_maximize (w);
  return TRUE;
}

static gboolean
cmd_toggle_fullscreen (MetaPlugin *plugin, char **argv)
{
  MetaWindow *w = get_focus (plugin);

  if (!w)
    return FALSE;
  if (meta_window_is_fullscreen (w))
    meta_window_unmake_fullscreen (w);
  else
    meta_window_make_fullscreen (w);
  return TRUE;
}

static gboolean
cmd_minimize_window (MetaPlugin *plugin, char **argv)
{
  MetaWindow *w = get_focus (plugin);

  if (!w)
    return FALSE;
  meta_window_minimize (w);
  return TRUE;
}

static gboolean
activate_workspace_index (MetaPlugin *plugin,
                          int         index)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();

  if (layout)
    return meta_layout_manager_workspace (layout, index);

  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaWorkspaceManager *wm = meta_display_get_workspace_manager (display);
  MetaWorkspace *ws = meta_workspace_manager_get_workspace_by_index (wm, index);

  if (!ws)
    return FALSE;

  meta_workspace_activate (ws, meta_display_get_current_time_roundtrip (display));
  return TRUE;
}

static gboolean
activate_workspace_relative (MetaPlugin *plugin,
                             int         delta)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();

  if (layout)
    return meta_layout_manager_workspace_step (layout, delta);

  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaWorkspaceManager *wm = meta_display_get_workspace_manager (display);

  return activate_workspace_index (
    plugin, meta_workspace_manager_get_active_workspace_index (wm) + delta);
}

static gboolean
cmd_workspace_next (MetaPlugin *plugin, char **argv)
{
  return activate_workspace_relative (plugin, 1);
}

static gboolean
cmd_workspace_previous (MetaPlugin *plugin, char **argv)
{
  return activate_workspace_relative (plugin, -1);
}

static gboolean
cmd_workspace_back_and_forth (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();

  return layout && meta_layout_manager_workspace_back_and_forth (layout);
}

static gboolean
cmd_reload_config (MetaPlugin *plugin, char **argv)
{
  meta_plugin_events_emit (META_PLUGIN_EVENT_CONFIG_RELOADED);
  return TRUE;
}

/* "workspace N" — N is 1-based. */
static gboolean
cmd_workspace (MetaPlugin *plugin, char **argv)
{
  char *end = NULL;
  long n;

  if (!argv[1])
    return FALSE;

  n = strtol (argv[1], &end, 10);
  if (*end != '\0' || n < 1)
    {
      g_warning ("workspace: invalid index '%s'", argv[1]);
      return FALSE;
    }

  return activate_workspace_index (plugin, (int) n - 1);
}

/* "moveWindowToWorkspace N|next|previous [follow]" — N is 1-based. */
static gboolean
cmd_move_window_to_workspace (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();
  gboolean follow = argv[1] && argv[2] && g_str_equal (argv[2], "follow");
  char *end = NULL;
  long n;

  if (!layout || !argv[1])
    return FALSE;

  if (g_str_equal (argv[1], "next"))
    return meta_layout_manager_move_window_to_workspace_step (layout, 1, follow);
  if (g_str_equal (argv[1], "previous"))
    return meta_layout_manager_move_window_to_workspace_step (layout, -1, follow);

  n = strtol (argv[1], &end, 10);
  if (*end != '\0' || n < 1)
    {
      g_warning ("moveWindowToWorkspace: invalid index '%s'", argv[1]);
      return FALSE;
    }

  return meta_layout_manager_move_window_to_workspace (layout, (int) n - 1, follow);
}

static gboolean
cmd_layout_dump (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();

  if (!layout)
    return FALSE;

  meta_layout_manager_dump (layout);
  return TRUE;
}

static gboolean
cmd_layout_set (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();

  if (!layout || !argv[1])
    return FALSE;

  {
    MetaLayoutMode mode;

    return meta_layout_mode_from_name (argv[1], &mode) &&
           meta_layout_manager_set_mode (layout, mode);
  }
}

static gboolean
cmd_layout_toggle (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();

  return layout && meta_layout_manager_toggle_mode (layout);
}

static gboolean
cmd_toggle_floating (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();

  return layout && meta_layout_manager_toggle_floating (layout);
}

static gboolean
cmd_focus_monitor (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();

  return layout && argv[1] && meta_layout_manager_focus_monitor (layout, argv[1]);
}

static gboolean
cmd_move_window_to_monitor (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();

  return layout && argv[1] &&
         meta_layout_manager_move_window_to_monitor (layout, argv[1],
                                                     argv[2] && g_str_equal (argv[2], "follow"));
}

#define MONITOR_COMMANDS(Name, spec) \
  static gboolean cmd_focus_monitor_##Name (MetaPlugin *p, char **a) \
  { \
    MetaLayoutManager *l = meta_layout_manager_get (); \
    return l && meta_layout_manager_focus_monitor (l, spec); \
  } \
  static gboolean cmd_move_to_monitor_##Name (MetaPlugin *p, char **a) \
  { \
    MetaLayoutManager *l = meta_layout_manager_get (); \
    return l && meta_layout_manager_move_window_to_monitor (l, spec, a[1] && g_str_equal (a[1], "follow")); \
  }

MONITOR_COMMANDS (left, "left")
MONITOR_COMMANDS (right, "right")
MONITOR_COMMANDS (up, "up")
MONITOR_COMMANDS (down, "down")
MONITOR_COMMANDS (next, "next")
MONITOR_COMMANDS (previous, "previous")

#define DIR_COMMANDS(Name, D) \
  static gboolean cmd_swap_##Name (MetaPlugin *p, char **a) \
  { MetaLayoutManager *l = meta_layout_manager_get (); return l && meta_layout_manager_swap (l, D); } \
  static gboolean cmd_stack_##Name (MetaPlugin *p, char **a) \
  { MetaLayoutManager *l = meta_layout_manager_get (); return l && meta_layout_manager_stack_window (l, D); } \
  static gboolean cmd_move_##Name (MetaPlugin *p, char **a) \
  { MetaLayoutManager *l = meta_layout_manager_get (); return l && meta_layout_manager_move (l, D); } \
  static gboolean cmd_resize_##Name (MetaPlugin *p, char **a) \
  { \
    MetaLayoutManager *l = meta_layout_manager_get (); \
    return l && meta_layout_manager_resize (l, D, a[1] ? atoi (a[1]) : 0); \
  }

DIR_COMMANDS (left, LAYOUT_DIR_LEFT)
DIR_COMMANDS (right, LAYOUT_DIR_RIGHT)
DIR_COMMANDS (top, LAYOUT_DIR_UP)
DIR_COMMANDS (bottom, LAYOUT_DIR_DOWN)

static gboolean
cmd_toggle_orientation (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();

  return l && meta_layout_manager_toggle_orientation (l);
}

/* Debug: drive the interactive workspace slide without a touchpad.
 * slideBegin; slideUpdate <px>; slideEnd <-1|0|1> [velocity px/ms] */
static gboolean
cmd_slide_begin (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();

  return l && meta_layout_manager_grab_begin (l);
}

static gboolean
cmd_slide_update (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();

  if (!l || !argv[1])
    return FALSE;
  meta_layout_manager_grab_update (l, (float) g_ascii_strtod (argv[1], NULL));
  return TRUE;
}

static gboolean
cmd_slide_end (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();

  if (!l || !argv[1])
    return FALSE;
  meta_layout_manager_grab_end (l, atoi (argv[1]),
                                argv[2] ? (float) g_ascii_strtod (argv[2], NULL) : 0.f);
  return TRUE;
}

static gboolean
cmd_toggle_stack (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();

  return l && meta_layout_manager_toggle_stack (l);
}

static gboolean
cmd_unstack (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();

  return l && meta_layout_manager_unstack_window (l);
}

/* focusTab next|previous|<1-based number> */
static gboolean
cmd_focus_tab (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  const char *arg = argv[1];

  if (!l || !arg)
    return FALSE;
  if (g_str_equal (arg, "next"))
    return meta_layout_manager_focus_tab (l, 1, -1);
  if (g_str_equal (arg, "previous"))
    return meta_layout_manager_focus_tab (l, -1, -1);
  if (atoi (arg) >= 1)
    return meta_layout_manager_focus_tab (l, 0, atoi (arg) - 1);
  return FALSE;
}

/* moveTab left|right */
static gboolean
cmd_move_tab (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();

  if (!l || !argv[1])
    return FALSE;
  if (g_str_equal (argv[1], "left"))
    return meta_layout_manager_move_tab (l, -1);
  if (g_str_equal (argv[1], "right"))
    return meta_layout_manager_move_tab (l, 1);
  return FALSE;
}

/* setColumnWidth <0.1-1 | +delta | -delta | next | previous> (scrolling) */
static gboolean
cmd_set_column_width (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  double value;

  if (!l || !argv[1])
    return FALSE;
  if (g_str_equal (argv[1], "next"))
    return meta_layout_manager_cycle_column_width (l, 1);
  if (g_str_equal (argv[1], "previous"))
    return meta_layout_manager_cycle_column_width (l, -1);

  value = g_ascii_strtod (argv[1], NULL);
  if (argv[1][0] == '+' || argv[1][0] == '-')
    return (value > 0 || value < 0) &&
           meta_layout_manager_adjust_column_width (l, value);
  return value > 0 && meta_layout_manager_set_column_width (l, value);
}

static gboolean
cmd_center_column (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_center_column (l);
}

static gboolean
cmd_consume (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_consume_into_column (l);
}

static gboolean
cmd_expel (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_expel_from_column (l);
}

static gboolean
cmd_move_column_left (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_move_column (l, -1);
}

static gboolean
cmd_move_column_right (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_move_column (l, 1);
}

static gboolean
cmd_consume_or_expel_left (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_consume_or_expel (l, -1);
}

static gboolean
cmd_consume_or_expel_right (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_consume_or_expel (l, 1);
}

static gboolean
cmd_focus_column_first (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_focus_end_column (l, -1);
}

static gboolean
cmd_focus_column_last (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_focus_end_column (l, 1);
}

static gboolean
cmd_move_column_first (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_move_column_to_end (l, -1);
}

static gboolean
cmd_move_column_last (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_move_column_to_end (l, 1);
}

static gboolean
cmd_maximize_column (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_maximize_column (l);
}

static gboolean
cmd_expand_column (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_expand_column (l);
}

static gboolean
cmd_center_visible (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();
  return l && meta_layout_manager_center_visible_columns (l);
}

static gboolean
cmd_rotate_group (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();

  return l && meta_layout_manager_rotate_group (l, argv[1] && g_str_equal (argv[1], "reverse"));
}

static gboolean
cmd_move_workspace_to_monitor (MetaPlugin *plugin, char **argv)
{
  MetaLayoutManager *l = meta_layout_manager_get ();

  return l && argv[1] && meta_layout_manager_move_workspace_to_monitor (l, argv[1]);
}

static const Command commands[] = {
  { "exec", cmd_exec },
  { "focusWindowLeft", cmd_focus_left },
  { "focusWindowRight", cmd_focus_right },
  { "focusWindowTop", cmd_focus_top },
  { "focusWindowBottom", cmd_focus_bottom },
  { "closeWindow", cmd_close_window },
  { "toggleMaximize", cmd_toggle_maximize },
  { "debugMisplace", cmd_debug_misplace },
  { "toggleFullscreen", cmd_toggle_fullscreen },
  { "minimizeWindow", cmd_minimize_window },
  { "workspaceNext", cmd_workspace_next },
  { "workspacePrevious", cmd_workspace_previous },
  { "workspace", cmd_workspace },
  { "workspaceBackAndForth", cmd_workspace_back_and_forth },
  { "reloadConfig", cmd_reload_config },
  { "moveWindowToWorkspace", cmd_move_window_to_workspace },
  { "layoutDump", cmd_layout_dump },
  { "layoutSet", cmd_layout_set },
  { "swapWindowLeft", cmd_swap_left },
  { "moveWindowLeft", cmd_move_left },
  { "resizeWindowLeft", cmd_resize_left },
  { "swapWindowRight", cmd_swap_right },
  { "moveWindowRight", cmd_move_right },
  { "resizeWindowRight", cmd_resize_right },
  { "swapWindowTop", cmd_swap_top },
  { "moveWindowTop", cmd_move_top },
  { "resizeWindowTop", cmd_resize_top },
  { "swapWindowBottom", cmd_swap_bottom },
  { "moveWindowBottom", cmd_move_bottom },
  { "resizeWindowBottom", cmd_resize_bottom },
  { "toggleOrientation", cmd_toggle_orientation },
  { "rotateGroup", cmd_rotate_group },
  { "toggleStack", cmd_toggle_stack },
  { "stackWindowLeft", cmd_stack_left },
  { "stackWindowRight", cmd_stack_right },
  { "stackWindowTop", cmd_stack_top },
  { "stackWindowBottom", cmd_stack_bottom },
  { "unstackWindow", cmd_unstack },
  { "focusTab", cmd_focus_tab },
  { "moveTab", cmd_move_tab },
  { "setColumnWidth", cmd_set_column_width },
  { "centerColumn", cmd_center_column },
  { "consumeIntoColumn", cmd_consume },
  { "expelFromColumn", cmd_expel },
  { "moveColumnLeft", cmd_move_column_left },
  { "moveColumnRight", cmd_move_column_right },
  { "consumeOrExpelWindowLeft", cmd_consume_or_expel_left },
  { "consumeOrExpelWindowRight", cmd_consume_or_expel_right },
  { "focusColumnFirst", cmd_focus_column_first },
  { "focusColumnLast", cmd_focus_column_last },
  { "moveColumnToFirst", cmd_move_column_first },
  { "moveColumnToLast", cmd_move_column_last },
  { "maximizeColumn", cmd_maximize_column },
  { "expandColumn", cmd_expand_column },
  { "centerVisibleColumns", cmd_center_visible },
  { "slideBegin", cmd_slide_begin },
  { "slideUpdate", cmd_slide_update },
  { "slideEnd", cmd_slide_end },
  { "moveWorkspaceToMonitor", cmd_move_workspace_to_monitor },
  { "focusMonitorLeft", cmd_focus_monitor_left },
  { "moveWindowToMonitorLeft", cmd_move_to_monitor_left },
  { "focusMonitorRight", cmd_focus_monitor_right },
  { "moveWindowToMonitorRight", cmd_move_to_monitor_right },
  { "focusMonitorUp", cmd_focus_monitor_up },
  { "moveWindowToMonitorUp", cmd_move_to_monitor_up },
  { "focusMonitorDown", cmd_focus_monitor_down },
  { "moveWindowToMonitorDown", cmd_move_to_monitor_down },
  { "focusMonitorNext", cmd_focus_monitor_next },
  { "moveWindowToMonitorNext", cmd_move_to_monitor_next },
  { "focusMonitorPrevious", cmd_focus_monitor_previous },
  { "moveWindowToMonitorPrevious", cmd_move_to_monitor_previous },
  { "focusMonitor", cmd_focus_monitor },
  { "moveWindowToMonitor", cmd_move_window_to_monitor },
  { "setOption", cmd_set_option },
  { "layoutToggle", cmd_layout_toggle },
  { "toggleFloating", cmd_toggle_floating },
};

static const Command *
find_command (const char *name)
{
  int i;

  for (i = 0; i < G_N_ELEMENTS (commands); i++)
    {
      if (g_str_equal (commands[i].name, name))
        return &commands[i];
    }

  return NULL;
}

gboolean
meta_commands_is_known (const char *command)
{
  g_auto (GStrv) argv = NULL;

  if (!g_shell_parse_argv (command, NULL, &argv, NULL) || !argv || !argv[0])
    return FALSE;

  return find_command (argv[0]) != NULL;
}

MetaCommandResult
meta_commands_dispatch_full (MetaPlugin         *plugin,
                             const char         *command,
                             MetaCommandFlags    flags)
{
  g_autoptr (GError) error = NULL;
  g_auto (GStrv) argv = NULL;
  const Command *cmd;

  /* No command (spawning, focus, workspace changes...) while locked. */
  if (meta_session_lock_is_active ())
    return META_COMMAND_DENIED;

  if (!command ||
      !g_shell_parse_argv (command, NULL, &argv, &error) || !argv || !argv[0])
    {
      g_warning ("Invalid command '%s': %s", command ? command : "(null)",
                 error ? error->message : "empty");
      return META_COMMAND_INVALID;
    }

  cmd = find_command (argv[0]);
  if (!cmd)
    {
      g_warning ("Unknown command '%s'", argv[0]);
      return META_COMMAND_UNKNOWN;
    }

  /* The only command that spawns processes. Keep this the single gate. */
  if ((flags & META_COMMAND_FLAG_NO_EXEC) && cmd->func == cmd_exec)
    return META_COMMAND_DENIED;

  return cmd->func (plugin, argv) ? META_COMMAND_OK : META_COMMAND_FAILED;
}

gboolean
meta_commands_dispatch (MetaPlugin *plugin,
                        const char *command)
{
  return meta_commands_dispatch_full (plugin, command, 0) == META_COMMAND_OK;
}
