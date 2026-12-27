/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#pragma once

#include "meta/meta-plugin.h"

/* Interactive workspace switch implemented by the default plugin. The
 * previous, current and next workspaces are laid out side by side (or stacked,
 * see grab_is_vertical) and slid by the caller until the gesture ends. */

/* Whether workspaces are currently arranged top to bottom. */
gboolean meta_default_plugin_grab_is_vertical (MetaPlugin *plugin);


/* Returns FALSE if a switch is already in progress. */
gboolean meta_default_plugin_grab_begin  (MetaPlugin *plugin);

/* Offset in pixels along the slide axis; positive reveals the previous workspace. */
void     meta_default_plugin_grab_update (MetaPlugin *plugin,
                                          float       offset);

/* direction: -1 previous workspace, 1 next, 0 snap back. If there is no
 * workspace in that direction the grab snaps back. */
void     meta_default_plugin_grab_end    (MetaPlugin *plugin,
                                          int         direction,
                                          float       velocity);
