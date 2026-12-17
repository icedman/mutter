/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/wallpaper.h"

#include <gio/gio.h>
#include <gsettings-desktop-schemas/gdesktop-enums.h>
#include <json-glib/json-glib.h>
#include <string.h>

#include "compositor/mutterland/plugin-events.h"
#include "meta/display.h"
#include "meta/meta-background-actor.h"
#include "meta/meta-background-content.h"
#include "meta/meta-background-group.h"
#include "meta/meta-background.h"
#include "meta/meta-backend.h"
#include "meta/meta-context.h"
#include "meta/meta-monitor-manager.h"

#define RELOAD_DELAY_MS 200

typedef struct
{
  gboolean configured;        /* "background" key present */
  char *image;
  GDesktopBackgroundStyle style;
  GDesktopBackgroundShading shading;
  float color[4];
  float color2[4];
  gboolean vignette;
} WallpaperConfig;

struct _MetaWallpaper
{
  MetaPlugin *plugin;
  ClutterActor *group;
  WallpaperConfig config;

  char *config_path;
  GFileMonitor *monitor;
  guint reload_id;
  gulong monitors_handler;
  guint events_id;
  MetaMonitorManager *monitor_manager;
};

static void
config_clear (WallpaperConfig *config)
{
  g_clear_pointer (&config->image, g_free);
  *config = (WallpaperConfig) { 0 };
}

static gboolean
parse_color (const char *str,
             float       out[4])
{
  unsigned int r, g, b, a = 255;
  size_t len;

  if (!str || *str != '#')
    return FALSE;

  len = strlen (str);
  if (len == 7 && sscanf (str + 1, "%2x%2x%2x", &r, &g, &b) == 3)
    ;
  else if (len == 9 && sscanf (str + 1, "%2x%2x%2x%2x", &r, &g, &b, &a) == 4)
    ;
  else
    return FALSE;

  out[0] = r / 255.0f;
  out[1] = g / 255.0f;
  out[2] = b / 255.0f;
  out[3] = a / 255.0f;
  return TRUE;
}

static gboolean
parse_mode (const char              *str,
            GDesktopBackgroundStyle *out)
{
  static const struct { const char *name; GDesktopBackgroundStyle style; } modes[] = {
    { "zoom", G_DESKTOP_BACKGROUND_STYLE_ZOOM },
    { "fill", G_DESKTOP_BACKGROUND_STYLE_ZOOM },
    { "cover", G_DESKTOP_BACKGROUND_STYLE_ZOOM },
    { "scaled", G_DESKTOP_BACKGROUND_STYLE_SCALED },
    { "fit", G_DESKTOP_BACKGROUND_STYLE_SCALED },
    { "contain", G_DESKTOP_BACKGROUND_STYLE_SCALED },
    { "stretched", G_DESKTOP_BACKGROUND_STYLE_STRETCHED },
    { "stretch", G_DESKTOP_BACKGROUND_STYLE_STRETCHED },
    { "centered", G_DESKTOP_BACKGROUND_STYLE_CENTERED },
    { "center", G_DESKTOP_BACKGROUND_STYLE_CENTERED },
    { "wallpaper", G_DESKTOP_BACKGROUND_STYLE_WALLPAPER },
    { "tile", G_DESKTOP_BACKGROUND_STYLE_WALLPAPER },
    { "spanned", G_DESKTOP_BACKGROUND_STYLE_SPANNED },
  };
  size_t i;

  for (i = 0; i < G_N_ELEMENTS (modes); i++)
    {
      if (g_ascii_strcasecmp (str, modes[i].name) == 0)
        {
          *out = modes[i].style;
          return TRUE;
        }
    }

  return FALSE;
}

static char *
expand_path (const char *path)
{
  if (path[0] == '~' && (path[1] == '/' || path[1] == '\0'))
    return g_build_filename (g_get_home_dir (), path + 1, NULL);

  return g_strdup (path);
}

