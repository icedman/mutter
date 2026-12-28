/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#pragma once

#include "clutter/clutter.h"
#include "meta/meta-window-actor.h"

typedef enum
{
  META_BORDER_SCOPE_SSD,
  META_BORDER_SCOPE_ALL,
} MetaBorderScope;

typedef struct _MetaBorderStyle
{
  float thickness;        /* logical px; 0 disables the border */
  float radius;           /* logical px */
  float color[4];         /* focused, non-premultiplied RGBA */
  float color_unfocused[4];
  MetaBorderScope scope;
  float drag_height;       /* move strip under the top edge; 0 disables */
  gboolean resize_handles; /* edge/corner resize grabs over the ring */
} MetaBorderStyle;

/* Style from defaults, ~/.config/mutterland/config.json and MUTTER_BORDER. */
void meta_border_style_load (MetaBorderStyle *style);

/*
 * Adds the border effect to @window_actor if the window is eligible under
 * @style and keeps it in sync (focus, fullscreen). Safe to call repeatedly.
 */
void meta_window_border_attach (MetaWindowActor        *window_actor,
                                const MetaBorderStyle  *style);

/* Restyles an attached window; does nothing for others. */
void meta_window_border_update (MetaWindowActor       *window_actor,
                                const MetaBorderStyle *style);

void meta_window_border_detach (MetaWindowActor *window_actor);
