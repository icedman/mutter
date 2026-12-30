/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include <string.h>


#include "compositor/mutterland/layout-tree.h"

typedef struct _Node Node;

struct _Node
{
  gboolean is_split;
  Node *parent;
  double weight;      /* share of the parent's usable space, siblings sum to 1 */
  LayoutRect rect;    /* valid after ensure_arranged() */

  /* split */
  LayoutOrientation orient;
  GPtrArray *children;

  /* leaf */
  gpointer window;    /* the window; for a stack, the active tab */
  double col_frac;    /* scrolling: width of this column as a share of the view,
                       * 0 = the tree's default (only read on column nodes) */
  gboolean full_width; /* scrolling: maximized column; col_frac is kept */
  GPtrArray *tabs;    /* NULL for a plain leaf; for a stack all members in tab
                       * order (>= 2, includes the active one) */
};

struct _LayoutTree
{
  Node *root;
  GHashTable *leaves; /* window -> Node* */
  GHashTable *limits; /* window -> LayoutSizeLimits* */
  LayoutRect area;
  int gap;
  int outer_gap;
  double min_ratio;
  int min_size;
  gboolean dirty;

  /* scrolling mode: the root's children are columns on a strip */
  gboolean scrolling;
  double default_frac;
  int scroll_x;       /* strip coordinate shown at the left of the view */
  gboolean center_single; /* a lone column is shown in the middle */

  /* The window the view is tied to (the last one scrolled to). When its column
   * moves on the strip, because of changes to its left, the view moves along,
   * so it stays where it is on screen. */
  gpointer anchor;
  int anchor_x;          /* its column's strip coordinate at the last arrange */
  gboolean anchor_bound; /* FALSE: take anchor_x anew, the view stays put */

  /* niri: closing a window that was just opened goes back to where it was
   * opened from. @opened is the new window, @opener the one before it. */
  gpointer opened;
  gpointer opener;
  int opener_offset;     /* opener's column x, relative to the view */
  gboolean opened_focused;
};

static Node *
node_new_leaf (gpointer window)
{
  Node *n = g_new0 (Node, 1);

  n->window = window;
  n->weight = 1.0;
  return n;
}

static Node *
node_new_split (LayoutOrientation orient)
{
  Node *n = g_new0 (Node, 1);

  n->is_split = TRUE;
  n->orient = orient;
  n->children = g_ptr_array_new ();
  n->weight = 1.0;
  return n;
}

static void
node_free (Node *n)
{
  if (!n)
    return;

  if (n->is_split)
    {
      guint i;

      for (i = 0; i < n->children->len; i++)
        node_free (g_ptr_array_index (n->children, i));
      g_ptr_array_free (n->children, TRUE);
    }
  if (n->tabs)
    g_ptr_array_free (n->tabs, TRUE);
  g_free (n);
}

static int
child_index (Node *parent,
             Node *child)
{
  guint i;

  for (i = 0; i < parent->children->len; i++)
    {
      if (g_ptr_array_index (parent->children, i) == child)
        return (int) i;
    }
  return -1;
}

static void
normalize_weights (Node *split)
{
  double sum = 0;
  guint i;

  for (i = 0; i < split->children->len; i++)
    sum += ((Node *) g_ptr_array_index (split->children, i))->weight;

  for (i = 0; i < split->children->len; i++)
    {
      Node *c = g_ptr_array_index (split->children, i);

      c->weight = sum > 0 ? c->weight / sum : 1.0 / split->children->len;
    }
}

/* Puts @replacement where @old was (keeping its weight). Does not free. */
static void
replace_node (LayoutTree *tree,
              Node       *old,
              Node       *replacement)
{
  replacement->weight = old->weight;
  replacement->parent = old->parent;

  /* A scrolling column keeps its width when its top node changes (a window
   * joins the column, or the column shrinks back to one window). */
  if (old->col_frac > 0 && replacement->col_frac <= 0)
    replacement->col_frac = old->col_frac;
  old->col_frac = 0;
  replacement->full_width |= old->full_width;
  old->full_width = FALSE;

  if (old->parent)
    {
      int idx = child_index (old->parent, old);

      g_ptr_array_index (old->parent->children, idx) = replacement;
    }
  else
    {
      tree->root = replacement;
    }
}

/* If @node is a split with the same orientation as its parent, splice its
 * children into the parent. */
static void
merge_into_parent (Node *node)
{
  Node *parent = node->parent;
  int idx;
  guint i;

  if (!node->is_split || !parent || parent->orient != node->orient)
    return;

  idx = child_index (parent, node);
  g_ptr_array_remove_index (parent->children, idx);

  for (i = 0; i < node->children->len; i++)
    {
      Node *c = g_ptr_array_index (node->children, i);

      c->weight *= node->weight;
      c->parent = parent;
      g_ptr_array_insert (parent->children, idx + i, c);
    }

  g_ptr_array_set_size (node->children, 0);
  node_free (node);
}

LayoutTree *
layout_tree_new (void)
{
  LayoutTree *tree = g_new0 (LayoutTree, 1);

  tree->leaves = g_hash_table_new (NULL, NULL);
  tree->limits = g_hash_table_new_full (NULL, NULL, NULL, g_free);
  tree->min_ratio = 0.1;
  tree->min_size = 1;
  tree->default_frac = 0.5;
  tree->dirty = TRUE;
  return tree;
}

void
layout_tree_free (LayoutTree *tree)
{
  if (!tree)
    return;

  node_free (tree->root);
  g_hash_table_destroy (tree->leaves);
  g_hash_table_destroy (tree->limits);
  g_free (tree);
}

void
layout_tree_set_geometry (LayoutTree       *tree,
                          const LayoutRect *area,
                          int               gap,
                          int               outer_gap)
{
  tree->area = *area;
  tree->gap = MAX (gap, 0);
  tree->outer_gap = MAX (outer_gap, 0);
  tree->dirty = TRUE;
}

void
layout_tree_set_min_ratio (LayoutTree *tree,
                           double      min_ratio)
{
  tree->min_ratio = CLAMP (min_ratio, 0.0, 0.5);
}

void
layout_tree_set_min_size (LayoutTree *tree,
                          int         min_size)
{
  tree->min_size = MAX (min_size, 1);
}

guint
layout_tree_get_n_windows (LayoutTree *tree)
{
  return g_hash_table_size (tree->leaves);
}

gboolean
layout_tree_contains (LayoutTree *tree,
                      gpointer    window)
{
  return g_hash_table_contains (tree->leaves, window);
}

/* --- arrange ----------------------------------------------------------- */

/* The smallest and largest (0: unbounded) extent of @n along x (@horizontal)
 * or y, from the limits of its windows. */
static void
node_limits (LayoutTree *tree,
             Node       *n,
             gboolean    horizontal,
             int        *min,
             int        *max)
{
  gboolean along, bounded = TRUE;
  guint i, count;

  *min = *max = 0;

  if (!n->is_split && !n->tabs)
    {
      LayoutSizeLimits *l = g_hash_table_lookup (tree->limits, n->window);

      if (l)
        {
          *min = horizontal ? l->min_width : l->min_height;
          *max = horizontal ? l->max_width : l->max_height;
        }
      return;
    }

  /* Children share an extent along the split, else (tabs too) each has all of
   * it: then the neediest sets the minimum and the freest the maximum. */
  along = n->is_split &&
          (n->orient == LAYOUT_ORIENT_HORIZONTAL) == horizontal;
  count = n->is_split ? n->children->len : n->tabs->len;

  for (i = 0; i < count; i++)
    {
      int lo = 0, hi = 0;

      if (n->is_split)
        {
          node_limits (tree, g_ptr_array_index (n->children, i), horizontal,
                       &lo, &hi);
        }
      else
        {
          LayoutSizeLimits *l =
            g_hash_table_lookup (tree->limits, g_ptr_array_index (n->tabs, i));

          if (l)
            {
              lo = horizontal ? l->min_width : l->min_height;
              hi = horizontal ? l->max_width : l->max_height;
            }
        }

      *min = along ? *min + lo : MAX (*min, lo);
      *max = along ? *max + hi : MAX (*max, hi);
      bounded &= hi > 0;
    }

  if (along)
    {
      *min += (int) (count - 1) * tree->gap;
      *max += (int) (count - 1) * tree->gap;
    }
  if (!bounded)
    *max = 0;
}

/* Extents of @node's children within @usable: by weight, except that a child
 * at one of its limits keeps it and the others share the rest. FALSE (plain
 * weights apply) if no limit matters. */
