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
#include "meta/window.h"

typedef struct _MetaXdgDecoration MetaXdgDecoration;

MetaXdgDecoration * meta_xdg_decoration_new  (MetaPlugin        *plugin);
void                meta_xdg_decoration_free (MetaXdgDecoration *decoration);

/* TRUE if the client of @window negotiated server-side decoration. */
gboolean            meta_xdg_decoration_window_is_ssd (MetaWindow *window);

/* Sends the new mode to toplevels for which a config change altered it. */
void meta_xdg_decoration_reload (void);
