/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/keybindings.h"

#include <gio/gio.h>
#include <string.h>

#include "clutter/clutter.h"
#include "compositor/mutterland/commands.h"
#include "compositor/mutterland/plugin-config.h"
#include "compositor/mutterland/plugin-events.h"
#include "meta/display.h"

struct _MetaKeybindings
{
  MetaPlugin *plugin;
  MetaDisplay *display;
  GHashTable *actions; /* guint action id -> char *command */
  gulong activated_id;
  guint register_id;
  guint events_id;
  gboolean deferred;
};

static void
on_accelerator_activated (MetaDisplay      *display,
                          guint             action,
                          ClutterInputDevice *device,
                          guint             timestamp,
                          MetaKeybindings  *self)
{
  const char *command = g_hash_table_lookup (self->actions,
                                             GUINT_TO_POINTER (action));

  if (command)
    meta_commands_dispatch (self->plugin, command);
}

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

  /* Longest names first so "$term2" is not clobbered by "$term". */
  names = json_object_get_members (vars);
  names = g_list_sort (names, compare_length_desc);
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
register_binding (MetaKeybindings *self,
                  JsonObject      *vars,
                  JsonNode        *node,
                  guint            index)
{
  JsonObject *obj;
  const char *keys, *dispatch;
  g_autofree char *command = NULL;
  g_autofree char *accelerator = NULL;
  guint action;

  if (!JSON_NODE_HOLDS_OBJECT (node))
    {
      g_warning ("bindings[%u]: must be an object", index);
      return;
    }

  obj = json_node_get_object (node);
  keys = json_object_get_string_member_with_default (obj, "keys", NULL);
  dispatch = json_object_get_string_member_with_default (obj, "dispatch", NULL);
  if (!keys || !dispatch)
    {
      g_warning ("bindings[%u]: 'keys' and 'dispatch' are required strings", index);
      return;
    }

  accelerator = expand_vars (vars, keys);
  command = expand_vars (vars, dispatch);

  if (!meta_commands_is_known (command))
    {
      g_warning ("bindings[%u]: unknown command '%s'", index, command);
      return;
    }

  action = meta_display_grab_accelerator (self->display, accelerator,
                                          META_KEY_BINDING_NONE);
  if (action == META_KEYBINDING_ACTION_NONE)
    {
      g_warning ("bindings[%u]: cannot grab '%s' (invalid or already in use)",
                 index, accelerator);
      return;
    }

  g_hash_table_insert (self->actions, GUINT_TO_POINTER (action),
                       g_steal_pointer (&command));
}

static const char * const gsettings_keybinding_schemas[] = {
  "org.gnome.desktop.wm.keybindings",
  "org.gnome.mutter.keybindings",
  "org.gnome.mutter.wayland.keybindings",
  NULL
};

/*
 * Empties every keybinding key in Mutter's keybinding schemas so that only
 * the config file's bindings are active. This is only safe with the
 * in-process memory backend (GSETTINGS_BACKEND=memory), where writes never
 * reach dconf; with any other backend it would clobber the user's settings,
 * so it refuses. VT switching (switch-to-session-*) is left alone so a
 * native session can always escape to a console.
 */
static gboolean
clear_gsettings_keybindings (void)
{
  GSettingsSchemaSource *source = g_settings_schema_source_get_default ();
  const char *backend_name = g_getenv ("GSETTINGS_BACKEND");
  const char *empty[] = { NULL };
  int i;

  if (g_strcmp0 (backend_name, "memory") != 0)
    {
      g_warning ("GSettings keybindings left active: GSETTINGS_BACKEND is '%s', "
                 "start mutter with GSETTINGS_BACKEND=memory to ignore them",
                 backend_name ? backend_name : "(unset)");
      return FALSE;
    }

  for (i = 0; gsettings_keybinding_schemas[i]; i++)
    {
      g_autoptr (GSettingsSchema) schema =
        g_settings_schema_source_lookup (source,
                                         gsettings_keybinding_schemas[i],
                                         TRUE);
      g_autoptr (GSettings) settings = NULL;
      g_auto (GStrv) keys = NULL;
      int k;

      if (!schema)
        continue;

      settings = g_settings_new_full (schema, NULL, NULL);
      keys = g_settings_schema_list_keys (schema);
      for (k = 0; keys[k]; k++)
        {
          g_autoptr (GSettingsSchemaKey) key =
            g_settings_schema_get_key (schema, keys[k]);

          if (g_str_has_prefix (keys[k], "switch-to-session-") ||
              !g_variant_type_equal (g_settings_schema_key_get_value_type (key),
                                     G_VARIANT_TYPE_STRING_ARRAY))
            continue;

          g_settings_set_strv (settings, keys[k], empty);
        }
    }

  return TRUE;
}