static gboolean
limited_extents (LayoutTree *tree,
                 Node       *node,
                 int         usable,
                 int        *sizes)
{
  guint i, n = node->children->len;
  gboolean horizontal = node->orient == LAYOUT_ORIENT_HORIZONTAL;
  g_autofree int *lo = g_new (int, n);
  g_autofree int *hi = g_new (int, n);
  g_autofree gboolean *fixed = g_new0 (gboolean, n);
  int left = usable, need = 0, pass;
  gboolean any = FALSE;
  double weights = 0, cum = 0;

  if (g_hash_table_size (tree->limits) == 0)
    return FALSE;

  for (i = 0; i < n; i++)
    {
      Node *c = g_ptr_array_index (node->children, i);

      node_limits (tree, c, horizontal, &lo[i], &hi[i]);
      need += lo[i];
      weights += c->weight;
    }

  /* More than there is: stay on screen and let the windows overflow. */
  if (need > usable)
    memset (lo, 0, n * sizeof (int));

  /* Minimums first, since meeting them shrinks the others. */
  for (pass = 0; pass < 2; pass++)
    {
      gboolean again = TRUE;

      while (again)
        {
          again = FALSE;
          for (i = 0; i < n && !again; i++)
            {
              Node *c = g_ptr_array_index (node->children, i);
              double share = weights > 0 ? left * c->weight / weights : 0;
              int limit = pass == 0 ? lo[i] : hi[i];

              if (fixed[i] || limit <= 0 ||
                  (pass == 0 ? share >= limit : share <= limit))
                continue;

              sizes[i] = MIN (limit, MAX (left, 0));
              fixed[i] = TRUE;
              left -= sizes[i];
              weights -= c->weight;
              any = again = TRUE;
            }
        }
    }

  if (!any)
    return FALSE;

  left = MAX (left, 0);
  for (i = 0; i < n; i++)
    {
      Node *c = g_ptr_array_index (node->children, i);
      int start;

      if (fixed[i])
        continue;

      start = (int) (weights > 0 ? left * cum / weights + 0.5 : 0);
      cum += c->weight;
      sizes[i] = (int) (weights > 0 ? left * cum / weights + 0.5 : 0) - start;
    }

  return TRUE;
}

static void
arrange_node (LayoutTree *tree,
              Node       *node,
              LayoutRect  rect,
              GArray     *out)
{
  guint i, n;
  int total, usable, gaps, pos;
  double cum = 0;
  g_autofree int *sizes = NULL;
  int offset = 0;

  node->rect = rect;

  if (!node->is_split)
    {
      if (out)
        {
          if (node->tabs)
            {
              for (i = 0; i < node->tabs->len; i++)
                {
                  gpointer w = g_ptr_array_index (node->tabs, i);
                  LayoutLeafRect leaf = { w, rect, w != node->window };

                  g_array_append_val (out, leaf);
                }
            }
          else
            {
              LayoutLeafRect leaf = { node->window, rect, FALSE };

              g_array_append_val (out, leaf);
            }
        }
      return;
    }

  n = node->children->len;
  total = node->orient == LAYOUT_ORIENT_HORIZONTAL ? rect.width : rect.height;
  gaps = (int) (n - 1) * tree->gap;
  usable = MAX (total - gaps, 0);

  sizes = g_new0 (int, n);
  if (!limited_extents (tree, node, usable, sizes))
    g_clear_pointer (&sizes, g_free);

  for (i = 0; i < n; i++)
    {
      Node *c = g_ptr_array_index (node->children, i);
      LayoutRect cr = rect;
      int start, end;

      start = (int) (usable * cum + 0.5);
      cum += c->weight;
      end = (i == n - 1) ? usable : (int) (usable * cum + 0.5);

      /* Deep splits can round to nothing: keep every child at least 1px
       * while leaving 1px for each following sibling. */
      if (i != n - 1 && usable >= (int) n)
        end = MIN (MAX (end, start + 1), usable - (int) (n - 1 - i));
      cum = (double) end / MAX (usable, 1);
      if (sizes)
        {
          start = offset;
          end = offset += sizes[i];
        }
      pos = start + (int) i * tree->gap;

      if (node->orient == LAYOUT_ORIENT_HORIZONTAL)
        {
          cr.x = rect.x + pos;
          cr.width = end - start;
        }
      else
        {
          cr.y = rect.y + pos;
          cr.height = end - start;
        }

      arrange_node (tree, c, cr, out);
    }
}

/* --- scrolling --------------------------------------------------------- */

/* Columns of a scrolling tree: the children of an H root, else the root. */
static guint
n_columns (LayoutTree *tree)
{
  if (tree->root && tree->root->is_split &&
      tree->root->orient == LAYOUT_ORIENT_HORIZONTAL)
    return tree->root->children->len;
  return tree->root ? 1 : 0;
}

static Node *
column_at (LayoutTree *tree,
           guint       i)
{
  if (tree->root->is_split && tree->root->orient == LAYOUT_ORIENT_HORIZONTAL)
    return g_ptr_array_index (tree->root->children, i);
  return tree->root;
}

static Node *
column_of (LayoutTree *tree,
           Node       *node)
{
  if (!(tree->root->is_split && tree->root->orient == LAYOUT_ORIENT_HORIZONTAL))
    return tree->root;
  while (node->parent != tree->root)
    node = node->parent;
  return node;
}

static int
column_index (LayoutTree *tree,
              Node       *col)
{
  guint i;

  for (i = 0; i < n_columns (tree); i++)
    if (column_at (tree, i) == col)
      return (int) i;
  return -1;
}

/* The share of the view a column takes. */
static double
column_share (LayoutTree *tree,
              Node       *col)
{
  if (col->full_width)
    return 1.0;
  return col->col_frac > 0 ? col->col_frac : tree->default_frac;
}

/* The width the column's share asks for. */
static int
share_width (LayoutTree *tree,
             Node       *col,
             int         view_w)
{
  double f = column_share (tree, col);

  /* Shares are of the view plus one gap, so two halves tile it exactly. */
  return MAX ((int) ((CLAMP (f, 0.1, 1.0)) * (view_w + tree->gap) + 0.5) - tree->gap, 1);
}

static int
column_width (LayoutTree *tree,
              Node       *col,
              int         view_w)
{
  int w = share_width (tree, col, view_w);
  int min, max;

  node_limits (tree, col, TRUE, &min, &max);
  if (max > 0)
    w = MIN (w, max);

  return MAX (w, MIN (min, view_w));
}

/* The share the column really takes, its windows' minimum included. */
static double
effective_share (LayoutTree *tree,
                 Node       *col)
{
  int view_w = MAX (tree->area.width - 2 * tree->outer_gap, 1);
  int w = column_width (tree, col, view_w);

  if (w == share_width (tree, col, view_w))
    return column_share (tree, col);

  return (double) (w + tree->gap) / (view_w + tree->gap);
}

int
layout_scroll_offset (int      col_x,
                      int      col_w,
                      int      view_w,
                      int      old_offset,
                      gboolean centre)
{
  int right = col_x + col_w;

  /* A column that does not fit shows its left side. */
  if (col_w >= view_w)
    return col_x;

  if (centre)
    return col_x - (view_w - col_w) / 2;

  if (old_offset <= col_x && right <= old_offset + view_w)
    return old_offset;

  /* Whichever alignment moves the view less. */
  if (ABS (old_offset - col_x) <= ABS (old_offset + view_w - right))
    return col_x;

  return right - view_w;
}

/* x of each column on the strip (without offset) and the strip's length. */
static int
strip_metrics (LayoutTree *tree,
               int         view_w,
               int        *xs,
               int        *ws)
{
  guint i, n = n_columns (tree);
  int x = 0;

  for (i = 0; i < n; i++)
    {
      int w = column_width (tree, column_at (tree, i), view_w);

      if (xs)
        xs[i] = x;
      if (ws)
        ws[i] = w;
      x += w + (i + 1 < n ? tree->gap : 0);
    }
  return x;
}

static void
arrange_scrolling (LayoutTree *tree,
                   LayoutRect  r,
                   GArray     *out)
{
  guint i, n = n_columns (tree);
  g_autofree int *xs = g_new (int, n);
  g_autofree int *ws = g_new (int, n);
  int total = strip_metrics (tree, r.width, xs, ws);
  LayoutRect strip = r;

  if (tree->anchor)
    {
      Node *leaf = g_hash_table_lookup (tree->leaves, tree->anchor);
      int idx = leaf ? column_index (tree, column_of (tree, leaf)) : -1;

      if (idx >= 0)
        {
          if (tree->anchor_bound)
            tree->scroll_x += xs[idx] - tree->anchor_x;
          tree->anchor_x = xs[idx];
          tree->anchor_bound = TRUE;
          /* Moves only if the column is no longer fully in view. */
          tree->scroll_x = layout_scroll_offset (xs[idx], ws[idx], r.width,
                                                 tree->scroll_x, FALSE);
        }
    }

  if (tree->center_single && n == 1)
    tree->scroll_x = layout_scroll_offset (xs[0], ws[0], r.width,
                                           tree->scroll_x, TRUE);

  strip.x = r.x - tree->scroll_x;
  strip.width = total;
  tree->root->rect = strip;

  for (i = 0; i < n; i++)
    {
      Node *col = column_at (tree, i);
      LayoutRect cr = { r.x + xs[i] - tree->scroll_x, r.y, ws[i], r.height };
      gboolean off = cr.x < r.x || cr.x + cr.width > r.x + r.width;
      guint first = out ? out->len : 0, j;

      arrange_node (tree, col, cr, out);
      for (j = first; out && j < out->len; j++)
        g_array_index (out, LayoutLeafRect, j).offscreen = off;
    }
}

