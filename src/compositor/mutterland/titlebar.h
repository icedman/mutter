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
#include "meta/meta-window-actor.h"
#include "meta/window.h"

/*
 * Server-side titlebars (agents/XDG-DECORATION.md), switched by "ssd" in
 * ~/.config/mutterland/config.json and styled by its "titlebar" object. Reserves
 * the space with meta_window_set_decoration_height() and paints the bar; the
 * corners are rounded by the window border effect.
 */
typedef struct _MetaTitlebar MetaTitlebar;

MetaTitlebar * meta_titlebar_new  (MetaPlugin   *plugin);
void           meta_titlebar_free (MetaTitlebar *titlebar);

/* "ssd": true, draw titlebars. */
gboolean meta_titlebar_enabled (void);

/* "titlebar": { "gtk_colors": true }. */
gboolean meta_titlebar_uses_gtk_colors (void);

/* "ssd": false, clients are told to draw their own. */
gboolean meta_titlebar_ssd_disabled (void);

/* Re-evaluates whether @window gets a titlebar. */
void meta_titlebar_update (MetaWindow *window);

void meta_titlebar_window_mapped (MetaWindowActor *window_actor);

/* Reads the config again. Follow with meta_titlebar_update() on all windows and
 * meta_titlebar_window_reload() on their actors. */
void meta_titlebar_reload (MetaTitlebar *titlebar);

void meta_titlebar_window_reload (MetaWindowActor *window_actor);
