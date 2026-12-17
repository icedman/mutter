/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * Startup commands, modelled on niri's spawn-at-startup / spawn-sh-at-startup
 * and its environment block:
 *
 *   "environment": { "QT_QPA_PLATFORM": "wayland", "DISPLAY": null }
 *   "autostart": [
 *     { "command": ["waybar"] },            argv, no shell (spawn-at-startup)
 *     { "sh": "swaybg -i ~/wall.png" },     via /bin/sh -c (spawn-sh-at-startup)
 *     { "exec": "kitty --class foo" }       shell-style split, no shell
 *   ]
 *
 * Commands run once per compositor start, never on config reload, with
 * WAYLAND_DISPLAY pointing at this compositor. Their stdout/stderr are
 * inherited so they land in the compositor's log.
 */

#include "config.h"

#include "compositor/mutterland/autostart.h"

#include <glib.h>
#include <json-glib/json-glib.h>
#include <string.h>

#include "compositor/mutterland/plugin-config.h"
#include "meta/display.h"
#include "meta/meta-context.h"
#include "meta/meta-wayland-compositor.h"
#include "wayland/meta-wayland.h"

struct _MetaAutostart
{
  MetaPlugin *plugin;
  JsonParser *parser;
  guint idle_id;
};

static int
compare_length_desc (gconstpointer a,
                     gconstpointer b)
{
  return (int) strlen (b) - (int) strlen (a);
}

/* Replaces every "$name" key of the "vars" object in @text. */
static char *
expand_vars (JsonObject *vars,
             const char *text)
{
  char *result = g_strdup (text);
  g_autoptr (GList) names = NULL;
  GList *l;

  if (!vars)
    return result;

  names = g_list_sort (json_object_get_members (vars), compare_length_desc);
  for (l = names; l; l = l->next)
    {
      JsonNode *node = json_object_get_member (vars, l->data);
      g_auto (GStrv) parts = NULL;
      char *replaced;

      if (!JSON_NODE_HOLDS_VALUE (node) ||
          json_node_get_value_type (node) != G_TYPE_STRING)
        continue;

      parts = g_strsplit (result, l->data, -1);
      replaced = g_strjoinv (json_node_get_string (node), parts);
      g_free (result);
      result = replaced;
    }

  return result;
}

static void
apply_environment (JsonObject *root)
{
  JsonObject *env;
  g_autoptr (GList) names = NULL;
  GList *l;

  if (!json_object_has_member (root, "environment"))
    return;

  if (!JSON_NODE_HOLDS_OBJECT (json_object_get_member (root, "environment")))
    {
      g_warning ("'environment' must be an object");
      return;
    }

  env = json_object_get_object_member (root, "environment");
  names = json_object_get_members (env);
  for (l = names; l; l = l->next)
    {
      JsonNode *node = json_object_get_member (env, l->data);

      if (JSON_NODE_HOLDS_NULL (node))
        g_unsetenv (l->data);
      else if (JSON_NODE_HOLDS_VALUE (node) &&
               json_node_get_value_type (node) == G_TYPE_STRING)
        g_setenv (l->data, json_node_get_string (node), TRUE);
      else
        g_warning ("environment.%s must be a string or null", (char *) l->data);
    }
}

static char **
build_envp (MetaAutostart *self)
{
  MetaContext *context =
    meta_display_get_context (meta_plugin_get_display (self->plugin));
  MetaWaylandCompositor *wl = meta_context_get_wayland_compositor (context);
  const char *name = wl ? meta_wayland_get_wayland_display_name (wl) : NULL;
  char **envp = g_get_environ ();

  if (name && *name)
    envp = g_environ_setenv (envp, "WAYLAND_DISPLAY", name, TRUE);

  return envp;
}

