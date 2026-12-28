/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#pragma once

#include "compositor/mutterland/titlebar.h"
#include "compositor/mutterland/window-border.h"
#include "meta/meta-plugin.h"

/*
 * Applies "ssd", "titlebar" and "border" from config.json to open windows when
 * the file changes or a reload is requested.
 */
typedef struct _MetaDecorationReload MetaDecorationReload;

/* @titlebar and @border_style are borrowed and updated in place. */
MetaDecorationReload * meta_decoration_reload_new  (MetaPlugin      *plugin,
                                                    MetaTitlebar    *titlebar,
                                                    MetaBorderStyle *border_style);
void                   meta_decoration_reload_free (MetaDecorationReload *reload);
