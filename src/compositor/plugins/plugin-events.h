/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * Tiny in-plugin event bus (see agents/IPC.md §4.1). Features announce that
 * *their* state changed; they never call each other. Events carry no payload:
 * listeners (the IPC core) re-read the state they care about and diff it.
 */

#pragma once

#include <glib.h>

typedef enum
{
  /* The layout manager's model changed (workspace, monitor, mode, floating). */
  META_PLUGIN_EVENT_LAYOUT_CHANGED,
  /* The configuration was (re)loaded. */
  META_PLUGIN_EVENT_CONFIG_RELOADED,
} MetaPluginEventType;

typedef void (* MetaPluginEventFunc) (MetaPluginEventType type,
                                      gpointer            user_data);

guint meta_plugin_events_connect    (MetaPluginEventFunc func,
                                     gpointer            user_data);
void  meta_plugin_events_disconnect (guint               id);

/* Cheap; safe to call from anywhere on the main thread, also with no
 * listeners and from within a listener. */
void  meta_plugin_events_emit       (MetaPluginEventType type);