static void
do_arrange (LayoutTree *tree,
            GArray     *out)
{
  LayoutRect r = tree->area;

  if (!tree->root)
    {
      tree->dirty = FALSE;
      return;
    }

  r.x += tree->outer_gap;
  r.y += tree->outer_gap;
  r.width = MAX (r.width - 2 * tree->outer_gap, 0);
  r.height = MAX (r.height - 2 * tree->outer_gap, 0);

  if (tree->scrolling)
    arrange_scrolling (tree, r, out);
  else
    arrange_node (tree, tree->root, r, out);
  tree->dirty = FALSE;
}

static void
ensure_arranged (LayoutTree *tree)
{
  if (tree->dirty)
    do_arrange (tree, NULL);
}

void
layout_tree_arrange (LayoutTree *tree,
                     GArray     *out)
{
  do_arrange (tree, out);
}

gboolean
layout_tree_get_rect (LayoutTree *tree,
                      gpointer    window,
                      LayoutRect *rect)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);

  if (!leaf)
    return FALSE;

  ensure_arranged (tree);
  *rect = leaf->rect;
  return TRUE;
}

/* --- insert / remove --------------------------------------------------- */

static Node *
last_leaf (Node *n)
{
  while (n && n->is_split)
    n = g_ptr_array_index (n->children, n->children->len - 1);
  return n;
}

LayoutOrientation
layout_tree_auto_orientation (LayoutTree *tree,
                              gpointer    near)
{
  Node *leaf = near ? g_hash_table_lookup (tree->leaves, near) : NULL;

  if (!leaf)
    return LAYOUT_ORIENT_HORIZONTAL;

  ensure_arranged (tree);
  return leaf->rect.width >= leaf->rect.height ?
         LAYOUT_ORIENT_HORIZONTAL : LAYOUT_ORIENT_VERTICAL;
}

gboolean
layout_tree_insert (LayoutTree        *tree,
                    gpointer           window,
                    gpointer           near,
                    LayoutOrientation  orientation)
{
  Node *leaf, *target, *parent;

  if (g_hash_table_contains (tree->leaves, window))
    return FALSE;

  if (tree->root)
    {
      int extent;

      target = near ? g_hash_table_lookup (tree->leaves, near) : NULL;
      if (!target)
        target = last_leaf (tree->root);

      ensure_arranged (tree);
      extent = orientation == LAYOUT_ORIENT_HORIZONTAL ?
               target->rect.width : target->rect.height;
      if (extent < 2 * tree->min_size + tree->gap)
        return FALSE;
    }

  leaf = node_new_leaf (window);
  g_hash_table_insert (tree->leaves, window, leaf);
  tree->dirty = TRUE;

  if (!tree->root)
    {
      tree->root = leaf;
      return TRUE;
    }

  parent = target->parent;

  if (parent && parent->orient == orientation)
    {
      int idx = child_index (parent, target);

      leaf->weight = target->weight / 2;
      target->weight /= 2;
      leaf->parent = parent;
      g_ptr_array_insert (parent->children, idx + 1, leaf);
    }
  else
    {
      Node *split = node_new_split (orientation);

      replace_node (tree, target, split);
      target->weight = 0.5;
      leaf->weight = 0.5;
      target->parent = split;
      leaf->parent = split;
      g_ptr_array_add (split->children, target);
      g_ptr_array_add (split->children, leaf);
    }

  return TRUE;
}

static gboolean
remove_window (LayoutTree *tree,
               gpointer    window)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  Node *parent;

  if (!leaf)
    return FALSE;

  g_hash_table_remove (tree->leaves, window);
  tree->dirty = TRUE;

  if (leaf->tabs)
    {
      /* Leaving a stack: the tile stays, the previous tab takes over. */
      guint idx = 0;

      g_ptr_array_find (leaf->tabs, window, &idx);
      g_ptr_array_remove_index (leaf->tabs, idx);
      if (leaf->window == window)
        leaf->window = g_ptr_array_index (leaf->tabs, idx > 0 ? idx - 1 : 0);
      if (leaf->tabs->len == 1)
        {
          leaf->window = g_ptr_array_index (leaf->tabs, 0);
          g_ptr_array_free (leaf->tabs, TRUE);
          leaf->tabs = NULL;
        }
      return TRUE;
    }

  parent = leaf->parent;

  if (!parent)
    {
      tree->root = NULL;
      node_free (leaf);
      return TRUE;
    }

  g_ptr_array_remove_index (parent->children, child_index (parent, leaf));
  node_free (leaf);

  if (parent->children->len == 1)
    {
      Node *only = g_ptr_array_index (parent->children, 0);

      replace_node (tree, parent, only);
      g_ptr_array_set_size (parent->children, 0);
      node_free (parent);
      merge_into_parent (only);
    }
  else
    {
      normalize_weights (parent);
    }

  return TRUE;
}

/* --- queries ----------------------------------------------------------- */

static void
collect_windows (Node  *n,
                 GList **list)
{
  guint i;

  if (!n->is_split)
    {
      if (n->tabs)
        {
          for (i = 0; i < n->tabs->len; i++)
            *list = g_list_prepend (*list, g_ptr_array_index (n->tabs, i));
        }
      else
        {
          *list = g_list_prepend (*list, n->window);
        }
      return;
    }

  for (i = 0; i < n->children->len; i++)
    collect_windows (g_ptr_array_index (n->children, i), list);
}

GList *
layout_tree_get_windows (LayoutTree *tree)
{
  GList *list = NULL;

  if (tree->root)
    collect_windows (tree->root, &list);

  return g_list_reverse (list);
}

static void
dump_node (Node        *n,
           GString     *s,
           const char *(*name) (gpointer))
{
  guint i;

  if (!n->is_split)
    {
      if (n->tabs)
        {
          g_string_append (s, "(S");
          for (i = 0; i < n->tabs->len; i++)
            {
              gpointer w = g_ptr_array_index (n->tabs, i);
              gboolean active = w == n->window;

              g_string_append (s, active ? " [" : " ");
              if (name)
                g_string_append (s, name (w));
              else
                g_string_append_printf (s, "%p", w);
              if (active)
                g_string_append_c (s, ']');
            }
          g_string_append_c (s, ')');
        }
      else if (name)
        g_string_append (s, name (n->window));
      else
        g_string_append_printf (s, "%p", n->window);
      return;
    }

  g_string_append (s, n->orient == LAYOUT_ORIENT_HORIZONTAL ? "(H" : "(V");
  for (i = 0; i < n->children->len; i++)
    {
      g_string_append_c (s, ' ');
      dump_node (g_ptr_array_index (n->children, i), s, name);
    }
  g_string_append_c (s, ')');
}

char *
layout_tree_dump (LayoutTree *tree,
                  const char *(*name) (gpointer))
{
  GString *s = g_string_new (NULL);

  if (tree->root)
    dump_node (tree->root, s, name);

  return g_string_free (s, FALSE);
}

/* --- modifications ----------------------------------------------------- */

/* Puts @repl where @old is in the leaf (active marker and tab slot). */
static void
node_replace_window (Node     *n,
                     gpointer  old,
                     gpointer  repl)
{
  if (n->tabs)
    {
      guint idx = 0;

      if (g_ptr_array_find (n->tabs, old, &idx))
        g_ptr_array_index (n->tabs, idx) = repl;
    }
  if (n->window == old)
    n->window = repl;
}

static gboolean
swap_windows (LayoutTree *tree,
                  gpointer    a,
                  gpointer    b)
{
  Node *na = g_hash_table_lookup (tree->leaves, a);
  Node *nb = g_hash_table_lookup (tree->leaves, b);

  if (!na || !nb)
    return FALSE;

  if (na == nb)
    {
      if (na->tabs)
        {
          guint ia = 0, ib = 0;

          g_ptr_array_find (na->tabs, a, &ia);
          g_ptr_array_find (na->tabs, b, &ib);
          g_ptr_array_index (na->tabs, ia) = b;
          g_ptr_array_index (na->tabs, ib) = a;
          tree->dirty = TRUE;
        }
      return TRUE;
    }

  node_replace_window (na, a, b);
  node_replace_window (nb, b, a);
  g_hash_table_insert (tree->leaves, a, nb);
  g_hash_table_insert (tree->leaves, b, na);
  tree->dirty = TRUE;
  return TRUE;
}

