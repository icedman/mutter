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

/*
 * Wallpaper / background renderer for the default plugin.
 *
 * Configured by the top-level "background" key of
 * ~/.config/mutterland/config.json (re-read when the file changes):
 *
 *   "background": "/path/to/image.jpg"              (shorthand for image)
 *
 *   "background": {
 *     "image":    "~/Pictures/wall.jpg",            optional
 *     "mode":     "zoom",     zoom|fill, scaled|fit, stretched|stretch,
 *                             centered|center, wallpaper|tile, spanned
 *     "color":    "#1e1e2e",  base/letterbox colour
 *     "color2":   "#313244",  with "shading" makes a gradient
 *     "shading":  "solid",    solid | vertical | horizontal
 *     "vignette": false
 *   }
 *
 * Without a "background" key the legacy per-monitor random colour with a
 * vignette is used.
 */
typedef struct _MetaWallpaper MetaWallpaper;

MetaWallpaper *meta_wallpaper_new (MetaPlugin   *plugin,
                                   ClutterActor *group);

void meta_wallpaper_free (MetaWallpaper *wallpaper);
