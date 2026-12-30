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
  gboolean   hidden; /* inactive tab of a stack: shares the stack's rect */
  gboolean   offscreen; /* scrolling: its column is not fully in the view */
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

/* --- Stacks (tabbed tiles) --------------------------------------------- *
 *
 * A stack is a leaf tile holding several windows; one is the active tab and
 * the others are hidden behind it. Splits, resize, neighbour search and
 * rotate treat the stack as one tile (agents/STACKS.md). A stack always has
 * >= 2 members: removing one down to a single window gives a plain leaf. */

/* Moves @window into @target's tile as a new active tab. FALSE if either is
 * unknown or they already share a tile. */
gboolean layout_tree_stack          (LayoutTree *tree, gpointer window, gpointer target);

/* Adds @window, which is not in the tree yet, as the active tab of @target's
 * tile. Needs no room. FALSE if @target is unknown or @window is in the tree. */
gboolean layout_tree_insert_tab     (LayoutTree *tree, gpointer window, gpointer target);

/* Takes @window out of its stack into a tile next to it (after it). FALSE
 * if it is not in a stack or there is no room. */
gboolean layout_tree_unstack        (LayoutTree *tree, gpointer window,
                                     LayoutOrientation orientation);

/* In a stack: dissolve it into a split (along its long side). Otherwise fold
 * the windows of the parent split into one stack with @window active. */
gboolean layout_tree_toggle_stack   (LayoutTree *tree, gpointer window);

/* Makes @window the active tab; TRUE if that changed anything. */
gboolean layout_tree_stack_activate (LayoutTree *tree, gpointer window);

/* Activates the next (step 1) / previous (-1) tab, wrapping; returns the new
 * active window, NULL if @window is not stacked. */
gpointer layout_tree_stack_cycle    (LayoutTree *tree, gpointer window, int step);

/* Moves @window's tab one place; FALSE at the end. */
gboolean layout_tree_move_tab       (LayoutTree *tree, gpointer window, int step);

gboolean layout_tree_is_stacked     (LayoutTree *tree, gpointer window);
/* Inactive member of a stack. */
gboolean layout_tree_is_hidden      (LayoutTree *tree, gpointer window);
/* Members of @window's stack in tab order (NULL if not stacked); free the list. */
GList   *layout_tree_get_stack      (LayoutTree *tree, gpointer window);

/* Debug/test helper: s-expression of the tree, e.g. "(H a (V b c))"; a stack is "(S a [b] c)" with the active tab bracketed. @name
 * maps a window to a label; NULL => "%p". Caller frees. */
/* --- clients with sizes of their own ------------------------------------- */

/* A window's size limits, 0 where it has none: what the client declares, or
 * what it showed by refusing a size. */
typedef struct
{
  int min_width, min_height;
  int max_width, max_height;
} LayoutSizeLimits;

/* The tree sizes tiles to the limits: the other windows of a split share what
 * a limited one leaves or give up what it needs, and a scrolling column is as
 * wide as its windows can be (up to the view). Weights are not changed. NULL
 * or all zero: no limits. */
void layout_tree_set_limits (LayoutTree             *tree,
                             gpointer                window,
                             const LayoutSizeLimits *limits);

/* What the watchdog remembers about one window. Zero to start. */
typedef struct
{
  LayoutRect asked; /* the tile at the last correction */
  LayoutRect got;   /* what the window looked like then */
  int tries;        /* corrections of this tile in this burst */
  gint64 last;      /* monotonic us of the last one */
} LayoutWatch;

typedef enum
{
  LAYOUT_WATCH_OK,      /* nothing to do */
  LAYOUT_WATCH_FIX,     /* place it again */
  LAYOUT_WATCH_WAIT,    /* placed and not budged yet: look again later */
  LAYOUT_WATCH_REFUSED, /* still not budged after a while: that is its size */
} LayoutWatchResult;

/* Whether a window at @cur that belongs at @tile should be corrected (and
 * notes that it is). Not if it is where it should be within its own @limits
 * (up to @slack smaller, for cell grids), if the last correction left it just
 * as it was, or after @retries corrections in a row. */
LayoutWatchResult layout_watch_check (LayoutWatch            *watch,
                             const LayoutRect       *tile,
                             const LayoutRect       *cur,
                             const LayoutSizeLimits *limits,
                             int                     slack,
                             int                     retries,
                             gint64                  now);

char *layout_tree_dump (LayoutTree *tree,
                        const char *(*name) (gpointer window));

/* --- Internals shared with layout-focus.c ------------------------------ */

gpointer layout_tree_neighbor    (LayoutTree      *tree,
                                  gpointer         window,
                                  LayoutDirection  dir);