static gboolean
toggle_split (LayoutTree *tree,
                                gpointer    window)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  Node *split;
  int i;

  if (!leaf || !leaf->parent)
    return FALSE;

  split = leaf->parent;
  split->orient = split->orient == LAYOUT_ORIENT_HORIZONTAL ?
                  LAYOUT_ORIENT_VERTICAL : LAYOUT_ORIENT_HORIZONTAL;
  tree->dirty = TRUE;

  for (i = (int) split->children->len - 1; i >= 0; i--)
    merge_into_parent (g_ptr_array_index (split->children, i));

  merge_into_parent (split);
  return TRUE;
}

static gboolean
dir_is_horizontal (LayoutDirection dir)
{
  return dir == LAYOUT_DIR_LEFT || dir == LAYOUT_DIR_RIGHT;
}

static gboolean
dir_is_positive (LayoutDirection dir)
{
  return dir == LAYOUT_DIR_RIGHT || dir == LAYOUT_DIR_DOWN;
}

gboolean
layout_tree_resize (LayoutTree      *tree,
                    gpointer         window,
                    LayoutDirection  dir,
                    int              pixels)
{
  Node *node = g_hash_table_lookup (tree->leaves, window);
  LayoutOrientation axis = dir_is_horizontal (dir) ?
                           LAYOUT_ORIENT_HORIZONTAL : LAYOUT_ORIENT_VERTICAL;

  if (!node || pixels == 0)
    return FALSE;

  /* Scrolling: left/right change the width of the column instead. */
  if (tree->scrolling && axis == LAYOUT_ORIENT_HORIZONTAL)
    {
      Node *col = column_of (tree, node);
      int view_w = MAX (tree->area.width - 2 * tree->outer_gap, 1);
      double frac = effective_share (tree, col);
      /* @pixels moves the edge outward whichever side it is on: positive
       * widens the column. */
      double nf = CLAMP (frac + (double) pixels / (view_w + tree->gap), 0.1, 1.0);

      if (nf == frac)
        return FALSE;

      {
        double old_frac = col->col_frac;
        gboolean old_full = col->full_width;
        int old_w = column_width (tree, col, view_w);

        col->col_frac = nf;
        col->full_width = FALSE;
        /* Held at the clients' minimum: nothing to remember. */
        if (column_width (tree, col, view_w) == old_w)
          {
            col->col_frac = old_frac;
            col->full_width = old_full;
            return FALSE;
          }
      }

      tree->dirty = TRUE;
      return TRUE;
    }

  ensure_arranged (tree);

  for (; node->parent; node = node->parent)
    {
      Node *p = node->parent;
      int i, j, total, usable;
      Node *sib;
      double delta;

      if (p->orient != axis)
        continue;

      i = child_index (p, node);
      j = dir_is_positive (dir) ? i + 1 : i - 1;
      if (j < 0 || j >= (int) p->children->len)
        continue;

      sib = g_ptr_array_index (p->children, j);
      total = axis == LAYOUT_ORIENT_HORIZONTAL ? p->rect.width : p->rect.height;
      usable = total - (int) (p->children->len - 1) * tree->gap;
      if (usable <= 0)
        return FALSE;

      delta = (double) pixels / usable;
      if (delta > 0)
        delta = MIN (delta, sib->weight - tree->min_ratio);
      else
        delta = MAX (delta, tree->min_ratio - node->weight);

      if ((pixels > 0 && delta <= 1e-9) || (pixels < 0 && delta >= -1e-9))
        return FALSE;

      node->weight += delta;
      sib->weight -= delta;
      tree->dirty = TRUE;
      return TRUE;
    }

  return FALSE;
}

/* --- directional queries (used by layout-focus.c) ---------------------- */

static int
cross_center (const LayoutRect *r,
              LayoutDirection   dir)
{
  return dir_is_horizontal (dir) ? r->y + r->height / 2 : r->x + r->width / 2;
}

static Node *
descend (Node           *n,
         LayoutDirection dir,
         int             cross)
{
  while (n->is_split)
    {
      LayoutOrientation axis = dir_is_horizontal (dir) ?
                               LAYOUT_ORIENT_HORIZONTAL : LAYOUT_ORIENT_VERTICAL;
      guint i;

      if (n->orient == axis)
        {
          /* Entering from the side we are coming from. */
          n = g_ptr_array_index (n->children,
                                 dir_is_positive (dir) ? 0 : n->children->len - 1);
        }
      else
        {
          Node *best = NULL;
          int best_dist = G_MAXINT;

          for (i = 0; i < n->children->len; i++)
            {
              Node *c = g_ptr_array_index (n->children, i);
              int lo = dir_is_horizontal (dir) ? c->rect.y : c->rect.x;
              int hi = lo + (dir_is_horizontal (dir) ? c->rect.height : c->rect.width);
              int dist = cross < lo ? lo - cross : (cross >= hi ? cross - hi + 1 : 0);

              if (dist < best_dist)
                {
                  best = c;
                  best_dist = dist;
                }
            }
          n = best;
        }
    }

  return n;
}

gpointer
layout_tree_neighbor (LayoutTree      *tree,
                      gpointer         window,
                      LayoutDirection  dir)
{
  Node *node = g_hash_table_lookup (tree->leaves, window);
  LayoutOrientation axis = dir_is_horizontal (dir) ?
                           LAYOUT_ORIENT_HORIZONTAL : LAYOUT_ORIENT_VERTICAL;
  int cross;

  if (!node)
    return NULL;

  ensure_arranged (tree);
  cross = cross_center (&node->rect, dir);

  for (; node->parent; node = node->parent)
    {
      Node *p = node->parent;
      int j;

      if (p->orient != axis)
        continue;

      j = child_index (p, node) + (dir_is_positive (dir) ? 1 : -1);
      if (j >= 0 && j < (int) p->children->len)
        return descend (g_ptr_array_index (p->children, j), dir, cross)->window;
    }

  return NULL;
}

gpointer
layout_tree_entry_leaf (LayoutTree      *tree,
                        LayoutDirection  moving,
                        int              cross_pos)
{
  if (!tree->root)
    return NULL;

  ensure_arranged (tree);
  return descend (tree->root, moving, cross_pos)->window;
}

/* --- group operations -------------------------------------------------- */

/* Re-establishes the tree invariants after a structural edit: no split with
 * a single child, no split nested in a split of the same orientation,
 * sibling weights summing to 1. Returns the node that replaces @n. */
static Node *
normalize_node (Node *n)
{
  int i;

  if (!n->is_split)
    return n;

  for (i = 0; i < (int) n->children->len; i++)
    {
      Node *c = normalize_node (g_ptr_array_index (n->children, i));

      g_ptr_array_index (n->children, i) = c;
      c->parent = n;
    }

  if (n->children->len == 1)
    {
      Node *only = g_ptr_array_index (n->children, 0);

      if (n->col_frac > 0 && only->col_frac <= 0)
        only->col_frac = n->col_frac;
      only->full_width |= n->full_width;
      only->weight = n->weight;
      only->parent = n->parent;
      g_ptr_array_set_size (n->children, 0);
      node_free (n);
      return only;
    }

  for (i = (int) n->children->len - 1; i >= 0; i--)
    merge_into_parent (g_ptr_array_index (n->children, i));

  normalize_weights (n);
  return n;
}

static void
normalize_tree (LayoutTree *tree)
{
  if (!tree->root)
    return;

  tree->root = normalize_node (tree->root);
  tree->root->parent = NULL;
  tree->dirty = TRUE;
}

static gboolean
rotate_split (LayoutTree *tree,
                    gpointer    window,
                    gboolean    reverse)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  Node *split;
  Node **old;
  double *weights;
  guint i, n;

  if (!leaf || !leaf->parent)
    return FALSE;

  split = leaf->parent;
  n = split->children->len;
  old = g_new (Node *, n);
  weights = g_new (double, n);

  for (i = 0; i < n; i++)
    {
      old[i] = g_ptr_array_index (split->children, i);
      weights[i] = old[i]->weight;
    }

  /* Children move between slots; slot sizes stay where they are. */
  for (i = 0; i < n; i++)
    {
      Node *moved = old[reverse ? (i + 1) % n : (i + n - 1) % n];

      g_ptr_array_index (split->children, i) = moved;
      moved->weight = weights[i];
    }

  g_free (old);
  g_free (weights);
  tree->dirty = TRUE;
  return TRUE;
}

static void attach_tab (LayoutTree *tree, Node *stack, gpointer window);
static gboolean move_tab_out (LayoutTree *tree, Node *leaf, gpointer window,
                              LayoutDirection dir, Node *s);

