/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * Pure directional-focus logic (agents/LAYOUT.md §5). GLib only.
 */

#pragma once

#include "compositor/mutterland/layout-tree.h"

typedef enum
{
  LAYOUT_WS_AXIS_HORIZONTAL, /* Left = previous, Right = next */
  LAYOUT_WS_AXIS_VERTICAL,   /* Up = previous, Down = next */
  LAYOUT_WS_AXIS_BOTH,       /* Left/Up = previous, Right/Down = next */
} LayoutWorkspaceAxis;

/* A window rectangle on a floating workspace. */
typedef struct
{
  gpointer   window;
  LayoutRect rect;
} LayoutFocusRect;

/* Neighbour of @focused in direction @dir among @rects (geometric: the
 * nearest window whose centre lies ahead, preferring well aligned ones).
 * Returns NULL if @focused is at the edge. */
gpointer layout_focus_floating_neighbor (const LayoutFocusRect *rects,
                                         guint                  n_rects,
                                         gpointer               focused,
                                         LayoutDirection        dir);

/* The window to focus when arriving on a floating workspace while moving in
 * @moving: the one closest to the entering edge, tie-broken by distance from
 * @cross_pos (y for horizontal moves, x for vertical). */
gpointer layout_focus_floating_entry (const LayoutFocusRect *rects,
                                      guint                  n_rects,
                                      LayoutDirection        moving,
                                      int                    cross_pos);

/* Position of @window's centre across the axis of @dir, for carrying the
 * alignment over to the next workspace. */
int layout_focus_cross_pos (const LayoutRect *rect,
                            LayoutDirection   dir);

/* Whether @dir can spill to another workspace for @axis, and in which
 * direction (-1 previous, +1 next; 0 = no spill). */
int layout_focus_spill_step (LayoutDirection     dir,
                             LayoutWorkspaceAxis axis);

/* Resolves the workspace to spill to from @index out of @n_workspaces.
 * @non_empty (optional, n_workspaces long) + @skip_empty skip empty
 * workspaces. Returns FALSE if there is nowhere to go (no spill for this
 * direction, single workspace, edge without @wrap, or everything else empty).
 */
gboolean layout_focus_spill_target (LayoutDirection     dir,
                                    LayoutWorkspaceAxis axis,
                                    int                 index,
                                    int                 n_workspaces,
                                    gboolean            wrap,
                                    gboolean            skip_empty,
                                    const gboolean     *non_empty,
                                    int                *out_index);
