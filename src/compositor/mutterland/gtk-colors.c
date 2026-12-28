/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/gtk-colors.h"

#include <string.h>

/* Bounds @import chains and @name references, loops included. */
#define MAX_DEPTH 8

static void load_file (GHashTable *colors,
                       const char *path,
                       int         depth);

static void
import_file (GHashTable *colors,
             const char *from,
             const char *statement,
             int         depth)
{
  /* "file", url("file") or url(file) */
  g_autoptr (GRegex) regex =
    g_regex_new ("^(?:url\\(\\s*)?[\"']?([^\"')]+)", 0, 0, NULL);
  g_autoptr (GMatchInfo) match = NULL;
  g_autofree char *name = NULL;
  g_autofree char *dir = NULL;
  g_autofree char *path = NULL;

  if (!g_regex_match (regex, statement, 0, &match))
    return;

  name = g_match_info_fetch (match, 1);
  dir = g_path_get_dirname (from);
  path = g_canonicalize_filename (name, dir);
  load_file (colors, path, depth + 1);
}

static void
load_file (GHashTable *colors,
           const char *path,
           int         depth)
{
  g_autoptr (GRegex) comments = NULL;
  g_autofree char *contents = NULL;
  g_autofree char *css = NULL;
  g_auto (GStrv) statements = NULL;
  int i;

  if (depth > MAX_DEPTH || !g_file_test (path, G_FILE_TEST_IS_REGULAR) ||
      !g_file_get_contents (path, &contents, NULL, NULL))
    return;

  comments = g_regex_new ("/\\*.*?\\*/", G_REGEX_DOTALL, 0, NULL);
  css = g_regex_replace_literal (comments, contents, -1, 0, " ", 0, NULL);
  if (!css)
    return;

  /* Rules end up glued to the statement after them, after the last brace. */
  statements = g_strsplit (css, ";", -1);
  for (i = 0; statements[i]; i++)
    {
      char *statement = strrchr (statements[i], '}');

      statement = g_strstrip (statement ? statement + 1 : statements[i]);

      if (g_str_has_prefix (statement, "@import"))
        {
          import_file (colors, path,
                       g_strchug (statement + strlen ("@import")), depth);
        }
      else if (g_str_has_prefix (statement, "@define-color"))
        {
          char *name = g_strchug (statement + strlen ("@define-color"));
          char *value = name + strcspn (name, " \t\r\n");

          if (!*value)
            continue;
          *value++ = '\0';
          g_hash_table_insert (colors, g_strdup (name),
                               g_strdup (g_strstrip (value)));
        }
    }
}

GHashTable *
meta_gtk_colors_load (void)
{
  static const char *versions[] = { "gtk-3.0", "gtk-4.0" };
  GHashTable *colors = g_hash_table_new_full (g_str_hash, g_str_equal,
                                              g_free, g_free);
  int i;

  for (i = 0; i < G_N_ELEMENTS (versions); i++)
    {
      g_autofree char *path = g_build_filename (g_get_user_config_dir (),
                                                versions[i], "gtk.css", NULL);

      load_file (colors, path, 0);
    }

  return colors;
}

gboolean
meta_gtk_colors_lookup (GHashTable *colors,
                        const char *name,
                        CoglColor  *color)
{
  const char *value = g_hash_table_lookup (colors, name);
  int depth;

  for (depth = 0; value && value[0] == '@' && depth < MAX_DEPTH; depth++)
    value = g_hash_table_lookup (colors, value + 1);

  return value && value[0] != '@' && cogl_color_from_string (color, value);
}