static gboolean
move_leaf (LayoutTree      *tree,
                  gpointer         window,
                  LayoutDirection  dir)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  LayoutOrientation axis = dir_is_horizontal (dir) ?
                           LAYOUT_ORIENT_HORIZONTAL : LAYOUT_ORIENT_VERTICAL;
  Node *c, *a = NULL, *s = NULL;
  int cross, idx, sign = dir_is_positive (dir) ? 1 : -1;

  if (!leaf)
    return FALSE;

  ensure_arranged (tree);
  cross = cross_center (&leaf->rect, dir);

  for (c = leaf; c->parent; c = c->parent)
    {
      int j;

      if (c->parent->orient != axis)
        continue;

      j = child_index (c->parent, c) + sign;
      if (j >= 0 && j < (int) c->parent->children->len)
        {
          a = c->parent;
          s = g_ptr_array_index (a->children, j);
          break;
        }
    }

  if (!a)
    return FALSE;

  if (leaf->tabs)
    return move_tab_out (tree, leaf, window, dir, s);

  if (!s->is_split && s->tabs)
    {
      /* Onto a stack: become one of its tabs. s outlives the removal. */
      remove_window (tree, window);
      attach_tab (tree, s, window);
      return TRUE;
    }

  if (!s->is_split && c == leaf && a->children->len > 2)
    {
      /* COSMIC: with three or more siblings, moving onto a neighbouring
       * window groups the two (perpendicular split, windows keep their
       * relative order) instead of swapping. toggleOrientation then flips
       * just that group. Falls through to the swap if there is no room. */
      LayoutOrientation perp = axis == LAYOUT_ORIENT_HORIZONTAL ?
                               LAYOUT_ORIENT_VERTICAL : LAYOUT_ORIENT_HORIZONTAL;
      int extent = perp == LAYOUT_ORIENT_HORIZONTAL ? s->rect.width : s->rect.height;

      if (extent >= 2 * tree->min_size + tree->gap)
        {
          Node *group = node_new_split (perp);
          int i = child_index (a, c);

          g_ptr_array_remove_index (a->children, i);
          replace_node (tree, s, group);
          group->weight = s->weight + leaf->weight;
          s->weight = 0.5;
          leaf->weight = 0.5;
          s->parent = group;
          leaf->parent = group;
          if (sign < 0)
            {
              g_ptr_array_add (group->children, s);
              g_ptr_array_add (group->children, leaf);
            }
          else
            {
              g_ptr_array_add (group->children, leaf);
              g_ptr_array_add (group->children, s);
            }
          tree->dirty = TRUE;
          return TRUE;
        }
    }

  if (!s->is_split && c == leaf)
    {
      /* Next slot. */
      int i = child_index (a, c);
      Node *other = s;
      double w = c->weight;

      g_ptr_array_index (a->children, i) = other;
      g_ptr_array_index (a->children, i + sign) = c;
      c->weight = other->weight;
      other->weight = w;
      tree->dirty = TRUE;
      return TRUE;
    }

  /* Take the leaf out of its parent without collapsing anything yet, so
   * that @a, @c and @s stay valid. */
  g_ptr_array_remove_index (leaf->parent->children, child_index (leaf->parent, leaf));

  if (s->is_split)
    {
      /* Into the neighbouring group, at the slot nearest the leaf's centre. */
      guint k;

      idx = s->children->len;
      for (k = 0; k < s->children->len; k++)
        {
          Node *ch = g_ptr_array_index (s->children, k);
          int centre = dir_is_horizontal (dir) ? ch->rect.y + ch->rect.height / 2
                                               : ch->rect.x + ch->rect.width / 2;

          if (centre > cross)
            {
              idx = k;
              break;
            }
        }

      leaf->weight = 1.0 / s->children->len;
      leaf->parent = s;
      g_ptr_array_insert (s->children, idx, leaf);
    }
  else
    {
      /* Out of its group, next to the group in the direction of travel. The
       * leaf was removed from c's subtree, which still stands in @a. */
      idx = child_index (a, c) + (sign > 0 ? 1 : 0);
      leaf->weight = c->weight / 2;
      c->weight /= 2;
      leaf->parent = a;
      g_ptr_array_insert (a->children, idx, leaf);
    }

  normalize_tree (tree);
  return TRUE;
}

/* --- stacks ------------------------------------------------------------ */

/* Adds @window (already out of the tree) as the active tab after the active
 * one, turning a plain leaf into a stack. */
static void
attach_tab (LayoutTree *tree,
            Node       *stack,
            gpointer    window)
{
  guint idx = 0;

  if (!stack->tabs)
    {
      stack->tabs = g_ptr_array_new ();
      g_ptr_array_add (stack->tabs, stack->window);
    }

  g_ptr_array_find (stack->tabs, stack->window, &idx);
  g_ptr_array_insert (stack->tabs, idx + 1, window);
  stack->window = window;
  g_hash_table_insert (tree->leaves, window, stack);
  tree->dirty = TRUE;
}

/* Room for one more tile next to @node along @orientation? */
static gboolean
has_room (LayoutTree        *tree,
          Node              *node,
          LayoutOrientation  orientation)
{
  int extent;

  ensure_arranged (tree);
  extent = orientation == LAYOUT_ORIENT_HORIZONTAL ? node->rect.width : node->rect.height;
  return extent >= 2 * tree->min_size + tree->gap;
}

/* Takes @window out of its stack tile and makes it a new tile next to it
 * (after it, or before when @before). */
static gboolean
tab_to_tile (LayoutTree        *tree,
             Node              *stack,
             gpointer           window,
             LayoutOrientation  orientation,
             gboolean           before)
{
  gpointer anchor;
  Node *nl, *p;
  int i, j;

  if (!has_room (tree, stack, orientation))
    return FALSE;

  remove_window (tree, window);
  anchor = stack->window;
  if (!layout_tree_insert (tree, window, anchor, orientation))
    {
      attach_tab (tree, stack, window);
      return FALSE;
    }

  if (before)
    {
      nl = g_hash_table_lookup (tree->leaves, window);
      p = nl->parent;
      i = child_index (p, nl);
      j = child_index (p, stack);
      g_ptr_array_index (p->children, i) = stack;
      g_ptr_array_index (p->children, j) = nl;
    }

  tree->dirty = TRUE;
  return TRUE;
}

static gboolean
move_tab_out (LayoutTree      *tree,
              Node            *leaf,
              gpointer         window,
              LayoutDirection  dir,
              Node            *s)
{
  LayoutOrientation axis = dir_is_horizontal (dir) ?
                           LAYOUT_ORIENT_HORIZONTAL : LAYOUT_ORIENT_VERTICAL;

  if (!s->is_split && s->tabs)
    {
      /* Neighbouring stack: change stacks. */
      remove_window (tree, window);
      attach_tab (tree, s, window);
      return TRUE;
    }

  return tab_to_tile (tree, leaf, window, axis, !dir_is_positive (dir));
}

static gboolean
stack_windows (LayoutTree *tree,
                   gpointer    window,
                   gpointer    target)
{
  Node *nw = g_hash_table_lookup (tree->leaves, window);
  Node *nt = g_hash_table_lookup (tree->leaves, target);

  if (!nw || !nt || nw == nt)
    return FALSE;

  remove_window (tree, window);
  attach_tab (tree, nt, window);
  return TRUE;
}

gboolean
layout_tree_insert_tab (LayoutTree *tree,
                        gpointer    window,
                        gpointer    target)
{
  Node *nt = g_hash_table_lookup (tree->leaves, target);

  if (!nt || g_hash_table_contains (tree->leaves, window))
    return FALSE;

  attach_tab (tree, nt, window);
  return TRUE;
}

gboolean
layout_tree_unstack (LayoutTree        *tree,
                     gpointer           window,
                     LayoutOrientation  orientation)
{
  Node *n = g_hash_table_lookup (tree->leaves, window);

  if (!n || !n->tabs)
    return FALSE;

  return tab_to_tile (tree, n, window, orientation, FALSE);
}