static void
config_load (MetaWallpaper *wallpaper)
{
  WallpaperConfig *config = &wallpaper->config;
  const char *path = wallpaper->config_path;
  g_autoptr (JsonParser) parser = NULL;
  g_autoptr (GError) error = NULL;
  JsonNode *root, *node;
  JsonObject *obj;

  config_clear (config);
  config->style = G_DESKTOP_BACKGROUND_STYLE_ZOOM;
  config->shading = G_DESKTOP_BACKGROUND_SHADING_SOLID;
  config->color[3] = config->color2[3] = 1.0f;

  if (!g_file_test (path, G_FILE_TEST_IS_REGULAR))
    return;

  parser = json_parser_new ();
  if (!json_parser_load_from_file (parser, path, &error))
    {
      g_warning ("Failed to parse %s: %s", path, error->message);
      return;
    }

  root = json_parser_get_root (parser);
  if (!root || !JSON_NODE_HOLDS_OBJECT (root))
    return;

  obj = json_node_get_object (root);
  if (!json_object_has_member (obj, "background"))
    return;

  config->configured = TRUE;
  node = json_object_get_member (obj, "background");

  if (JSON_NODE_HOLDS_VALUE (node) &&
      json_node_get_value_type (node) == G_TYPE_STRING)
    {
      config->image = expand_path (json_node_get_string (node));
      return;
    }

  if (!JSON_NODE_HOLDS_OBJECT (node))
    {
      g_warning ("%s: \"background\" must be a string or an object", path);
      return;
    }

  obj = json_node_get_object (node);

#define STR_MEMBER(name) \
  (json_object_has_member (obj, name) && \
   JSON_NODE_HOLDS_VALUE (json_object_get_member (obj, name)) && \
   json_node_get_value_type (json_object_get_member (obj, name)) == G_TYPE_STRING \
     ? json_object_get_string_member (obj, name) : NULL)

  {
    const char *s;

    if ((s = STR_MEMBER ("image")))
      config->image = expand_path (s);

    if ((s = STR_MEMBER ("mode")) && !parse_mode (s, &config->style))
      g_warning ("%s: invalid background mode '%s'", path, s);

    if ((s = STR_MEMBER ("color")) && !parse_color (s, config->color))
      g_warning ("%s: invalid background color '%s'", path, s);

    if ((s = STR_MEMBER ("color2")) && !parse_color (s, config->color2))
      g_warning ("%s: invalid background color2 '%s'", path, s);

    if ((s = STR_MEMBER ("shading")))
      {
        if (g_str_equal (s, "solid"))
          config->shading = G_DESKTOP_BACKGROUND_SHADING_SOLID;
        else if (g_str_equal (s, "vertical"))
          config->shading = G_DESKTOP_BACKGROUND_SHADING_VERTICAL;
        else if (g_str_equal (s, "horizontal"))
          config->shading = G_DESKTOP_BACKGROUND_SHADING_HORIZONTAL;
        else
          g_warning ("%s: invalid background shading '%s'", path, s);
      }
  }
#undef STR_MEMBER

  if (json_object_has_member (obj, "vignette"))
    {
      JsonNode *v = json_object_get_member (obj, "vignette");

      if (JSON_NODE_HOLDS_VALUE (v) &&
          json_node_get_value_type (v) == G_TYPE_BOOLEAN)
        config->vignette = json_node_get_boolean (v);
      else
        g_warning ("%s: background vignette must be a boolean", path);
    }
}

static void
rebuild (MetaWallpaper *wallpaper)
{
  MetaDisplay *display = meta_plugin_get_display (wallpaper->plugin);
  WallpaperConfig *config = &wallpaper->config;
  g_autoptr (GFile) file = NULL;
  GRand *rand = g_rand_new_with_seed (123456);
  int i, n;

  clutter_actor_destroy_all_children (wallpaper->group);

  if (config->image)
    file = g_file_new_for_path (config->image);

  n = meta_display_get_n_monitors (display);
  for (i = 0; i < n; i++)
    {
      MetaBackgroundContent *background_content;
      ClutterActor *actor;
      MetaBackground *background;
      MtkRectangle rect;
      CoglColor color, color2;

      meta_display_get_monitor_geometry (display, i, &rect);

      actor = meta_background_actor_new (display, i);
      background_content =
        META_BACKGROUND_CONTENT (clutter_actor_get_content (actor));

      clutter_actor_set_position (actor, rect.x, rect.y);
      clutter_actor_set_size (actor, rect.width, rect.height);

      background = meta_background_new (display);

      if (config->configured)
        {
          cogl_color_init_from_4f (&color, config->color[0], config->color[1],
                                   config->color[2], config->color[3]);
          cogl_color_init_from_4f (&color2, config->color2[0],
                                   config->color2[1], config->color2[2],
                                   config->color2[3]);
          meta_background_set_gradient (background, config->shading,
                                        &color, &color2);
          if (file)
            meta_background_set_file (background, file, config->style);
        }
      else
        {
          /* Legacy: reproducible random colour per monitor. Don't use
           * rand(): mesa calls srand() internally. */
          uint8_t blue = g_rand_int_range (rand, 0, 255);
          uint8_t green = g_rand_int_range (rand, 0, 255);
          uint8_t red = g_rand_int_range (rand, 0, 255);

          meta_background_set_color (background,
                                     &COGL_COLOR_INIT (red, green, blue, 255));
        }

      meta_background_content_set_background (background_content, background);
      g_object_unref (background);

      if (!config->configured || config->vignette)
        meta_background_content_set_vignette (background_content, TRUE,
                                              0.5, 0.5);

      clutter_actor_add_child (wallpaper->group, actor);
    }

  g_rand_free (rand);
}