gpointer layout_tree_entry_leaf  (LayoutTree      *tree,
                                  LayoutDirection  moving,
                                  int              cross_pos);

/* --- scrolling mode (agents/SCROLLING.md) -------------------------------
 *
 * In a scrolling tree the columns are the children of the root when it is an
 * H split (otherwise the root is the single column). A column is as wide as a
 * share of the view (default @default_frac, per column via set_column_width()),
 * the strip is as long as the columns need, and scroll_x says which part of
 * it is in view. arrange() puts rects at their on-screen position, so a
 * column outside the view has an x beyond the area; leaves of columns that
 * are not fully in view carry LayoutLeafRect.offscreen. */

void layout_tree_set_scrolling (LayoutTree *tree, gboolean scrolling, double default_frac);

/* niri's always-center-single-column: a scrolling tree of one column shows it
 * in the middle of the view. */
void layout_tree_set_center_single (LayoutTree *tree, gboolean center);

/* Pure: the new scroll offset that shows the column [col_x, col_x + col_w) in
 * a view of @view_w (niri's rules). Keeps @old_offset when the column is
 * already fully in view (unless @centre), otherwise aligns whichever edge
 * moves less; a column as wide as the view is left-aligned. Not limited to the
 * strip's ends, so that windows need not move when others close. */
int layout_scroll_offset (int col_x, int col_w, int view_w,
                          int old_offset, gboolean centre);

/* Pans so the column of @window is fully in view (or centred). TRUE if the
 * offset changed. */
gboolean layout_tree_scroll_to (LayoutTree *tree, gpointer window, gboolean centre);

gboolean layout_tree_is_offscreen (LayoutTree *tree, gpointer window);

/* Current scroll offset of the strip (0 when not scrolling). */
int      layout_tree_get_scroll   (LayoutTree *tree);

/* Adds @window as a new column after the column of @near (at the end if NULL
 * or unknown). Needs no room. */
gboolean layout_tree_insert_column (LayoutTree *tree, gpointer window, gpointer near);

gboolean layout_tree_set_column_width (LayoutTree *tree, gpointer window, double frac);
double   layout_tree_get_column_width (LayoutTree *tree, gpointer window);

/* Maximizes the column to the whole view, or restores its own width. Setting
 * or resizing the width ends it too. */
gboolean layout_tree_toggle_full_width (LayoutTree *tree, gpointer window);

/* niri's consume/expel: pull the first window of the next column into
 * @window's column; or push @window out into a new column after its own. A
 * new column has the width of the one left behind. */
gboolean layout_tree_consume (LayoutTree *tree, gpointer window);
gboolean layout_tree_expel   (LayoutTree *tree, gpointer window);

/* niri's consume-or-expel, towards @step (-1 left, +1 right): a window alone
 * in its column joins the bottom of the neighbouring column; one sharing its
 * column (split or stack) leaves into a column of its own on that side. */
gboolean layout_tree_consume_or_expel (LayoutTree *tree, gpointer window, int step);

/* Column index of @window (-1 unknown); @n_cols gets the column count. */
int layout_tree_get_column (LayoutTree *tree, gpointer window, int *n_cols);

/* Swaps @window's column with the one @step (-1/+1) away; FALSE at the ends. */
gboolean layout_tree_move_column (LayoutTree *tree, gpointer window, int step);

/* niri's return after closing. note_opening(): @window is about to open next
 * to @opener. note_focus(): call on every focus change; once the new window
 * has had it, focusing another one forgets the opener. */
void layout_tree_note_opening (LayoutTree *tree, gpointer window, gpointer opener);
void layout_tree_note_focus   (LayoutTree *tree, gpointer window);

/* Removes the focused @window as it closes and returns the window to focus:
 * in a shared column or stack one that stays there; else the opener, with the
 * view it had, if nothing was focused since @window opened next to it; else
 * one in the column that takes its place. NULL if not scrolling or empty. */
gpointer layout_tree_close (LayoutTree *tree, gpointer window);

/* Moves @window's column to the start (@step < 0) or end of the strip. */
gboolean layout_tree_move_column_to_end (LayoutTree *tree, gpointer window, int step);

/* The top window of the first (@step < 0) or last column, NULL if none. */
gpointer layout_tree_get_end_column_window (LayoutTree *tree, int step);

/* Widens @window's column by the room the fully visible columns leave free.
 * FALSE if it is not fully in view or there is no room. */
gboolean layout_tree_expand_column (LayoutTree *tree, gpointer window);

/* Centres the fully visible columns, @window's among them, as a group. */
gboolean layout_tree_center_visible (LayoutTree *tree, gpointer window);