static gboolean
toggle_tile_stack (LayoutTree *tree,
                          gpointer    window)
{
  Node *n = g_hash_table_lookup (tree->leaves, window);

  if (!n)
    return FALSE;

  if (n->tabs)
    {
      /* Dissolve into a split along the stack's long side. */
      LayoutOrientation o;
      Node *split;
      guint i;

      ensure_arranged (tree);
      o = n->rect.width >= n->rect.height ? LAYOUT_ORIENT_HORIZONTAL
                                          : LAYOUT_ORIENT_VERTICAL;
      if ((o == LAYOUT_ORIENT_HORIZONTAL ? n->rect.width : n->rect.height) <
          (int) n->tabs->len * tree->min_size + (int) (n->tabs->len - 1) * tree->gap)
        return FALSE;

      split = node_new_split (o);
      for (i = 0; i < n->tabs->len; i++)
        {
          gpointer w = g_ptr_array_index (n->tabs, i);
          Node *l = node_new_leaf (w);

          l->weight = 1.0 / n->tabs->len;
          l->parent = split;
          g_ptr_array_add (split->children, l);
          g_hash_table_insert (tree->leaves, w, l);
        }
      replace_node (tree, n, split);
      node_free (n);
      normalize_tree (tree);
      return TRUE;
    }
  else
    {
      /* Fold the parent split's windows into one stack tile. */
      Node *p = n->parent, *stack;
      GList *members, *l;

      if (!p)
        return FALSE;

      members = NULL;
      collect_windows (p, &members);
      members = g_list_reverse (members);

      stack = node_new_leaf (window);
      stack->tabs = g_ptr_array_new ();
      for (l = members; l; l = l->next)
        {
          g_ptr_array_add (stack->tabs, l->data);
          g_hash_table_insert (tree->leaves, l->data, stack);
        }
      g_list_free (members);

      replace_node (tree, p, stack);
      node_free (p);
      normalize_tree (tree);
      return TRUE;
    }
}

gboolean
layout_tree_stack_activate (LayoutTree *tree,
                            gpointer    window)
{
  Node *n = g_hash_table_lookup (tree->leaves, window);

  if (!n || !n->tabs || n->window == window)
    return FALSE;

  n->window = window;
  return TRUE;
}

gpointer
layout_tree_stack_cycle (LayoutTree *tree,
                         gpointer    window,
                         int         step)
{
  Node *n = g_hash_table_lookup (tree->leaves, window);
  guint idx = 0, len;

  if (!n || !n->tabs)
    return NULL;

  len = n->tabs->len;
  g_ptr_array_find (n->tabs, n->window, &idx);
  idx = (guint) ((((int) idx + step) % (int) len + (int) len) % (int) len);
  n->window = g_ptr_array_index (n->tabs, idx);
  return n->window;
}

gboolean
layout_tree_move_tab (LayoutTree *tree,
                      gpointer    window,
                      int         step)
{
  Node *n = g_hash_table_lookup (tree->leaves, window);
  guint idx = 0;
  int to;

  if (!n || !n->tabs)
    return FALSE;

  g_ptr_array_find (n->tabs, window, &idx);
  to = (int) idx + step;
  if (to < 0 || to >= (int) n->tabs->len || step == 0)
    return FALSE;

  g_ptr_array_index (n->tabs, idx) = g_ptr_array_index (n->tabs, to);
  g_ptr_array_index (n->tabs, to) = window;
  return TRUE;
}

gboolean
layout_tree_is_stacked (LayoutTree *tree,
                        gpointer    window)
{
  Node *n = g_hash_table_lookup (tree->leaves, window);

  return n && n->tabs;
}

gboolean
layout_tree_is_hidden (LayoutTree *tree,
                       gpointer    window)
{
  Node *n = g_hash_table_lookup (tree->leaves, window);

  return n && n->tabs && n->window != window;
}

GList *
layout_tree_get_stack (LayoutTree *tree,
                       gpointer    window)
{
  Node *n = g_hash_table_lookup (tree->leaves, window);
  GList *list = NULL;
  guint i;

  if (!n || !n->tabs)
    return NULL;

  for (i = n->tabs->len; i > 0; i--)
    list = g_list_prepend (list, g_ptr_array_index (n->tabs, i - 1));
  return list;
}

/* --- scrolling API ------------------------------------------------------ */

void
layout_tree_set_scrolling (LayoutTree *tree,
                           gboolean    scrolling,
                           double      default_frac)
{
  default_frac = CLAMP (default_frac, 0.1, 1.0);
  if (tree->scrolling != scrolling || tree->default_frac != default_frac)
    tree->dirty = TRUE;
  tree->scrolling = scrolling;
  tree->default_frac = default_frac;
  if (!scrolling)
    {
      tree->scroll_x = 0;
      tree->anchor = NULL;
      tree->anchor_bound = FALSE;
      tree->opened = tree->opener = NULL;
    }
}

void
layout_tree_set_center_single (LayoutTree *tree,
                               gboolean    center)
{
  if (tree->center_single == center)
    return;

  tree->center_single = center;
  if (!center && n_columns (tree) == 1)
    tree->scroll_x = 0;
  tree->dirty = TRUE;
}

gboolean
layout_tree_scroll_to (LayoutTree *tree,
                       gpointer    window,
                       gboolean    centre)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  guint n;
  int view_w, idx, old;
  g_autofree int *xs = NULL;
  g_autofree int *ws = NULL;

  if (!tree->scrolling || !leaf)
    return FALSE;

  /* Settle pending tree changes first, against the previous anchor. */
  ensure_arranged (tree);
  old = tree->scroll_x;

  n = n_columns (tree);
  xs = g_new (int, n);
  ws = g_new (int, n);
  view_w = MAX (tree->area.width - 2 * tree->outer_gap, 0);
  strip_metrics (tree, view_w, xs, ws);
  idx = column_index (tree, column_of (tree, leaf));
  if (idx < 0)
    return FALSE;

  tree->anchor = window;
  tree->anchor_x = xs[idx];
  tree->anchor_bound = TRUE;
  tree->scroll_x = layout_scroll_offset (xs[idx], ws[idx], view_w,
                                         tree->scroll_x,
                                         centre || (tree->center_single && n == 1));
  if (tree->scroll_x != old)
    tree->dirty = TRUE;
  return tree->scroll_x != old;
}

int
layout_tree_get_scroll (LayoutTree *tree)
{
  ensure_arranged (tree);
  return tree->scrolling ? tree->scroll_x : 0;
}

gboolean
layout_tree_is_offscreen (LayoutTree *tree,
                          gpointer    window)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  LayoutRect view;

  if (!tree->scrolling || !leaf)
    return FALSE;

  ensure_arranged (tree);
  view = tree->area;
  view.x += tree->outer_gap;
  view.width = MAX (view.width - 2 * tree->outer_gap, 0);
  return leaf->rect.x < view.x || leaf->rect.x + leaf->rect.width > view.x + view.width;
}

gboolean
layout_tree_insert_column (LayoutTree *tree,
                           gpointer    window,
                           gpointer    near)
{
  Node *leaf, *target, *col, *root;
  int idx;
  guint n, i;

  if (g_hash_table_contains (tree->leaves, window))
    return FALSE;

  leaf = node_new_leaf (window);
  g_hash_table_insert (tree->leaves, window, leaf);
  tree->dirty = TRUE;

  if (!tree->root)
    {
      tree->root = leaf;
      return TRUE;
    }

  if (!(tree->root->is_split && tree->root->orient == LAYOUT_ORIENT_HORIZONTAL))
    {
      /* The whole tree was one column: put it under a new H root. */
      Node *old = tree->root;

      root = node_new_split (LAYOUT_ORIENT_HORIZONTAL);
      old->parent = root;
      old->weight = 1.0;
      g_ptr_array_add (root->children, old);
      tree->root = root;
    }
  root = tree->root;

  target = near ? g_hash_table_lookup (tree->leaves, near) : NULL;
  col = target && target != leaf ? column_of (tree, target) : NULL;
  idx = col ? child_index (root, col) : (int) root->children->len - 1;

  n = root->children->len;
  for (i = 0; i < n; i++)
    ((Node *) g_ptr_array_index (root->children, i))->weight *= (double) n / (n + 1);
  leaf->weight = 1.0 / (n + 1);
  leaf->parent = root;
  g_ptr_array_insert (root->children, idx + 1, leaf);
  return TRUE;
}

gboolean
layout_tree_set_column_width (LayoutTree *tree,
                              gpointer    window,
                              double      frac)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);

  if (!leaf || !tree->scrolling)
    return FALSE;

  column_of (tree, leaf)->col_frac = CLAMP (frac, 0.1, 1.0);
  column_of (tree, leaf)->full_width = FALSE;
  tree->dirty = TRUE;
  return TRUE;
}

double
layout_tree_get_column_width (LayoutTree *tree,
                              gpointer    window)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);

  if (!leaf)
    return 0;

  return effective_share (tree, column_of (tree, leaf));
}

gboolean
layout_tree_toggle_full_width (LayoutTree *tree,
                               gpointer    window)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  Node *col;

  if (!leaf || !tree->scrolling)
    return FALSE;

  col = column_of (tree, leaf);
  col->full_width = !col->full_width;
  tree->dirty = TRUE;
  return TRUE;
}

/* The bottom tile of a column (where a consumed window goes) or its top one. */
static Node *
column_end (Node     *col,
            gboolean  bottom)
{
  while (col->is_split)
    col = g_ptr_array_index (col->children,
                             bottom ? col->children->len - 1 : 0);
  return col;
}