static void
on_monitors_changed (MetaMonitorManager *monitor_manager,
                     MetaWallpaper      *wallpaper)
{
  rebuild (wallpaper);
}

static gboolean
reload_cb (gpointer user_data)
{
  MetaWallpaper *wallpaper = user_data;

  wallpaper->reload_id = 0;
  config_load (wallpaper);
  rebuild (wallpaper);

  return G_SOURCE_REMOVE;
}

static void
on_config_changed (GFileMonitor      *monitor,
                   GFile             *file,
                   GFile             *other_file,
                   GFileMonitorEvent  event,
                   MetaWallpaper     *wallpaper)
{
  if (event != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT &&
      event != G_FILE_MONITOR_EVENT_CREATED &&
      event != G_FILE_MONITOR_EVENT_MOVED_IN &&
      event != G_FILE_MONITOR_EVENT_DELETED)
    return;

  /* Editors write in several steps or replace the file: debounce. */
  g_clear_handle_id (&wallpaper->reload_id, g_source_remove);
  wallpaper->reload_id = g_timeout_add (RELOAD_DELAY_MS, reload_cb, wallpaper);
}

static void
on_plugin_event (MetaPluginEventType type,
                 gpointer            user_data)
{
  MetaWallpaper *wallpaper = user_data;

  /* Explicit reload (IPC ReloadConfig): don't wait for the file monitor. */
  if (type == META_PLUGIN_EVENT_CONFIG_RELOADED)
    {
      g_clear_handle_id (&wallpaper->reload_id, g_source_remove);
      config_load (wallpaper);
      rebuild (wallpaper);
    }
}

MetaWallpaper *
meta_wallpaper_new (MetaPlugin   *plugin,
                    ClutterActor *group)
{
  MetaWallpaper *wallpaper = g_new0 (MetaWallpaper, 1);
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaContext *context = meta_display_get_context (display);
  MetaBackend *backend = meta_context_get_backend (context);
  g_autoptr (GFile) file = NULL;
  g_autoptr (GError) error = NULL;

  wallpaper->plugin = plugin;
  wallpaper->group = group;
  wallpaper->config_path = g_build_filename (g_get_user_config_dir (),
                                             "mutterland", "config.json",
                                             NULL);

  config_load (wallpaper);

  wallpaper->monitor_manager = meta_backend_get_monitor_manager (backend);
  wallpaper->monitors_handler =
    g_signal_connect (wallpaper->monitor_manager, "monitors-changed",
                      G_CALLBACK (on_monitors_changed), wallpaper);

  file = g_file_new_for_path (wallpaper->config_path);
  wallpaper->monitor = g_file_monitor_file (file, G_FILE_MONITOR_WATCH_MOVES,
                                            NULL, &error);
  if (wallpaper->monitor)
    g_signal_connect (wallpaper->monitor, "changed",
                      G_CALLBACK (on_config_changed), wallpaper);
  else
    g_warning ("Not watching %s: %s", wallpaper->config_path, error->message);

  wallpaper->events_id = meta_plugin_events_connect (on_plugin_event, wallpaper);

  rebuild (wallpaper);

  return wallpaper;
}

void
meta_wallpaper_free (MetaWallpaper *wallpaper)
{
  if (!wallpaper)
    return;

  if (wallpaper->events_id)
    meta_plugin_events_disconnect (wallpaper->events_id);
  g_clear_handle_id (&wallpaper->reload_id, g_source_remove);
  g_clear_signal_handler (&wallpaper->monitors_handler,
                          wallpaper->monitor_manager);
  g_clear_object (&wallpaper->monitor);
  config_clear (&wallpaper->config);
  g_free (wallpaper->config_path);
  g_free (wallpaper);
}
