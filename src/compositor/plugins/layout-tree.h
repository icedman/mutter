/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * Pure tiling-layout logic: a split tree (see agents/LAYOUT.md §4.2).
 *
 * This file and layout-focus.c deliberately depend on GLib only (no Mutter
 * types) so they can be unit-tested without a compositor. Windows are opaque
 * pointers owned by the caller.
 */

#pragma once

#include <glib.h>

typedef struct
{
  int x;
  int y;
  int width;
  int height;
} LayoutRect;

typedef enum
{
  LAYOUT_ORIENT_HORIZONTAL, /* children side by side (split along x) */
  LAYOUT_ORIENT_VERTICAL,   /* children stacked (split along y) */
} LayoutOrientation;

typedef enum
{
  LAYOUT_DIR_LEFT,
  LAYOUT_DIR_RIGHT,
  LAYOUT_DIR_UP,
  LAYOUT_DIR_DOWN,
} LayoutDirection;

typedef struct _LayoutTree LayoutTree;

/* One arranged leaf. */
typedef struct
{
  gpointer   window;
  LayoutRect rect;
} LayoutLeafRect;

LayoutTree *layout_tree_new  (void);
void        layout_tree_free (LayoutTree *tree);

/* Geometry used by arrange()/resize()/neighbour queries. gap is the space
 * between siblings, outer_gap the inset of the root from area. */
void layout_tree_set_geometry (LayoutTree       *tree,
                               const LayoutRect *area,
                               int               gap,
                               int               outer_gap);

/* Smallest share (0..0.5) a child may have within its parent when resizing. */
void layout_tree_set_min_ratio (LayoutTree *tree,
                                double      min_ratio);

/* Minimum extent (px) a window may be given by insert(): inserting next to a
 * window whose rectangle cannot be split into two parts of at least this size
 * (plus the gap) fails. Default 1. */
void layout_tree_set_min_size (LayoutTree *tree,
                               int         min_size);

guint    layout_tree_get_n_windows (LayoutTree *tree);
gboolean layout_tree_contains      (LayoutTree *tree,
                                    gpointer    window);

/* Picks the orientation that splits @near's current rectangle along its
 * longer side (horizontal if wider than tall). Falls back to horizontal. */
LayoutOrientation layout_tree_auto_orientation (LayoutTree *tree,
                                                gpointer    near);

/* Adds @window next to @near (NULL or unknown => the last leaf), splitting
 * @near's space in two with the given orientation. Returns FALSE if @window
 * is already in the tree or there is not enough room (see set_min_size()); the
 * caller should then float the window or pick another target. */
gboolean layout_tree_insert (LayoutTree        *tree,
                             gpointer           window,
                             gpointer           near,
                             LayoutOrientation  orientation);

/* Removes @window, collapsing single-child splits. */
gboolean layout_tree_remove (LayoutTree *tree,
                             gpointer    window);

/* Recomputes the rectangle of every leaf (queries such as get_rect() and
 * neighbour lookups re-arrange lazily, so calling this is only needed to get
 * the full list). If @out is non-NULL it is filled
 * with LayoutLeafRect elements in depth-first (visual) order. */
void layout_tree_arrange (LayoutTree *tree,
                          GArray     *out);

gboolean layout_tree_get_rect (LayoutTree  *tree,
                               gpointer     window,
                               LayoutRect  *rect);

/* Windows in depth-first order (caller frees the list, not the windows). */
GList *layout_tree_get_windows (LayoutTree *tree);

/* Swaps two windows' positions. */
gboolean layout_tree_swap (LayoutTree *tree,
                           gpointer    a,
                           gpointer    b);

/* Flips the orientation of the split containing @window. */
gboolean layout_tree_toggle_orientation (LayoutTree *tree,
                                         gpointer    window);

/* Moves the edge of @window in @dir outwards by @pixels (negative shrinks).
 * Uses the nearest ancestor split along that axis that has a sibling on that
 * side. Returns TRUE if anything changed. */
gboolean layout_tree_resize (LayoutTree      *tree,
                             gpointer         window,
                             LayoutDirection  dir,
                             int              pixels);

/* Cycles the children of the split containing @window one slot (@reverse:
 * the other way); slot sizes stay, the windows move. */
gboolean layout_tree_rotate (LayoutTree *tree,
                             gpointer    window,
                             gboolean    reverse);

/* Moves @window one step in @dir: past a sibling leaf (swap; COSMIC-style,
 * with 3+ siblings it groups with it in a perpendicular split instead), into a neighbouring
 * group (at the slot nearest its centre), or out of its group next to it.
 * Returns FALSE at the edge (same condition as layout_tree_neighbor()
 * returning NULL). */
gboolean layout_tree_move (LayoutTree      *tree,
                           gpointer         window,
                           LayoutDirection  dir);

/* Debug/test helper: s-expression of the tree, e.g. "(H a (V b c))". @name
 * maps a window to a label; NULL => "%p". Caller frees. */
char *layout_tree_dump (LayoutTree *tree,
                        const char *(*name) (gpointer window));

/* --- Internals shared with layout-focus.c ------------------------------ */

gpointer layout_tree_neighbor    (LayoutTree      *tree,
                                  gpointer         window,
                                  LayoutDirection  dir);

gpointer layout_tree_entry_leaf  (LayoutTree      *tree,
                                  LayoutDirection  moving,
                                  int              cross_pos);