/* Whether the column can take one more window: a tab needs no room, a tile
 * at the bottom does (set_min_size()). */
static gboolean
column_has_room (LayoutTree *tree,
                 Node       *col)
{
  if (!col->is_split && col->tabs)
    return TRUE;
  return column_end (col, TRUE)->rect.height >= 2 * tree->min_size + tree->gap;
}

/* Moves @window to the bottom of the column holding @target, or into its tabs
 * if the column is a stack (niri's tabbed column). The caller has checked for
 * room. The view stays put, then follows @keep only as far as it
 * has to. */
static void
join_column (LayoutTree *tree,
             gpointer    window,
             gpointer    target,
             gpointer    keep)
{
  Node *to;
  gpointer near;

  /* No anchor while the tree is half edited: insert() arranges it. */
  tree->anchor = NULL;
  remove_window (tree, window);
  to = column_of (tree, g_hash_table_lookup (tree->leaves, target));
  near = column_end (to, TRUE)->window;
  if (!to->is_split && to->tabs)
    layout_tree_insert_tab (tree, window, near);
  else if (!layout_tree_insert (tree, window, near, LAYOUT_ORIENT_VERTICAL))
    layout_tree_insert_column (tree, window, near);
  tree->anchor = keep;
  tree->anchor_bound = FALSE;
}

/* Takes @window out of its shared column into one of the same width before
 * (@step < 0) or after it. */
static void
leave_column (LayoutTree *tree,
              gpointer    window,
              int         step)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  Node *col = column_of (tree, leaf);
  double frac = col->col_frac;
  gboolean full = col->full_width;
  gpointer stays;

  if (leaf->tabs && col == leaf)
    stays = g_ptr_array_index (leaf->tabs,
                               g_ptr_array_index (leaf->tabs, 0) == window ? 1 : 0);
  else
    {
      Node *other = column_end (col, TRUE);

      if (other == leaf)
        other = column_end (col, FALSE);
      stays = other->window;
    }

  tree->anchor = NULL;
  remove_window (tree, window);
  layout_tree_insert_column (tree, window, stays);

  leaf = g_hash_table_lookup (tree->leaves, window);
  col = column_of (tree, leaf);
  col->col_frac = frac;
  col->full_width = full;

  /* insert_column() puts it after the old column. */
  if (step < 0)
    {
      int idx = column_index (tree, col);
      GPtrArray *c = tree->root->children;

      g_ptr_array_remove_index (c, idx);
      g_ptr_array_insert (c, idx - 1, col);
    }

  tree->anchor = window;
  tree->anchor_bound = FALSE;
}

gboolean
layout_tree_consume (LayoutTree *tree,
                     gpointer    window)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  Node *col;
  int idx;

  if (!leaf || !tree->scrolling)
    return FALSE;

  ensure_arranged (tree);
  col = column_of (tree, leaf);
  idx = column_index (tree, col);
  if (idx < 0 || idx + 1 >= (int) n_columns (tree) || !column_has_room (tree, col))
    return FALSE;

  /* Like niri, the first window of the next column goes to the bottom. */
  join_column (tree, column_end (column_at (tree, idx + 1), FALSE)->window,
               window, tree->anchor);
  /* The focused tab stays in front of the one pulled in. */
  layout_tree_stack_activate (tree, window);
  return TRUE;
}

gboolean
layout_tree_expel (LayoutTree *tree,
                   gpointer    window)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);

  if (!leaf || !tree->scrolling)
    return FALSE;

  if (!column_of (tree, leaf)->is_split)
    return FALSE; /* alone in its column (a stack counts as one tile) */

  ensure_arranged (tree);
  leave_column (tree, window, 1);
  return TRUE;
}

gboolean
layout_tree_consume_or_expel (LayoutTree *tree,
                              gpointer    window,
                              int         step)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  Node *col, *to;
  int idx;

  if (!leaf || !tree->scrolling || step == 0)
    return FALSE;

  ensure_arranged (tree);
  col = column_of (tree, leaf);

  if (col->is_split || col->tabs)
    {
      leave_column (tree, window, step);
      return TRUE;
    }

  idx = column_index (tree, col) + (step < 0 ? -1 : 1);
  if (idx < 0 || idx >= (int) n_columns (tree))
    return FALSE;
  to = column_at (tree, idx);
  if (!column_has_room (tree, to))
    return FALSE;

  join_column (tree, window, column_end (to, TRUE)->window, window);
  return TRUE;
}

int
layout_tree_get_column (LayoutTree *tree,
                        gpointer    window,
                        int        *n_cols)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);

  if (n_cols)
    *n_cols = tree->root ? (int) n_columns (tree) : 0;
  return leaf ? column_index (tree, column_of (tree, leaf)) : -1;
}

gboolean
layout_tree_move_column (LayoutTree *tree,
                         gpointer    window,
                         int         step)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  int idx, to;

  if (!leaf || !tree->scrolling || n_columns (tree) < 2)
    return FALSE;

  idx = column_index (tree, column_of (tree, leaf));
  to = idx + step;
  if (idx < 0 || to < 0 || to >= (int) n_columns (tree))
    return FALSE;

  ensure_arranged (tree);
  tree->anchor_bound = FALSE;

  {
    GPtrArray *c = tree->root->children;
    gpointer tmp = g_ptr_array_index (c, idx);

    g_ptr_array_index (c, idx) = g_ptr_array_index (c, to);
    g_ptr_array_index (c, to) = tmp;
  }
  tree->dirty = TRUE;
  return TRUE;
}

gboolean
layout_tree_move_column_to_end (LayoutTree *tree,
                                gpointer    window,
                                int         step)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  Node *col;
  GPtrArray *c;
  int idx, to;

  if (!leaf || !tree->scrolling || step == 0 || n_columns (tree) < 2)
    return FALSE;

  col = column_of (tree, leaf);
  idx = column_index (tree, col);
  to = step < 0 ? 0 : (int) n_columns (tree) - 1;
  if (idx < 0 || idx == to)
    return FALSE;

  ensure_arranged (tree);
  c = tree->root->children;
  g_ptr_array_remove_index (c, idx);
  g_ptr_array_insert (c, to, col);
  tree->anchor_bound = FALSE;
  tree->dirty = TRUE;
  return TRUE;
}

gpointer
layout_tree_get_end_column_window (LayoutTree *tree,
                                   int         step)
{
  if (!tree->scrolling || !tree->root)
    return NULL;

  return column_end (column_at (tree, step < 0 ? 0 : n_columns (tree) - 1),
                     FALSE)->window;
}

/* The fully visible columns, which are next to each other on the strip:
 * [*left, *right) in strip coordinates. FALSE if the column of @window is not
 * one of them. */
static gboolean
visible_span (LayoutTree *tree,
              Node       *col,
              int         view_w,
              int        *left,
              int        *right)
{
  guint i, n = n_columns (tree);
  g_autofree int *xs = g_new (int, n);
  g_autofree int *ws = g_new (int, n);
  gboolean found = FALSE;

  strip_metrics (tree, view_w, xs, ws);
  *left = G_MAXINT;
  *right = G_MININT;
  for (i = 0; i < n; i++)
    {
      if (xs[i] < tree->scroll_x || xs[i] + ws[i] > tree->scroll_x + view_w)
        continue;
      *left = MIN (*left, xs[i]);
      *right = MAX (*right, xs[i] + ws[i]);
      found |= column_at (tree, i) == col;
    }
  return found;
}

gboolean
layout_tree_expand_column (LayoutTree *tree,
                           gpointer    window)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  Node *col;
  int view_w, left, right, free_w;

  if (!leaf || !tree->scrolling)
    return FALSE;

  ensure_arranged (tree);
  col = column_of (tree, leaf);
  view_w = MAX (tree->area.width - 2 * tree->outer_gap, 0);
  if (!visible_span (tree, col, view_w, &left, &right))
    return FALSE;

  free_w = view_w - (right - left);
  if (free_w <= 0)
    return FALSE;

  col->col_frac = MIN ((double) (column_width (tree, col, view_w) + free_w + tree->gap)
                       / (view_w + tree->gap), 1.0);
  col->full_width = FALSE;
  /* The group now fills the view: columns left of @col do not move. */
  tree->scroll_x = left;
  tree->anchor = window;
  tree->anchor_bound = FALSE;
  tree->dirty = TRUE;
  return TRUE;
}

gboolean
layout_tree_center_visible (LayoutTree *tree,
                            gpointer    window)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  int view_w, left, right, offset;

  if (!leaf || !tree->scrolling)
    return FALSE;

  ensure_arranged (tree);
  view_w = MAX (tree->area.width - 2 * tree->outer_gap, 0);
  if (!visible_span (tree, column_of (tree, leaf), view_w, &left, &right))
    return FALSE;

  offset = left - (view_w - (right - left)) / 2;
  if (offset == tree->scroll_x)
    return FALSE;

  tree->scroll_x = offset;
  tree->anchor = window;
  tree->anchor_bound = FALSE;
  tree->dirty = TRUE;
  return TRUE;
}