/* Parses and grabs the "bindings" array; returns FALSE if there is none. */
static gboolean
register_all (MetaKeybindings *self,
              JsonParser      *parser)
{
  JsonObject *root = json_node_get_object (json_parser_get_root (parser));
  JsonObject *vars = NULL;
  JsonArray *bindings;
  guint i;

  if (!json_object_has_member (root, "bindings"))
    return FALSE;

  if (!JSON_NODE_HOLDS_ARRAY (json_object_get_member (root, "bindings")))
    {
      g_warning ("'bindings' must be an array");
      return FALSE;
    }
  bindings = json_object_get_array_member (root, "bindings");

  if (json_object_has_member (root, "vars"))
    {
      JsonNode *n = json_object_get_member (root, "vars");

      if (JSON_NODE_HOLDS_OBJECT (n))
        vars = json_node_get_object (n);
      else
        g_warning ("'vars' must be an object");
    }

  if (clear_gsettings_keybindings ())
    self->deferred = TRUE;

  if (!self->deferred)
    {
      for (i = 0; i < json_array_get_length (bindings); i++)
        register_binding (self, vars, json_array_get_element (bindings, i), i);
    }

  return TRUE;
}

static gboolean
register_deferred (gpointer user_data)
{
  MetaKeybindings *self = user_data;
  g_autoptr (JsonParser) parser = meta_plugin_config_load ();
  JsonObject *root, *vars = NULL;
  JsonArray *bindings;
  guint i;

  self->register_id = 0;
  if (!parser)
    return G_SOURCE_REMOVE;

  root = json_node_get_object (json_parser_get_root (parser));
  bindings = json_object_get_array_member (root, "bindings");
  if (json_object_has_member (root, "vars") &&
      JSON_NODE_HOLDS_OBJECT (json_object_get_member (root, "vars")))
    vars = json_object_get_object_member (root, "vars");

  for (i = 0; i < json_array_get_length (bindings); i++)
    register_binding (self, vars, json_array_get_element (bindings, i), i);

  return G_SOURCE_REMOVE;
}

/* Structural check of one binding, as register_binding() does before it
 * grabs: used by a reload so that nothing is touched if any entry is bad. */
static gboolean
binding_is_valid (JsonObject *vars,
                  JsonNode   *node,
                  guint       index)
{
  JsonObject *obj;
  const char *keys, *dispatch;
  g_autofree char *command = NULL;

  if (!JSON_NODE_HOLDS_OBJECT (node))
    {
      g_warning ("bindings[%u]: must be an object", index);
      return FALSE;
    }

  obj = json_node_get_object (node);
  keys = json_object_get_string_member_with_default (obj, "keys", NULL);
  dispatch = json_object_get_string_member_with_default (obj, "dispatch", NULL);
  if (!keys || !dispatch)
    {
      g_warning ("bindings[%u]: 'keys' and 'dispatch' are required strings", index);
      return FALSE;
    }

  command = expand_vars (vars, dispatch);
  if (!meta_commands_is_known (command))
    {
      g_warning ("bindings[%u]: unknown command '%s'", index, command);
      return FALSE;
    }
  return TRUE;
}

