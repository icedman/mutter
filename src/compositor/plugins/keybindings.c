/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/plugins/keybindings.h"

#include <string.h>

#include "clutter/clutter.h"
#include "compositor/plugins/commands.h"
#include "compositor/plugins/plugin-config.h"
#include "meta/display.h"

struct _MetaKeybindings
{
  MetaPlugin *plugin;
  MetaDisplay *display;
  GHashTable *actions; /* guint action id -> char *command */
  gulong activated_id;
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

MetaKeybindings *
meta_keybindings_new (MetaPlugin *plugin)
{
  g_autoptr (JsonParser) parser = meta_plugin_config_load ();
  MetaKeybindings *self;
  JsonObject *root, *vars = NULL;
  JsonArray *bindings;
  guint i;

  if (!parser)
    return NULL;

  root = json_node_get_object (json_parser_get_root (parser));
  if (!json_object_has_member (root, "bindings"))
    return NULL;

  if (!JSON_NODE_HOLDS_ARRAY (json_object_get_member (root, "bindings")))
    {
      g_warning ("'bindings' must be an array");
      return NULL;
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

  self = g_new0 (MetaKeybindings, 1);
  self->plugin = plugin;
  self->display = meta_plugin_get_display (plugin);
  self->actions = g_hash_table_new_full (NULL, NULL, NULL, g_free);
  self->activated_id =
    g_signal_connect (self->display, "accelerator-activated",
                      G_CALLBACK (on_accelerator_activated), self);

  for (i = 0; i < json_array_get_length (bindings); i++)
    register_binding (self, vars, json_array_get_element (bindings, i), i);

  return self;
}

void
meta_keybindings_free (MetaKeybindings *self)
{
  GHashTableIter iter;
  gpointer key;

  if (!self)
    return;

  g_clear_signal_handler (&self->activated_id, self->display);

  g_hash_table_iter_init (&iter, self->actions);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    meta_display_ungrab_accelerator (self->display, GPOINTER_TO_UINT (key));

  g_hash_table_unref (self->actions);
  g_free (self);
}