/* --- changes that have to know about the view --------------------------- */

gboolean
layout_tree_remove (LayoutTree *tree,
                    gpointer    window)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  int idx = -1;

  if (tree->scrolling && leaf && tree->anchor == window)
    {
      ensure_arranged (tree);
      idx = column_index (tree, column_of (tree, leaf));
    }

  if (!remove_window (tree, window))
    return FALSE;

  g_hash_table_remove (tree->limits, window);

  if (window == tree->opened || window == tree->opener)
    tree->opened = tree->opener = NULL;

  if (tree->anchor == window)
    tree->anchor = NULL;

  /* niri: the column that takes the removed one's place (the next one, or the
   * last) is where the view now stays. */
  if (idx >= 0 && tree->root)
    {
      Node *n = column_at (tree, MIN (idx, (int) n_columns (tree) - 1));

      while (n->is_split)
        n = g_ptr_array_index (n->children, 0);
      tree->anchor = n->window;
      tree->anchor_bound = FALSE;
    }

  return TRUE;
}

/* --- closing a window (scrolling) -------------------------------------- */

static int
column_x (LayoutTree *tree,
          Node       *col)
{
  int view_w = MAX (tree->area.width - 2 * tree->outer_gap, 0);
  g_autofree int *xs = g_new (int, n_columns (tree));

  strip_metrics (tree, view_w, xs, NULL);
  return xs[column_index (tree, col)];
}

void
layout_tree_note_opening (LayoutTree *tree,
                          gpointer    window,
                          gpointer    opener)
{
  Node *from = g_hash_table_lookup (tree->leaves, opener);

  if (!tree->scrolling || !from)
    return;

  ensure_arranged (tree);
  tree->opened = window;
  tree->opener = opener;
  tree->opener_offset = column_x (tree, column_of (tree, from)) - tree->scroll_x;
  tree->opened_focused = FALSE;
}

void
layout_tree_note_focus (LayoutTree *tree,
                        gpointer    window)
{
  if (!tree->opened || !g_hash_table_contains (tree->leaves, window))
    return;

  /* Until the new window has had the focus, other changes are the noise of
   * it being placed. */
  if (window == tree->opened)
    tree->opened_focused = TRUE;
  else if (tree->opened_focused)
    tree->opened = tree->opener = NULL;
}

gpointer
layout_tree_close (LayoutTree *tree,
                   gpointer    window)
{
  Node *leaf = g_hash_table_lookup (tree->leaves, window);
  Node *col, *from;
  gpointer next = NULL, back = NULL;
  int idx, offset = 0;

  if (!leaf || !tree->scrolling)
    {
      layout_tree_remove (tree, window);
      return NULL;
    }

  ensure_arranged (tree);
  col = column_of (tree, leaf);
  idx = column_index (tree, col);

  if (leaf->tabs)
    {
      /* Stays in the tile: the tab that takes over. */
      gpointer other = g_ptr_array_index (leaf->tabs,
                                          g_ptr_array_index (leaf->tabs, 0) == window ? 1 : 0);

      layout_tree_remove (tree, window);
      leaf = g_hash_table_lookup (tree->leaves, other);
      next = leaf->window;
    }
  else if (col->is_split)
    {
      /* Stays in the column: the window below, else the one above. */
      g_autoptr (GList) members = NULL;
      GList *at;

      collect_windows (col, &members);
      members = g_list_reverse (members);
      at = g_list_find (members, window);
      next = at->next ? at->next->data : at->prev->data;
      layout_tree_remove (tree, window);
    }
  else
    {
      from = tree->opened == window ?
             g_hash_table_lookup (tree->leaves, tree->opener) : NULL;
      if (from && column_index (tree, column_of (tree, from)) == idx - 1)
        {
          back = tree->opener;
          offset = tree->opener_offset;
        }

      layout_tree_remove (tree, window);
      if (!tree->root)
        return NULL;

      if (back)
        {
          from = g_hash_table_lookup (tree->leaves, back);
          tree->scroll_x = column_x (tree, column_of (tree, from)) - offset;
          next = back;
        }
      else
        next = column_end (column_at (tree, MIN (idx, (int) n_columns (tree) - 1)),
                           FALSE)->window;
    }

  /* The view stays, and moves only as far as @next needs. */
  tree->anchor = next;
  tree->anchor_bound = FALSE;
  tree->dirty = TRUE;
  return next;
}

/* The user rearranging windows: the view stays where it is (and then only moves
 * to keep the anchor visible) rather than following the anchor's column. */
static gboolean
keep_view (LayoutTree *tree,
           gboolean    changed)
{
  if (changed)
    tree->anchor_bound = FALSE;
  return changed;
}

gboolean
layout_tree_swap (LayoutTree *tree,
                  gpointer    a,
                  gpointer    b)
{
  ensure_arranged (tree);
  return keep_view (tree, swap_windows (tree, a, b));
}

gboolean
layout_tree_toggle_orientation (LayoutTree *tree,
                                gpointer    window)
{
  ensure_arranged (tree);
  return keep_view (tree, toggle_split (tree, window));
}

gboolean
layout_tree_rotate (LayoutTree *tree,
                    gpointer    window,
                    gboolean    reverse)
{
  ensure_arranged (tree);
  return keep_view (tree, rotate_split (tree, window, reverse));
}

gboolean
layout_tree_move (LayoutTree      *tree,
                  gpointer         window,
                  LayoutDirection  dir)
{
  ensure_arranged (tree);
  return keep_view (tree, move_leaf (tree, window, dir));
}

gboolean
layout_tree_stack (LayoutTree *tree,
                   gpointer    window,
                   gpointer    target)
{
  ensure_arranged (tree);
  return keep_view (tree, stack_windows (tree, window, target));
}

gboolean
layout_tree_toggle_stack (LayoutTree *tree,
                          gpointer    window)
{
  ensure_arranged (tree);
  return keep_view (tree, toggle_tile_stack (tree, window));
}

/* --- clients with sizes of their own ------------------------------------- */

void
layout_tree_set_limits (LayoutTree             *tree,
                        gpointer                window,
                        const LayoutSizeLimits *limits)
{
  static const LayoutSizeLimits none = { 0 };
  LayoutSizeLimits *old = g_hash_table_lookup (tree->limits, window);

  if (!limits)
    limits = &none;
  if (memcmp (old ? old : &none, limits, sizeof (none)) == 0)
    return;

  if (memcmp (limits, &none, sizeof (none)) == 0)
    g_hash_table_remove (tree->limits, window);
  else
    g_hash_table_insert (tree->limits, window,
                         g_memdup2 (limits, sizeof (*limits)));
  tree->dirty = TRUE;
}

#define WATCH_BURST_US (2 * G_USEC_PER_SEC)
/* How long a client gets to take a size before it counts as refusing it. */
#define WATCH_ANSWER_US (2 * G_USEC_PER_SEC)

static gboolean
rect_equal (const LayoutRect *a,
            const LayoutRect *b)
{
  return a->x == b->x && a->y == b->y &&
         a->width == b->width && a->height == b->height;
}

/* @size within the client's limits. */
static int
limited (int size,
         int min,
         int max)
{
  if (max > 0)
    size = MIN (size, max);
  return MAX (size, min);
}

LayoutWatchResult
layout_watch_check (LayoutWatch            *watch,
                    const LayoutRect       *tile,
                    const LayoutRect       *cur,
                    const LayoutSizeLimits *limits,
                    int                     slack,
                    int                     retries,
                    gint64                  now)
{
  int w = limited (tile->width, limits->min_width, limits->max_width);
  int h = limited (tile->height, limits->min_height, limits->max_height);
  gboolean same_tile;

  if (cur->x == tile->x && cur->y == tile->y &&
      cur->width <= w && cur->width >= w - slack &&
      cur->height <= h && cur->height >= h - slack)
    {
      *watch = (LayoutWatch) { 0 };
      return LAYOUT_WATCH_OK;
    }

  same_tile = watch->tries > 0 && rect_equal (&watch->asked, tile);

  /* Asked before and nothing changed: that is the window's answer. */
  if (same_tile && rect_equal (&watch->got, cur))
    return now - watch->last < WATCH_ANSWER_US ? LAYOUT_WATCH_WAIT
                                               : LAYOUT_WATCH_REFUSED;

  if (!same_tile || now - watch->last > WATCH_BURST_US)
    watch->tries = 0;
  if (watch->tries >= retries)
    return LAYOUT_WATCH_OK;

  watch->asked = *tile;
  watch->got = *cur;
  watch->tries++;
  watch->last = now;
  return LAYOUT_WATCH_FIX;
}
