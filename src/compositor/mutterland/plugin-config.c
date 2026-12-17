/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/plugin-config.h"

JsonParser *
meta_plugin_config_load (void)
{
  g_autofree char *path = NULL;
  g_autoptr (JsonParser) parser = NULL;
  g_autoptr (GError) error = NULL;
  JsonNode *root;

  path = g_build_filename (g_get_user_config_dir (), "mutterland",
                           "config.json", NULL);
  if (!g_file_test (path, G_FILE_TEST_IS_REGULAR))
    return NULL;

  parser = json_parser_new ();
  if (!json_parser_load_from_file (parser, path, &error))
    {
      g_warning ("Failed to parse %s: %s", path, error->message);
      return NULL;
    }

  root = json_parser_get_root (parser);
  if (!root || !JSON_NODE_HOLDS_OBJECT (root))
    return NULL;

  return g_steal_pointer (&parser);
}

gboolean
meta_plugin_config_protocol_enabled (const char *name,
                                     gboolean    default_value)
{
  g_autoptr (JsonParser) parser = meta_plugin_config_load ();
  JsonObject *root, *protocols;
  JsonNode *node;

  if (!parser)
    return default_value;

  root = json_node_get_object (json_parser_get_root (parser));
  node = json_object_get_member (root, "protocols");
  if (!node || !JSON_NODE_HOLDS_OBJECT (node))
    return default_value;

  protocols = json_node_get_object (node);
  node = json_object_get_member (protocols, name);
  if (!node || !JSON_NODE_HOLDS_VALUE (node) ||
      json_node_get_value_type (node) != G_TYPE_BOOLEAN)
    return default_value;

  return json_node_get_boolean (node);
}
