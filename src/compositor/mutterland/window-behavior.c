/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/window-behavior.h"

#include <gio/gio.h>
#include <json-glib/json-glib.h>

#include "meta/prefs.h"

static gboolean maximize_on_double_click = TRUE;

gboolean
meta_window_behavior_maximize_on_double_click (void)
{
  return maximize_on_double_click;
}

static gboolean
get_bool (JsonObject *obj,
          const char *path,
          const char *key,
          gboolean   *out)
{
  JsonNode *node;

  if (!json_object_has_member (obj, key))
    return FALSE;

  node = json_object_get_member (obj, key);
  if (!JSON_NODE_HOLDS_VALUE (node) ||
      json_node_get_value_type (node) != G_TYPE_BOOLEAN)
    {
      g_warning ("%s: '%s' must be a boolean", path, key);
      return FALSE;
    }

  *out = json_node_get_boolean (node);
  return TRUE;
}

void
meta_window_behavior_load (void)
{
  g_autofree char *path = NULL;
  g_autoptr (JsonParser) parser = NULL;
  g_autoptr (GError) error = NULL;
  JsonNode *root;
  JsonObject *obj;
  gboolean value;

  path = g_build_filename (g_get_user_config_dir (), "mutterland",
                           "config.json", NULL);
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

  if (get_bool (obj, path, "focus_follows_mouse", &value))
    {
      meta_prefs_override_focus_mode (value ? G_DESKTOP_FOCUS_MODE_SLOPPY
                                            : G_DESKTOP_FOCUS_MODE_CLICK);
    }

  if (json_object_has_member (obj, "focus_mode"))
    {
      const char *mode = json_object_get_string_member_with_default (obj,
                                                                     "focus_mode",
                                                                     "");

      if (g_str_equal (mode, "click"))
        meta_prefs_override_focus_mode (G_DESKTOP_FOCUS_MODE_CLICK);
      else if (g_str_equal (mode, "sloppy"))
        meta_prefs_override_focus_mode (G_DESKTOP_FOCUS_MODE_SLOPPY);
      else if (g_str_equal (mode, "mouse"))
        meta_prefs_override_focus_mode (G_DESKTOP_FOCUS_MODE_MOUSE);
      else
        g_warning ("%s: invalid focus_mode '%s' (click|sloppy|mouse)",
                   path, mode);
    }

  if (get_bool (obj, path, "raise_on_click", &value))
    meta_prefs_override_raise_on_click (value);

  get_bool (obj, path, "maximize_on_double_click", &maximize_on_double_click);
}
