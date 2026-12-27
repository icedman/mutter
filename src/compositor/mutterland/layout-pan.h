/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * The animated pan of a scrolling workspace (agents/SCROLLING.md): clones of
 * the columns move between two sets of rects inside a container clipped to
 * the monitor, while the real windows are transparent. Nothing depends on the
 * real windows having been restored or moved yet.
 */

#pragma once

#include "clutter/clutter.h"
#include "meta/meta-window-actor.h"
#include "mtk/mtk.h"

typedef struct _LayoutPan LayoutPan;

/* The actor a clone of the window actor @real goes above: @real itself, unless
 * a wallpaper is higher. Mutter stacks minimized windows below layer-shell
 * wallpapers. */
ClutterActor *layout_pan_floor (ClutterActor *real);

/* Puts the clones back in place after Mutter has restacked the windows. */
void layout_pan_restack (LayoutPan *pan);

/* The pan has landed; the callee frees it. */
typedef void (* LayoutPanDone) (LayoutPan *pan,
                                gpointer   user_data);

LayoutPan * layout_pan_new (const MtkRectangle *clip,
                            LayoutPanDone       done,
                            gpointer            user_data);

/* Call before adding to a pan that is already running. */
void layout_pan_begin (LayoutPan *pan);

/* Pans @actor from @from to @to, both frame rects on screen (also beyond its
 * edges). A window already in the pan carries on from where it is seen and
 * @from is ignored. One that joins late trails its @from as the others trail
 * theirs, so that the strip stays together. @visible says whether the real window ends up on screen. */
void layout_pan_add (LayoutPan          *pan,
                     MetaWindowActor    *actor,
                     const MtkRectangle *from,
                     const MtkRectangle *to,
                     gboolean            visible);

gboolean layout_pan_contains (LayoutPan       *pan,
                              MetaWindowActor *actor);

/* Takes @actor out of the pan and makes it opaque again. */
void layout_pan_remove (LayoutPan       *pan,
                        MetaWindowActor *actor);

/* Starts the motion, or restarts it if a target changed since. */
void layout_pan_run (LayoutPan    *pan,
                     unsigned int  duration);

/* Removes the clones and makes the real windows opaque again. Only windows
 * that are opaque may be added. */
void layout_pan_free (LayoutPan *pan);
