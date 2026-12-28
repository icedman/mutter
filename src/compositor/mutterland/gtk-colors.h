/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

#include "cogl/cogl.h"

/*
 * The colours of the user's GTK stylesheet: the @define-color definitions of
 * gtk-4.0/gtk.css and gtk-3.0/gtk.css in the config directory, following
 * @import. Nothing else of the CSS applies, and colour functions such as
 * shade() or mix() are not evaluated.
 */

/* Name to value; 4.0 wins where both define one. Never NULL. */
GHashTable * meta_gtk_colors_load (void);

/* FALSE if @name is not defined, or not as a colour or a reference to one. */
gboolean meta_gtk_colors_lookup (GHashTable *colors,
                                 const char *name,
                                 CoglColor  *color);