static void
spawn (MetaAutostart  *self,
       JsonObject     *vars,
       JsonObject     *entry,
       guint           index)
{
  g_autoptr (GPtrArray) argv = g_ptr_array_new_with_free_func (g_free);
  g_auto (GStrv) envp = NULL;
  g_autoptr (GError) error = NULL;
  g_autofree char *label = NULL;

  if (json_object_has_member (entry, "command"))
    {
      JsonNode *node = json_object_get_member (entry, "command");
      JsonArray *array;
      guint i, n;

      if (!JSON_NODE_HOLDS_ARRAY (node))
        {
          g_warning ("autostart[%u]: 'command' must be an array of strings", index);
          return;
        }

      array = json_node_get_array (node);
      n = json_array_get_length (array);
      for (i = 0; i < n; i++)
        {
          JsonNode *el = json_array_get_element (array, i);

          if (!JSON_NODE_HOLDS_VALUE (el) ||
              json_node_get_value_type (el) != G_TYPE_STRING)
            {
              g_warning ("autostart[%u]: 'command' must be an array of strings", index);
              return;
            }
          g_ptr_array_add (argv, expand_vars (vars, json_node_get_string (el)));
        }
    }
  else if (json_object_has_member (entry, "sh") ||
           json_object_has_member (entry, "exec"))
    {
      gboolean is_sh = json_object_has_member (entry, "sh");
      const char *key = is_sh ? "sh" : "exec";
      JsonNode *node = json_object_get_member (entry, key);
      g_autofree char *text = NULL;

      if (!JSON_NODE_HOLDS_VALUE (node) ||
          json_node_get_value_type (node) != G_TYPE_STRING)
        {
          g_warning ("autostart[%u]: '%s' must be a string", index, key);
          return;
        }

      text = expand_vars (vars, json_node_get_string (node));
      if (is_sh)
        {
          g_ptr_array_add (argv, g_strdup ("/bin/sh"));
          g_ptr_array_add (argv, g_strdup ("-c"));
          g_ptr_array_add (argv, g_steal_pointer (&text));
        }
      else
        {
          g_auto (GStrv) parsed = NULL;
          int i;

          if (!g_shell_parse_argv (text, NULL, &parsed, &error))
            {
              g_warning ("autostart[%u]: %s", index, error->message);
              return;
            }
          for (i = 0; parsed[i]; i++)
            g_ptr_array_add (argv, g_strdup (parsed[i]));
        }
    }
  else
    {
      g_warning ("autostart[%u]: needs 'command', 'sh' or 'exec'", index);
      return;
    }

  if (argv->len == 0 || !((char *) argv->pdata[0])[0])
    {
      g_warning ("autostart[%u]: empty command", index);
      return;
    }

  label = g_strdup (argv->pdata[0]);
  g_ptr_array_add (argv, NULL);
  envp = build_envp (self);

  if (!g_spawn_async (NULL, (char **) argv->pdata, envp,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_CLOEXEC_PIPES |
                      G_SPAWN_STDIN_FROM_DEV_NULL,
                      NULL, NULL, NULL, &error))
    g_warning ("autostart[%u]: failed to run '%s': %s", index, label,
               error->message);
}

static gboolean
run_autostart (gpointer user_data)
{
  MetaAutostart *self = user_data;
  JsonObject *root, *vars = NULL;
  JsonArray *entries;
  guint i, n;

  self->idle_id = 0;

  if (!self->parser)
    return G_SOURCE_REMOVE;

  root = json_node_get_object (json_parser_get_root (self->parser));
  apply_environment (root);

  if (json_object_has_member (root, "vars") &&
      JSON_NODE_HOLDS_OBJECT (json_object_get_member (root, "vars")))
    vars = json_object_get_object_member (root, "vars");

  if (!json_object_has_member (root, "autostart"))
    return G_SOURCE_REMOVE;

  if (!JSON_NODE_HOLDS_ARRAY (json_object_get_member (root, "autostart")))
    {
      g_warning ("'autostart' must be an array");
      return G_SOURCE_REMOVE;
    }

  entries = json_object_get_array_member (root, "autostart");
  n = json_array_get_length (entries);
  for (i = 0; i < n; i++)
    {
      JsonNode *node = json_array_get_element (entries, i);

      if (!JSON_NODE_HOLDS_OBJECT (node))
        {
          g_warning ("autostart[%u]: must be an object", i);
          continue;
        }
      spawn (self, vars, json_node_get_object (node), i);
    }

  return G_SOURCE_REMOVE;
}

MetaAutostart *
meta_autostart_new (MetaPlugin *plugin)
{
  MetaAutostart *self = g_new0 (MetaAutostart, 1);

  self->plugin = plugin;
  self->parser = meta_plugin_config_load ();
  /* Defer so the compositor is fully up when clients start connecting. */
  self->idle_id = g_idle_add (run_autostart, self);

  return self;
}

void
meta_autostart_free (MetaAutostart *self)
{
  if (!self)
    return;

  g_clear_handle_id (&self->idle_id, g_source_remove);
  g_clear_object (&self->parser);
  g_free (self);
}
