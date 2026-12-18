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
#include "meta/window.h"

/* Called when a tab is clicked: button 1 selects, button 2 asks to close.
 * @window is only a lookup key, it may be gone by now. */
typedef void (*LayoutTabBarFunc) (gpointer    user_data,
                                  MetaWindow *window,
                                  guint       button);

/*
 * Builds the title strip of one stack (agents/STACKS.md section 4): one cell
 * per entry of @windows, the cell of @active highlighted, filling @rect. The
 * result is a plain actor the caller adds to a parent and destroys when the
 * stack changes; it is rebuilt rather than updated.
 */
ClutterActor *layout_tabbar_new (const MtkRectangle *rect,
                                 GPtrArray          *windows,
                                 MetaWindow         *active,
                                 LayoutTabBarFunc    func,
                                 gpointer            user_data);
