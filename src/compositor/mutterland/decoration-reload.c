/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/decoration-reload.h"

#include <gio/gio.h>

#include "compositor/mutterland/plugin-config.h"
#include "compositor/mutterland/plugin-events.h"
#include "compositor/mutterland/xdg-decoration.h"
#include "meta/compositor.h"
#include "meta/display.h"

#define RELOAD_DELAY_MS 200

struct _MetaDecorationReload
{
  MetaDisplay *display;
  MetaTitlebar *titlebar;
  MetaBorderStyle *border_style;

  GFile *file;
  GFileMonitor *monitor;
  /* The GTK config directories, for "gtk_colors". */
  GFileMonitor *gtk_monitors[2];
  guint timeout_id;
  guint events_id;
};

static void
apply (MetaDecorationReload *reload)
{
  MetaCompositor *compositor = meta_display_get_compositor (reload->display);
  g_autoptr (JsonParser) parser = NULL;
  g_autoptr (GList) windows = NULL;
  GList *l;

  /* A missing or half written file must not reset every window. */
  parser = meta_plugin_config_load ();
  if (!parser)
    return;

  meta_border_style_load (reload->border_style);
  meta_titlebar_reload (reload->titlebar);
  /* After the titlebar: the modes follow "ssd", the heights the modes. */
  meta_xdg_decoration_reload ();

  windows = meta_display_list_all_windows (reload->display);
  for (l = windows; l; l = l->next)
    meta_titlebar_update (l->data);

  for (l = meta_compositor_get_window_actors (compositor); l; l = l->next)
    {
      MetaWindowActor *window_actor = l->data;

      if (meta_window_actor_is_destroyed (window_actor))
        continue;

      meta_titlebar_window_reload (window_actor);
      meta_window_border_update (window_actor, reload->border_style);
    }
}

static gboolean
on_timeout (gpointer user_data)
{
  MetaDecorationReload *reload = user_data;

  reload->timeout_id = 0;
  apply (reload);

  return G_SOURCE_REMOVE;
}

static void
queue_apply (MetaDecorationReload *reload)
{
  /* Editors write in several steps: debounce. */
  g_clear_handle_id (&reload->timeout_id, g_source_remove);
  reload->timeout_id = g_timeout_add (RELOAD_DELAY_MS, on_timeout, reload);
}

static gboolean
is_css (GFile *file)
{
  g_autofree char *name = file ? g_file_get_basename (file) : NULL;

  return name && g_str_has_suffix (name, ".css");
}

/* Directories and not gtk.css itself: it is often a link to, or imports, the
 * file that theme tools rewrite. */
static void
on_gtk_dir_changed (GFileMonitor         *monitor,
                    GFile                *file,
                    GFile                *other_file,
                    GFileMonitorEvent     event,
                    MetaDecorationReload *reload)
{
  if (!meta_titlebar_uses_gtk_colors ())
    return;

  if (event == G_FILE_MONITOR_EVENT_RENAMED)
    file = other_file;
  else if (event != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT &&
           event != G_FILE_MONITOR_EVENT_CREATED &&
           event != G_FILE_MONITOR_EVENT_MOVED_IN &&
           event != G_FILE_MONITOR_EVENT_DELETED)
    return;

  if (is_css (file))
    queue_apply (reload);
}

static void
on_file_changed (GFileMonitor         *monitor,
                 GFile                *file,
                 GFile                *other_file,
                 GFileMonitorEvent     event,
                 MetaDecorationReload *reload)
{
  if (event != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT &&
      event != G_FILE_MONITOR_EVENT_CREATED &&
      event != G_FILE_MONITOR_EVENT_MOVED_IN &&
      /* Saved by renaming another file over it. */
      !(event == G_FILE_MONITOR_EVENT_RENAMED && other_file &&
        g_file_equal (other_file, reload->file)))
    return;

  queue_apply (reload);
}

static void
on_plugin_event (MetaPluginEventType type,
                 gpointer            user_data)
{
  MetaDecorationReload *reload = user_data;

  if (type != META_PLUGIN_EVENT_CONFIG_RELOADED)
    return;

  g_clear_handle_id (&reload->timeout_id, g_source_remove);
  apply (reload);
}

MetaDecorationReload *
meta_decoration_reload_new (MetaPlugin      *plugin,
                            MetaTitlebar    *titlebar,
                            MetaBorderStyle *border_style)
{
  MetaDecorationReload *reload = g_new0 (MetaDecorationReload, 1);
  g_autofree char *path = NULL;
  g_autoptr (GError) error = NULL;
  int i;

  reload->display = meta_plugin_get_display (plugin);
  reload->titlebar = titlebar;
  reload->border_style = border_style;

  path = g_build_filename (g_get_user_config_dir (), "mutterland",
                           "config.json", NULL);
  reload->file = g_file_new_for_path (path);
  reload->monitor = g_file_monitor_file (reload->file,
                                         G_FILE_MONITOR_WATCH_MOVES,
                                         NULL, &error);
  if (reload->monitor)
    g_signal_connect (reload->monitor, "changed",
                      G_CALLBACK (on_file_changed), reload);
  else
    g_warning ("Not watching %s: %s", path, error->message);

  for (i = 0; i < G_N_ELEMENTS (reload->gtk_monitors); i++)
    {
      static const char *versions[] = { "gtk-3.0", "gtk-4.0" };
      g_autofree char *dir_path =
        g_build_filename (g_get_user_config_dir (), versions[i], NULL);
      g_autoptr (GFile) dir = g_file_new_for_path (dir_path);

      reload->gtk_monitors[i] =
        g_file_monitor_directory (dir, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
      if (reload->gtk_monitors[i])
        g_signal_connect (reload->gtk_monitors[i], "changed",
                          G_CALLBACK (on_gtk_dir_changed), reload);
    }

  reload->events_id = meta_plugin_events_connect (on_plugin_event, reload);

  return reload;
}

void
meta_decoration_reload_free (MetaDecorationReload *reload)
{
  int i;

  if (!reload)
    return;

  for (i = 0; i < G_N_ELEMENTS (reload->gtk_monitors); i++)
    g_clear_object (&reload->gtk_monitors[i]);

  meta_plugin_events_disconnect (reload->events_id);
  g_clear_handle_id (&reload->timeout_id, g_source_remove);
  g_clear_object (&reload->monitor);
  g_clear_object (&reload->file);
  g_free (reload);
}
