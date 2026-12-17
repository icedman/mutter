/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/plugin-events.h"

typedef struct
{
  guint id;
  MetaPluginEventFunc func;
  gpointer user_data;
  gboolean removed;
} Listener;

static GPtrArray *listeners;
static guint next_id = 1;
static int emitting;

guint
meta_plugin_events_connect (MetaPluginEventFunc func,
                            gpointer            user_data)
{
  Listener *l = g_new0 (Listener, 1);

  if (!listeners)
    listeners = g_ptr_array_new_with_free_func (g_free);

  l->id = next_id++;
  l->func = func;
  l->user_data = user_data;
  g_ptr_array_add (listeners, l);
  return l->id;
}

void
meta_plugin_events_disconnect (guint id)
{
  guint i;

  if (!listeners)
    return;

  for (i = 0; i < listeners->len; i++)
    {
      Listener *l = g_ptr_array_index (listeners, i);

      if (l->id != id)
        continue;

      /* Mark during emission, free afterwards. */
      if (emitting)
        l->removed = TRUE;
      else
        g_ptr_array_remove_index (listeners, i);
      return;
    }
}

void
meta_plugin_events_emit (MetaPluginEventType type)
{
  guint i, n;

  if (!listeners || listeners->len == 0)
    return;

  emitting++;
  n = listeners->len; /* listeners added during emission see later events */
  for (i = 0; i < n; i++)
    {
      Listener *l = g_ptr_array_index (listeners, i);

      if (!l->removed)
        l->func (type, l->user_data);
    }
  emitting--;

  if (emitting == 0)
    {
      for (i = listeners->len; i > 0; i--)
        {
          Listener *l = g_ptr_array_index (listeners, i - 1);

          if (l->removed)
            g_ptr_array_remove_index (listeners, i - 1);
        }
    }
}
