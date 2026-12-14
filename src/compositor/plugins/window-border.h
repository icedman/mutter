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
} MetaBorderStyle;

/* Style from MUTTER_BORDER (comma list, see agents/XDG-DECORATION.md). */
void meta_border_style_load_from_env (MetaBorderStyle *style);

/*
 * Adds the border effect to @window_actor if the window is eligible under
 * @style and keeps it in sync (focus, fullscreen). Safe to call repeatedly.
 */
void meta_window_border_attach (MetaWindowActor        *window_actor,
                                const MetaBorderStyle  *style);

void meta_window_border_detach (MetaWindowActor *window_actor);