/* Re-reads the bindings. All or nothing as far as the file goes: unless
 * the file parses and every entry is structurally valid, the current
 * bindings stay. A key that cannot be grabbed (invalid or taken by someone
 * else) is skipped with a warning, as at startup. */
static void
keybindings_reload (MetaKeybindings *self)
{
  g_autoptr (JsonParser) parser = meta_plugin_config_load ();
  GHashTableIter iter;
  gpointer key;
  JsonObject *root, *vars = NULL;
  JsonArray *bindings;
  guint i;

  if (self->register_id)
    return; /* startup registration has not run yet */

  if (!parser)
    {
      g_message ("Keybindings: reload skipped (no valid config file), keeping current bindings");
      return;
    }

  root = json_node_get_object (json_parser_get_root (parser));
  if (!json_object_has_member (root, "bindings") ||
      !JSON_NODE_HOLDS_ARRAY (json_object_get_member (root, "bindings")))
    {
      g_warning ("Keybindings: reload rejected: 'bindings' must be an array, keeping current bindings");
      return;
    }
  bindings = json_object_get_array_member (root, "bindings");

  if (json_object_has_member (root, "vars"))
    {
      JsonNode *n = json_object_get_member (root, "vars");

      if (!JSON_NODE_HOLDS_OBJECT (n))
        {
          g_warning ("Keybindings: reload rejected: 'vars' must be an object, keeping current bindings");
          return;
        }
      vars = json_node_get_object (n);
    }

  for (i = 0; i < json_array_get_length (bindings); i++)
    {
      if (!binding_is_valid (vars, json_array_get_element (bindings, i), i))
        {
          g_warning ("Keybindings: reload rejected, keeping current bindings");
          return;
        }
    }

  g_hash_table_iter_init (&iter, self->actions);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    meta_display_ungrab_accelerator (self->display, GPOINTER_TO_UINT (key));
  g_hash_table_remove_all (self->actions);

  for (i = 0; i < json_array_get_length (bindings); i++)
    register_binding (self, vars, json_array_get_element (bindings, i), i);

  g_message ("Keybindings: reloaded (%u of %u bindings active)",
             g_hash_table_size (self->actions),
             json_array_get_length (bindings));
}

static void
on_plugin_event (MetaPluginEventType type,
                 gpointer            user_data)
{
  if (type == META_PLUGIN_EVENT_CONFIG_RELOADED)
    keybindings_reload (user_data);
}

MetaKeybindings *
meta_keybindings_new (MetaPlugin *plugin)
{
  g_autoptr (JsonParser) parser = meta_plugin_config_load ();
  MetaKeybindings *self;

  if (!parser)
    return NULL;

  self = g_new0 (MetaKeybindings, 1);
  self->plugin = plugin;
  self->display = meta_plugin_get_display (plugin);
  self->actions = g_hash_table_new_full (NULL, NULL, NULL, g_free);

  if (!register_all (self, parser))
    {
      g_hash_table_unref (self->actions);
      g_free (self);
      return NULL;
    }

  self->events_id = meta_plugin_events_connect (on_plugin_event, self);
  self->activated_id =
    g_signal_connect (self->display, "accelerator-activated",
                      G_CALLBACK (on_accelerator_activated), self);

  /* Mutter applies the emptied GSettings keys from idle callbacks; grabbing
   * before that finishes would collide with the stock bindings. */
  if (self->deferred)
    self->register_id = g_idle_add_full (G_PRIORITY_LOW, register_deferred,
                                         self, NULL);

  return self;
}

void
meta_keybindings_free (MetaKeybindings *self)
{
  GHashTableIter iter;
  gpointer key;

  if (!self)
    return;

  g_clear_handle_id (&self->register_id, g_source_remove);
  if (self->events_id)
    meta_plugin_events_disconnect (self->events_id);
  g_clear_signal_handler (&self->activated_id, self->display);

  g_hash_table_iter_init (&iter, self->actions);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    meta_display_ungrab_accelerator (self->display, GPOINTER_TO_UINT (key));

  g_hash_table_unref (self->actions);
  g_free (self);
}
