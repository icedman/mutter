/*
 * Unit tests for the pure layout logic (layout-tree.c, layout-focus.c).
 */

#include "config.h"

#include <glib.h>
#include <math.h>

#include "compositor/mutterland/layout-focus.h"
#include "compositor/mutterland/layout-spring.h"
#include "compositor/mutterland/layout-tree.h"

#define W(n) GINT_TO_POINTER (n)

static const char *
name_of (gpointer w)
{
  static char bufs[8][16];
  static int i;
  char *b = bufs[i++ % 8];

  g_snprintf (b, 16, "%d", GPOINTER_TO_INT (w));
  return b;
}

static LayoutTree *
new_tree (int width, int height, int gap, int outer)
{
  LayoutTree *t = layout_tree_new ();
  LayoutRect area = { 0, 0, width, height };

  layout_tree_set_geometry (t, &area, gap, outer);
  return t;
}

static void
assert_dump (LayoutTree *t, const char *expected)
{
  g_autofree char *d = layout_tree_dump (t, name_of);

  g_assert_cmpstr (d, ==, expected);
}

static void
assert_rect (LayoutTree *t, int w, int x, int y, int width, int height)
{
  LayoutRect r;

  g_assert_true (layout_tree_get_rect (t, W (w), &r));
  g_assert_cmpint (r.x, ==, x);
  g_assert_cmpint (r.y, ==, y);
  g_assert_cmpint (r.width, ==, width);
  g_assert_cmpint (r.height, ==, height);
}

static void
test_single_and_two (void)
{
  LayoutTree *t = new_tree (1000, 600, 0, 0);

  g_assert_true (layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL));
  g_assert_false (layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL));
  assert_rect (t, 1, 0, 0, 1000, 600);

  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  assert_dump (t, "(H 1 2)");
  assert_rect (t, 1, 0, 0, 500, 600);
  assert_rect (t, 2, 500, 0, 500, 600);
  g_assert_cmpuint (layout_tree_get_n_windows (t), ==, 2);
  layout_tree_free (t);
}

static void
test_gaps (void)
{
  LayoutTree *t = new_tree (1000, 600, 10, 10);

  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  assert_rect (t, 1, 10, 10, 980, 580);

  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  assert_rect (t, 1, 10, 10, 485, 580);
  assert_rect (t, 2, 505, 10, 485, 580);
  layout_tree_free (t);
}

static void
test_insert_shapes (void)
{
  LayoutTree *t = new_tree (1000, 600, 0, 0);

  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  /* Same orientation: appended to the same split, halving 2's share. */
  layout_tree_insert (t, W (3), W (2), LAYOUT_ORIENT_HORIZONTAL);
  assert_dump (t, "(H 1 2 3)");
  assert_rect (t, 1, 0, 0, 500, 600);
  assert_rect (t, 2, 500, 0, 250, 600);
  assert_rect (t, 3, 750, 0, 250, 600);

  /* Different orientation: new nested split. */
  layout_tree_insert (t, W (4), W (2), LAYOUT_ORIENT_VERTICAL);
  assert_dump (t, "(H 1 (V 2 4) 3)");
  assert_rect (t, 2, 500, 0, 250, 300);
  assert_rect (t, 4, 500, 300, 250, 300);

  /* near == NULL => after the last leaf. */
  layout_tree_insert (t, W (5), NULL, LAYOUT_ORIENT_HORIZONTAL);
  assert_dump (t, "(H 1 (V 2 4) 3 5)");
  layout_tree_free (t);
}

static void
test_remove_collapse (void)
{
  LayoutTree *t = new_tree (1000, 600, 0, 0);

  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (3), W (2), LAYOUT_ORIENT_VERTICAL);
  assert_dump (t, "(H 1 (V 2 3))");

  g_assert_false (layout_tree_remove (t, W (9)));

  /* Removing the first promotes the nested split to root. */
  layout_tree_remove (t, W (1));
  assert_dump (t, "(V 2 3)");
  assert_rect (t, 2, 0, 0, 1000, 300);

  layout_tree_remove (t, W (2));
  assert_dump (t, "3");
  assert_rect (t, 3, 0, 0, 1000, 600);

  layout_tree_remove (t, W (3));
  assert_dump (t, "");
  g_assert_cmpuint (layout_tree_get_n_windows (t), ==, 0);
  layout_tree_free (t);
}

static void
test_remove_merges_same_orientation (void)
{
  LayoutTree *t = new_tree (1000, 800, 0, 0);

  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_VERTICAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_VERTICAL);
  layout_tree_insert (t, W (3), W (2), LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (4), W (3), LAYOUT_ORIENT_VERTICAL);
  assert_dump (t, "(V 1 (H 2 (V 3 4)))");

  layout_tree_remove (t, W (2));
  assert_dump (t, "(V 1 3 4)");
  assert_rect (t, 1, 0, 0, 1000, 400);
  assert_rect (t, 3, 0, 400, 1000, 200);
  assert_rect (t, 4, 0, 600, 1000, 200);
  layout_tree_free (t);
}

static void
test_auto_orientation (void)
{
  LayoutTree *t = new_tree (1000, 600, 0, 0);

  g_assert_cmpint (layout_tree_auto_orientation (t, NULL), ==, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  g_assert_cmpint (layout_tree_auto_orientation (t, W (1)), ==, LAYOUT_ORIENT_HORIZONTAL);

  /* 1 is now 500x600: taller than wide. */
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  g_assert_cmpint (layout_tree_auto_orientation (t, W (1)), ==, LAYOUT_ORIENT_VERTICAL);
  layout_tree_free (t);
}

static void
test_swap_and_toggle (void)
{
  LayoutTree *t = new_tree (1000, 600, 0, 0);

  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_VERTICAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_VERTICAL);
  layout_tree_insert (t, W (3), W (2), LAYOUT_ORIENT_HORIZONTAL);
  assert_dump (t, "(V 1 (H 2 3))");

  g_assert_true (layout_tree_swap (t, W (1), W (3)));
  assert_dump (t, "(V 3 (H 2 1))");
  assert_rect (t, 3, 0, 0, 1000, 300);
  g_assert_false (layout_tree_swap (t, W (1), W (9)));

  g_assert_true (layout_tree_toggle_orientation (t, W (2)));
  assert_dump (t, "(V 3 2 1)");

  g_assert_true (layout_tree_toggle_orientation (t, W (2)));
  assert_dump (t, "(H 3 2 1)");

  g_assert_false (layout_tree_toggle_orientation (t, W (9)));
  layout_tree_remove (t, W (1));
  layout_tree_remove (t, W (2));
  g_assert_false (layout_tree_toggle_orientation (t, W (3))); /* root leaf */
  layout_tree_free (t);
}

static void
test_resize (void)
{
  LayoutTree *t = new_tree (1000, 600, 0, 0);

  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);

  g_assert_true (layout_tree_resize (t, W (1), LAYOUT_DIR_RIGHT, 100));
  assert_rect (t, 1, 0, 0, 600, 600);
  assert_rect (t, 2, 600, 0, 400, 600);

  /* Shrinking 1's right edge. */
  g_assert_true (layout_tree_resize (t, W (1), LAYOUT_DIR_RIGHT, -100));
  assert_rect (t, 1, 0, 0, 500, 600);

  /* 2 has no sibling to its right; 1 has none to its left. */
  g_assert_false (layout_tree_resize (t, W (2), LAYOUT_DIR_RIGHT, 50));
  g_assert_false (layout_tree_resize (t, W (1), LAYOUT_DIR_LEFT, 50));
  /* No vertical split anywhere. */
  g_assert_false (layout_tree_resize (t, W (1), LAYOUT_DIR_DOWN, 50));

  /* 2 grows leftwards. */
  g_assert_true (layout_tree_resize (t, W (2), LAYOUT_DIR_LEFT, 100));
  assert_rect (t, 1, 0, 0, 400, 600);

  /* Clamped to min_ratio (0.1). */
  g_assert_true (layout_tree_resize (t, W (1), LAYOUT_DIR_RIGHT, 5000));
  assert_rect (t, 2, 900, 0, 100, 600);
  g_assert_false (layout_tree_resize (t, W (1), LAYOUT_DIR_RIGHT, 5000));

  /* A nested window resizes through its ancestor. */
  layout_tree_insert (t, W (3), W (1), LAYOUT_ORIENT_VERTICAL);
  g_assert_true (layout_tree_resize (t, W (3), LAYOUT_DIR_RIGHT, -100));
  assert_rect (t, 2, 800, 0, 200, 600);
  layout_tree_free (t);
}

static void
test_neighbors (void)
{
  LayoutTree *t = new_tree (1000, 600, 0, 0);

  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (3), W (2), LAYOUT_ORIENT_VERTICAL);
  assert_dump (t, "(H 1 (V 2 3))");

  g_assert_true (layout_tree_neighbor (t, W (2), LAYOUT_DIR_LEFT) == W (1));
  g_assert_true (layout_tree_neighbor (t, W (3), LAYOUT_DIR_LEFT) == W (1));
  g_assert_true (layout_tree_neighbor (t, W (2), LAYOUT_DIR_DOWN) == W (3));
  g_assert_true (layout_tree_neighbor (t, W (3), LAYOUT_DIR_UP) == W (2));
  g_assert_null (layout_tree_neighbor (t, W (2), LAYOUT_DIR_RIGHT));
  g_assert_null (layout_tree_neighbor (t, W (2), LAYOUT_DIR_UP));
  g_assert_null (layout_tree_neighbor (t, W (3), LAYOUT_DIR_DOWN));
  g_assert_null (layout_tree_neighbor (t, W (1), LAYOUT_DIR_LEFT));
  g_assert_null (layout_tree_neighbor (t, W (9), LAYOUT_DIR_LEFT));
  /* 1's centre (y=300) falls in 3's range [300,600). */
  g_assert_true (layout_tree_neighbor (t, W (1), LAYOUT_DIR_RIGHT) == W (3));

  /* Entering from the right lands on the leaf aligned with cross_pos. */
  g_assert_true (layout_tree_entry_leaf (t, LAYOUT_DIR_LEFT, 100) == W (2));
  g_assert_true (layout_tree_entry_leaf (t, LAYOUT_DIR_LEFT, 500) == W (3));
  /* Entering from the left lands on the first column. */
  g_assert_true (layout_tree_entry_leaf (t, LAYOUT_DIR_RIGHT, 500) == W (1));
  layout_tree_free (t);

  /* Moving vertically through a horizontal sub-split picks by column. */
  t = new_tree (1000, 600, 0, 0);
  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_VERTICAL);
  layout_tree_insert (t, W (3), W (1), LAYOUT_ORIENT_VERTICAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  assert_dump (t, "(V (H 1 2) 3)");
  g_assert_true (layout_tree_neighbor (t, W (3), LAYOUT_DIR_UP) == W (1) ||
                 layout_tree_neighbor (t, W (3), LAYOUT_DIR_UP) == W (2));
  /* 3 spans the full width: centre x=500 belongs to 2's column [500,1000). */
  g_assert_true (layout_tree_neighbor (t, W (3), LAYOUT_DIR_UP) == W (2));
  g_assert_true (layout_tree_neighbor (t, W (1), LAYOUT_DIR_DOWN) == W (3));
  layout_tree_free (t);
}

static void
test_floating_focus (void)
{
  LayoutFocusRect rects[] = {
    { W (1), {   0,   0, 300, 300 } },
    { W (2), { 400,   0, 300, 300 } },
    { W (3), { 800,  20, 300, 300 } },
    { W (4), { 400, 400, 300, 300 } },
  };

  g_assert_true (layout_focus_floating_neighbor (rects, 4, W (1), LAYOUT_DIR_RIGHT) == W (2));
  g_assert_true (layout_focus_floating_neighbor (rects, 4, W (2), LAYOUT_DIR_RIGHT) == W (3));
  g_assert_true (layout_focus_floating_neighbor (rects, 4, W (3), LAYOUT_DIR_LEFT) == W (2));
  g_assert_true (layout_focus_floating_neighbor (rects, 4, W (2), LAYOUT_DIR_DOWN) == W (4));
  g_assert_true (layout_focus_floating_neighbor (rects, 4, W (4), LAYOUT_DIR_UP) == W (2));
  g_assert_null (layout_focus_floating_neighbor (rects, 4, W (3), LAYOUT_DIR_RIGHT));
  g_assert_null (layout_focus_floating_neighbor (rects, 4, W (1), LAYOUT_DIR_LEFT));
  g_assert_null (layout_focus_floating_neighbor (rects, 4, W (9), LAYOUT_DIR_LEFT));

  /* Entering moving right => leftmost; moving left => rightmost. */
  g_assert_true (layout_focus_floating_entry (rects, 4, LAYOUT_DIR_RIGHT, 150) == W (1));
  g_assert_true (layout_focus_floating_entry (rects, 4, LAYOUT_DIR_LEFT, 150) == W (3));
  g_assert_true (layout_focus_floating_entry (rects, 4, LAYOUT_DIR_DOWN, 550) == W (2));
  g_assert_true (layout_focus_floating_entry (rects, 4, LAYOUT_DIR_UP, 550) == W (4));
  g_assert_null (layout_focus_floating_entry (rects, 0, LAYOUT_DIR_UP, 0));
}

static void
test_spill (void)
{
  int out = -1;
  gboolean ne[] = { TRUE, FALSE, FALSE, TRUE };

  /* Horizontal axis. */
  g_assert_true (layout_focus_spill_target (LAYOUT_DIR_RIGHT, LAYOUT_WS_AXIS_HORIZONTAL, 0, 3, FALSE, FALSE, NULL, &out));
  g_assert_cmpint (out, ==, 1);
  g_assert_false (layout_focus_spill_target (LAYOUT_DIR_LEFT, LAYOUT_WS_AXIS_HORIZONTAL, 0, 3, FALSE, FALSE, NULL, &out));
  g_assert_true (layout_focus_spill_target (LAYOUT_DIR_LEFT, LAYOUT_WS_AXIS_HORIZONTAL, 0, 3, TRUE, FALSE, NULL, &out));
  g_assert_cmpint (out, ==, 2);
  g_assert_false (layout_focus_spill_target (LAYOUT_DIR_RIGHT, LAYOUT_WS_AXIS_HORIZONTAL, 2, 3, FALSE, FALSE, NULL, &out));
  g_assert_true (layout_focus_spill_target (LAYOUT_DIR_RIGHT, LAYOUT_WS_AXIS_HORIZONTAL, 2, 3, TRUE, FALSE, NULL, &out));
  g_assert_cmpint (out, ==, 0);
  /* Vertical keys don't spill on a horizontal axis. */
  g_assert_false (layout_focus_spill_target (LAYOUT_DIR_UP, LAYOUT_WS_AXIS_HORIZONTAL, 1, 3, TRUE, FALSE, NULL, &out));
  g_assert_false (layout_focus_spill_target (LAYOUT_DIR_DOWN, LAYOUT_WS_AXIS_HORIZONTAL, 1, 3, TRUE, FALSE, NULL, &out));

  /* Vertical axis. */
  g_assert_true (layout_focus_spill_target (LAYOUT_DIR_DOWN, LAYOUT_WS_AXIS_VERTICAL, 1, 3, FALSE, FALSE, NULL, &out));
  g_assert_cmpint (out, ==, 2);
  g_assert_false (layout_focus_spill_target (LAYOUT_DIR_LEFT, LAYOUT_WS_AXIS_VERTICAL, 1, 3, TRUE, FALSE, NULL, &out));

  /* Both. */
  g_assert_true (layout_focus_spill_target (LAYOUT_DIR_UP, LAYOUT_WS_AXIS_BOTH, 1, 3, FALSE, FALSE, NULL, &out));
  g_assert_cmpint (out, ==, 0);
  g_assert_true (layout_focus_spill_target (LAYOUT_DIR_RIGHT, LAYOUT_WS_AXIS_BOTH, 1, 3, FALSE, FALSE, NULL, &out));
  g_assert_cmpint (out, ==, 2);

  /* Single workspace / bad index. */
  g_assert_false (layout_focus_spill_target (LAYOUT_DIR_RIGHT, LAYOUT_WS_AXIS_HORIZONTAL, 0, 1, TRUE, FALSE, NULL, &out));
  g_assert_false (layout_focus_spill_target (LAYOUT_DIR_RIGHT, LAYOUT_WS_AXIS_HORIZONTAL, 5, 3, TRUE, FALSE, NULL, &out));

  /* Skip empty: 0 -> (1,2 empty) -> 3. */
  g_assert_true (layout_focus_spill_target (LAYOUT_DIR_RIGHT, LAYOUT_WS_AXIS_HORIZONTAL, 0, 4, FALSE, TRUE, ne, &out));
  g_assert_cmpint (out, ==, 3);
  g_assert_true (layout_focus_spill_target (LAYOUT_DIR_LEFT, LAYOUT_WS_AXIS_HORIZONTAL, 0, 4, TRUE, TRUE, ne, &out));
  g_assert_cmpint (out, ==, 3);
  g_assert_false (layout_focus_spill_target (LAYOUT_DIR_RIGHT, LAYOUT_WS_AXIS_HORIZONTAL, 3, 4, FALSE, TRUE, ne, &out));
  /* Everything else empty: nowhere to go even with wrap. */
  ne[3] = FALSE;
  g_assert_false (layout_focus_spill_target (LAYOUT_DIR_RIGHT, LAYOUT_WS_AXIS_HORIZONTAL, 0, 4, TRUE, TRUE, ne, &out));
}

/* --- randomized invariant check ---------------------------------------- */

/* Validates the dump: every split has >= 2 children, no split is directly
 * nested in a split of the same orientation. */
static void
check_dump_invariants (const char *d)
{
  char orient[64];
  int count[64];
  int depth = 0;
  const char *p;

  for (p = d; *p; p++)
    {
      if (*p == '(')
        {
          if (depth > 0)
            {
              g_assert_cmpint (orient[depth - 1], !=, p[1]);
              count[depth - 1]++;
            }
          g_assert_cmpint (depth, <, 63);
          orient[depth] = p[1];
          count[depth] = 0;
          depth++;
          p++;
        }
      else if (*p == ')')
        {
          depth--;
          g_assert_cmpint (count[depth], >=, 2);
        }
      else if (*p >= '0' && *p <= '9')
        {
          if (depth > 0)
            count[depth - 1]++;
          while (p[1] >= '0' && p[1] <= '9')
            p++;
        }
    }

  g_assert_cmpint (depth, ==, 0);
}

static void
check_tiling (LayoutTree *t, const LayoutRect *area, guint expected_n)
{
  GArray *out = g_array_new (FALSE, FALSE, sizeof (LayoutLeafRect));
  long total = 0;
  guint i, j;

  layout_tree_arrange (t, out);
  g_assert_cmpuint (out->len, ==, expected_n);

  for (i = 0; i < out->len; i++)
    {
      LayoutLeafRect *a = &g_array_index (out, LayoutLeafRect, i);

      g_assert_cmpint (a->rect.width, >, 0);
      g_assert_cmpint (a->rect.height, >, 0);
      g_assert_cmpint (a->rect.x, >=, area->x);
      g_assert_cmpint (a->rect.y, >=, area->y);
      g_assert_cmpint (a->rect.x + a->rect.width, <=, area->x + area->width);
      g_assert_cmpint (a->rect.y + a->rect.height, <=, area->y + area->height);
      total += (long) a->rect.width * a->rect.height;

      for (j = i + 1; j < out->len; j++)
        {
          LayoutLeafRect *b = &g_array_index (out, LayoutLeafRect, j);
          gboolean disjoint = a->rect.x + a->rect.width <= b->rect.x ||
                              b->rect.x + b->rect.width <= a->rect.x ||
                              a->rect.y + a->rect.height <= b->rect.y ||
                              b->rect.y + b->rect.height <= a->rect.y;

          g_assert_true (disjoint);
        }
    }

  /* With no gaps the leaves tile the area exactly. */
  if (expected_n > 0)
    g_assert_cmpint (total, ==, (long) area->width * area->height);

  g_array_free (out, TRUE);
}

static void
test_min_size (void)
{
  LayoutTree *t = new_tree (100, 100, 0, 0);

  layout_tree_set_min_size (t, 30);
  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  g_assert_true (layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL)); /* 50+50 */
  g_assert_false (layout_tree_insert (t, W (3), W (1), LAYOUT_ORIENT_HORIZONTAL)); /* 50 < 60 */
  g_assert_false (layout_tree_contains (t, W (3)));
  assert_dump (t, "(H 1 2)");
  g_assert_true (layout_tree_insert (t, W (3), W (1), LAYOUT_ORIENT_VERTICAL));
  layout_tree_free (t);
}

static void
test_rotate (void)
{
  LayoutTree *t = new_tree (1000, 600, 0, 0);

  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (3), W (2), LAYOUT_ORIENT_HORIZONTAL);
  assert_dump (t, "(H 1 2 3)");
  assert_rect (t, 1, 0, 0, 500, 600);

  g_assert_true (layout_tree_rotate (t, W (2), FALSE));
  assert_dump (t, "(H 3 1 2)");
  assert_rect (t, 3, 0, 0, 500, 600); /* slot sizes stay */
  assert_rect (t, 1, 500, 0, 250, 600);

  g_assert_true (layout_tree_rotate (t, W (2), TRUE));
  assert_dump (t, "(H 1 2 3)");
  assert_rect (t, 1, 0, 0, 500, 600);

  layout_tree_remove (t, W (2));
  layout_tree_remove (t, W (3));
  g_assert_false (layout_tree_rotate (t, W (1), FALSE)); /* root leaf */
  layout_tree_free (t);
}

static void
test_move (void)
{
  LayoutTree *t = new_tree (1000, 600, 0, 0);

  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (3), W (2), LAYOUT_ORIENT_VERTICAL);
  assert_dump (t, "(H 1 (V 2 3))");

  /* Into the neighbouring group. */
  g_assert_true (layout_tree_move (t, W (1), LAYOUT_DIR_RIGHT));
  assert_dump (t, "(V 2 1 3)");

  /* 1 sits in the middle of a vertical stack; no horizontal ancestor. */
  g_assert_false (layout_tree_move (t, W (1), LAYOUT_DIR_LEFT));
  g_assert_true (layout_tree_move (t, W (1), LAYOUT_DIR_DOWN));
  assert_dump (t, "(V 2 (H 1 3))");
  g_assert_false (layout_tree_move (t, W (1), LAYOUT_DIR_DOWN));

  layout_tree_free (t);

  /* Out of a group. */
  t = new_tree (1000, 600, 0, 0);
  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (3), W (2), LAYOUT_ORIENT_VERTICAL);
  assert_dump (t, "(H 1 (V 2 3))");
  g_assert_true (layout_tree_move (t, W (3), LAYOUT_DIR_LEFT));
  assert_dump (t, "(H 1 3 2)");
  g_assert_false (layout_tree_move (t, W (1), LAYOUT_DIR_LEFT));
  /* COSMIC: with 3+ siblings, moving onto a neighbour groups the two. */
  g_assert_true (layout_tree_move (t, W (1), LAYOUT_DIR_RIGHT));
  assert_dump (t, "(H (V 1 3) 2)");
  layout_tree_free (t);

  /* Three columns, focus on the right-most: group it with its left
   * neighbour, then toggleOrientation flips just that group. */
  t = new_tree (1000, 600, 0, 0);
  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (3), W (2), LAYOUT_ORIENT_HORIZONTAL);
  assert_dump (t, "(H 1 2 3)");
  g_assert_true (layout_tree_move (t, W (3), LAYOUT_DIR_LEFT));
  assert_dump (t, "(H 1 (V 2 3))");
  g_assert_true (layout_tree_toggle_orientation (t, W (3)));
  assert_dump (t, "(H 1 2 3)");
  layout_tree_free (t);

  /* Exactly two siblings still swap. */
  t = new_tree (1000, 600, 0, 0);
  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  g_assert_true (layout_tree_move (t, W (2), LAYOUT_DIR_LEFT));
  assert_dump (t, "(H 2 1)");
  layout_tree_free (t);
}

static void
test_random_invariants (void)
{
  LayoutRect area = { 0, 0, 1920, 1080 };
  LayoutTree *t = layout_tree_new ();
  GList *present = NULL;
  int next = 1, step;

  layout_tree_set_geometry (t, &area, 0, 0);
  layout_tree_set_min_size (t, 40);

  for (step = 0; step < 3000; step++)
    {
      guint n = g_list_length (present);
      int op = g_test_rand_int_range (0, 10);

      if (op < 4 || n == 0)
        {
          gpointer near = n ? g_list_nth_data (present, g_test_rand_int_range (0, n)) : NULL;
          LayoutOrientation o = g_test_rand_int_range (0, 2) ?
                                LAYOUT_ORIENT_HORIZONTAL : LAYOUT_ORIENT_VERTICAL;

          if (n >= 12)
            continue;
          /* May legitimately refuse when the target is too small. */
          if (layout_tree_insert (t, W (next), near, o))
            present = g_list_append (present, W (next++));
          else
            g_assert_false (layout_tree_contains (t, W (next)));
        }
      else if (op < 7)
        {
          gpointer w = g_list_nth_data (present, g_test_rand_int_range (0, n));

          g_assert_true (layout_tree_remove (t, w));
          present = g_list_remove (present, w);
        }
      else if (op == 7 && n > 1)
        {
          gpointer a = g_list_nth_data (present, g_test_rand_int_range (0, n));
          gpointer b = g_list_nth_data (present, g_test_rand_int_range (0, n));

          g_assert_true (layout_tree_swap (t, a, b));
        }
      else if (op == 8)
        {
          gpointer w = g_list_nth_data (present, g_test_rand_int_range (0, n));
          int which = g_test_rand_int_range (0, 3);

          if (which == 0)
            layout_tree_toggle_orientation (t, w);
          else if (which == 1)
            layout_tree_rotate (t, w, g_test_rand_int_range (0, 2));
          else
            {
              LayoutDirection d = g_test_rand_int_range (0, 4);
              gpointer nb = layout_tree_neighbor (t, w, d);

              /* move succeeds exactly where focus has somewhere to go. */
              g_assert_cmpint (layout_tree_move (t, w, d), ==, nb != NULL);
            }
        }
      else
        {
          layout_tree_resize (t, g_list_nth_data (present, g_test_rand_int_range (0, n)),
                              g_test_rand_int_range (0, 4),
                              g_test_rand_int_range (-200, 200));
        }

      {
        g_autofree char *d = layout_tree_dump (t, name_of);

        check_dump_invariants (d);
      }
      g_assert_cmpuint (layout_tree_get_n_windows (t), ==, g_list_length (present));
      check_tiling (t, &area, g_list_length (present));

      /* Every neighbour query returns a window in the tree (or NULL). */
      if (present)
        {
          gpointer w = g_list_nth_data (present, g_test_rand_int_range (0, g_list_length (present)));
          gpointer nb = layout_tree_neighbor (t, w, g_test_rand_int_range (0, 4));

          g_assert_true (nb == NULL || (nb != w && layout_tree_contains (t, nb)));
        }
    }

  g_list_free (present);
  layout_tree_free (t);
}

static void
test_spring (void)
{
  double d;

  for (d = 0.1; d <= 2.0; d += 0.15)
    {
      double prev_t, last = 0;
      int i;

      g_assert_cmpfloat (layout_spring_progress (-1, d), ==, 0);
      g_assert_cmpfloat (layout_spring_progress (0, d), ==, 0);
      g_assert_cmpfloat (layout_spring_progress (1, d), ==, 1);
      g_assert_cmpfloat (layout_spring_progress (5, d), ==, 1);

      /* Settled close to 1 just before the end. */
      g_assert_cmpfloat (fabs (layout_spring_progress (0.999, d) - 1), <, 0.01);

      /* Always finite. */
      for (i = 0, prev_t = 0; i <= 1000; i++, prev_t = i / 1000.0)
        {
          last = layout_spring_progress (prev_t, d);
          g_assert_true (isfinite (last));
        }

      if (d >= 1.0)
        g_assert_cmpfloat (layout_spring_peak (d), <=, 1.0 + 1e-9);
      else
        g_assert_cmpfloat (layout_spring_peak (d), >, 1.0);
    }

  /* Less damping overshoots more. */
  g_assert_cmpfloat (layout_spring_peak (0.4), >, layout_spring_peak (0.7));
  /* Known value: zeta 0.5 peaks near 1.16 (e^(-pi*0.5/sqrt(0.75)) = 0.163). */
  g_assert_cmpfloat (fabs (layout_spring_peak (0.5) - 1.163), <, 0.01);
}

static LayoutTree *
three (void)
{
  LayoutTree *t = new_tree (900, 600, 0, 0);

  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (3), W (2), LAYOUT_ORIENT_HORIZONTAL);
  return t;
}

static void
test_stack_basic (void)
{
  LayoutTree *t = three ();
  GArray *out = g_array_new (FALSE, FALSE, sizeof (LayoutLeafRect));
  GList *l;

  /* Stack 3 onto 2: becomes the active tab, 2 keeps its tile. */
  g_assert_true (layout_tree_stack (t, W (3), W (2)));
  assert_dump (t, "(H 1 (S 2 [3]))");
  g_assert_false (layout_tree_stack (t, W (3), W (2))); /* same tile */
  g_assert_cmpuint (layout_tree_get_n_windows (t), ==, 3);
  assert_rect (t, 2, 600, 0, 300, 600);
  assert_rect (t, 3, 600, 0, 300, 600); /* shares the tile */

  g_assert_true (layout_tree_is_hidden (t, W (2)));
  g_assert_false (layout_tree_is_hidden (t, W (3)));
  g_assert_false (layout_tree_is_stacked (t, W (1)));

  /* arrange reports every member, inactive ones flagged. */
  layout_tree_arrange (t, out);
  g_assert_cmpuint (out->len, ==, 3);
  g_assert_false (g_array_index (out, LayoutLeafRect, 0).hidden);
  g_assert_true (g_array_index (out, LayoutLeafRect, 1).hidden);   /* 2 */
  g_assert_false (g_array_index (out, LayoutLeafRect, 2).hidden);  /* 3 */
  g_array_free (out, TRUE);

  /* Activate / cycle. */
  g_assert_true (layout_tree_stack_activate (t, W (2)));
  assert_dump (t, "(H 1 (S [2] 3))");
  g_assert_false (layout_tree_stack_activate (t, W (2)));
  g_assert_true (layout_tree_stack_cycle (t, W (2), 1) == W (3));
  g_assert_true (layout_tree_stack_cycle (t, W (3), 1) == W (2)); /* wraps */
  g_assert_true (layout_tree_stack_cycle (t, W (2), -1) == W (3));
  g_assert_null (layout_tree_stack_cycle (t, W (1), 1));

  l = layout_tree_get_stack (t, W (3));
  g_assert_cmpuint (g_list_length (l), ==, 2);
  g_list_free (l);

  /* Reorder. */
  g_assert_true (layout_tree_move_tab (t, W (3), -1));
  assert_dump (t, "(H 1 (S [3] 2))");
  g_assert_false (layout_tree_move_tab (t, W (3), -1));

  layout_tree_free (t);
}

static void
test_stack_insert_tab (void)
{
  LayoutTree *t = three ();

  /* A new window joins an existing tile as the active tab, no room needed. */
  g_assert_true (layout_tree_insert_tab (t, W (4), W (2)));
  assert_dump (t, "(H 1 (S 2 [4]) 3)");
  g_assert_true (layout_tree_insert_tab (t, W (5), W (4)));
  assert_dump (t, "(H 1 (S 2 4 [5]) 3)");

  /* Refused: unknown target, or window already in the tree. */
  g_assert_false (layout_tree_insert_tab (t, W (6), W (9)));
  g_assert_false (layout_tree_insert_tab (t, W (1), W (2)));
  layout_tree_free (t);
}

static void
test_stack_remove (void)
{
  LayoutTree *t = three ();

  layout_tree_stack (t, W (3), W (2));
  layout_tree_stack (t, W (1), W (2));
  assert_dump (t, "(S 2 3 [1])");

  /* Removing the active tab activates the previous one. */
  layout_tree_remove (t, W (1));
  assert_dump (t, "(S 2 [3])");

  /* Down to one member: plain leaf again. */
  layout_tree_remove (t, W (2));
  assert_dump (t, "3");
  g_assert_false (layout_tree_is_stacked (t, W (3)));

  /* First active removed: next one takes over. */
  layout_tree_free (t);
  t = three ();
  layout_tree_toggle_stack (t, W (1));
  assert_dump (t, "(S [1] 2 3)");
  layout_tree_stack_activate (t, W (1));
  layout_tree_remove (t, W (1));
  assert_dump (t, "(S [2] 3)");
  layout_tree_free (t);
}

static void
test_stack_toggle (void)
{
  LayoutTree *t = three ();

  /* Fold the parent split into one stack. */
  g_assert_true (layout_tree_toggle_stack (t, W (2)));
  assert_dump (t, "(S 1 [2] 3)");
  assert_rect (t, 1, 0, 0, 900, 600);
  assert_rect (t, 3, 0, 0, 900, 600);

  /* Dissolve along the long side. */
  g_assert_true (layout_tree_toggle_stack (t, W (2)));
  assert_dump (t, "(H 1 2 3)");

  /* A lone window has nothing to fold. */
  layout_tree_remove (t, W (2));
  layout_tree_remove (t, W (3));
  g_assert_false (layout_tree_toggle_stack (t, W (1)));
  layout_tree_free (t);
}

static void
test_stack_neighbors (void)
{
  LayoutTree *t = three ();

  layout_tree_stack (t, W (3), W (2));
  assert_dump (t, "(H 1 (S 2 [3]))");

  /* The stack is one tile and resolves to its active tab. */
  g_assert_true (layout_tree_neighbor (t, W (1), LAYOUT_DIR_RIGHT) == W (3));
  g_assert_true (layout_tree_neighbor (t, W (2), LAYOUT_DIR_LEFT) == W (1));
  g_assert_null (layout_tree_neighbor (t, W (3), LAYOUT_DIR_RIGHT));
  g_assert_true (layout_tree_entry_leaf (t, LAYOUT_DIR_LEFT, 100) == W (3));

  /* Resize acts on the tile. */
  g_assert_true (layout_tree_resize (t, W (3), LAYOUT_DIR_LEFT, 90));
  assert_rect (t, 2, 510, 0, 390, 600);
  layout_tree_free (t);
}

static void
test_stack_move (void)
{
  LayoutTree *t = three ();

  /* A plain window moving onto a stack joins it. */
  layout_tree_stack (t, W (3), W (2));
  g_assert_true (layout_tree_move (t, W (1), LAYOUT_DIR_RIGHT));
  assert_dump (t, "(S 2 3 [1])");
  layout_tree_free (t);

  /* A tab moving out becomes its own tile next to the stack. */
  t = three ();
  layout_tree_stack (t, W (1), W (2));
  assert_dump (t, "(H (S 2 [1]) 3)");
  g_assert_true (layout_tree_move (t, W (1), LAYOUT_DIR_RIGHT)); /* neighbour 3 is plain */
  assert_dump (t, "(H 2 1 3)");
  layout_tree_free (t);

  /* Between two stacks: change stacks. */
  t = new_tree (900, 600, 0, 0);
  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (3), W (2), LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (4), W (3), LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_stack (t, W (2), W (1));
  layout_tree_stack (t, W (4), W (3));
  assert_dump (t, "(H (S 1 [2]) (S 3 [4]))");
  g_assert_true (layout_tree_move (t, W (2), LAYOUT_DIR_RIGHT));
  assert_dump (t, "(H 1 (S 3 4 [2]))");
  g_assert_false (layout_tree_move (t, W (2), LAYOUT_DIR_RIGHT));
  layout_tree_free (t);
}

static void
test_stack_unstack_swap (void)
{
  LayoutTree *t = three ();

  layout_tree_stack (t, W (3), W (2));
  g_assert_true (layout_tree_unstack (t, W (3), LAYOUT_ORIENT_HORIZONTAL));
  assert_dump (t, "(H 1 2 3)");
  g_assert_false (layout_tree_unstack (t, W (3), LAYOUT_ORIENT_HORIZONTAL));

  /* Swap within and across stacks keeps both stacks intact. */
  layout_tree_stack (t, W (3), W (2));
  layout_tree_stack (t, W (1), W (2));
  assert_dump (t, "(S 2 3 [1])");
  g_assert_true (layout_tree_swap (t, W (2), W (1)));
  assert_dump (t, "(S [1] 3 2)");
  layout_tree_free (t);

  t = new_tree (900, 600, 0, 0);
  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (3), W (2), LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_stack (t, W (3), W (2));
  g_assert_true (layout_tree_swap (t, W (1), W (3)));
  assert_dump (t, "(H 3 (S 2 [1]))");
  layout_tree_free (t);
}

/* Randomized: tiles never overlap, every window is in exactly one tile, a
 * stack always has >= 2 members and exactly one active tab. */
static void
test_stack_random (void)
{
  LayoutRect area = { 0, 0, 1920, 1080 };
  LayoutTree *t = layout_tree_new ();
  GList *present = NULL;
  int next = 1, step;

  layout_tree_set_geometry (t, &area, 0, 0);
  layout_tree_set_min_size (t, 40);

  for (step = 0; step < 4000; step++)
    {
      guint n = g_list_length (present);
      int op = g_test_rand_int_range (0, 12);
      gpointer w = n ? g_list_nth_data (present, g_test_rand_int_range (0, n)) : NULL;
      gpointer o = n ? g_list_nth_data (present, g_test_rand_int_range (0, n)) : NULL;

      if (op < 3 || n == 0)
        {
          if (n < 12 && layout_tree_insert (t, W (next), w,
                                            g_test_rand_int_range (0, 2)))
            present = g_list_append (present, W (next++));
        }
      else if (op < 5)
        {
          layout_tree_remove (t, w);
          present = g_list_remove (present, w);
        }
      else if (op == 5)
        layout_tree_stack (t, w, o);
      else if (op == 6)
        layout_tree_unstack (t, w, g_test_rand_int_range (0, 2));
      else if (op == 7)
        layout_tree_toggle_stack (t, w);
      else if (op == 8)
        layout_tree_stack_cycle (t, w, g_test_rand_int_range (-1, 2));
      else if (op == 9)
        layout_tree_move (t, w, g_test_rand_int_range (0, 4));
      else if (op == 10)
        layout_tree_swap (t, w, o);
      else
        layout_tree_move_tab (t, w, g_test_rand_int_range (-1, 2));

      {
        GArray *out = g_array_new (FALSE, FALSE, sizeof (LayoutLeafRect));
        guint i, j, visible = 0;

        layout_tree_arrange (t, out);
        g_assert_cmpuint (out->len, ==, g_list_length (present));
        g_assert_cmpuint (layout_tree_get_n_windows (t), ==, g_list_length (present));

        for (i = 0; i < out->len; i++)
          {
            LayoutLeafRect *a = &g_array_index (out, LayoutLeafRect, i);
            GList *st = layout_tree_get_stack (t, a->window);

            g_assert_true (layout_tree_contains (t, a->window));
            g_assert_cmpint (a->hidden, ==, layout_tree_is_hidden (t, a->window));
            g_assert_true (st == NULL || g_list_length (st) >= 2);
            g_list_free (st);
            if (a->hidden)
              continue;
            visible++;

            for (j = i + 1; j < out->len; j++)
              {
                LayoutLeafRect *b = &g_array_index (out, LayoutLeafRect, j);

                if (b->hidden)
                  continue;
                g_assert_false (a->rect.x < b->rect.x + b->rect.width &&
                                b->rect.x < a->rect.x + a->rect.width &&
                                a->rect.y < b->rect.y + b->rect.height &&
                                b->rect.y < a->rect.y + a->rect.height);
              }
          }

        /* Exactly one active tab per tile: the shown tiles tile the area. */
        {
          long total = 0;

          for (i = 0; i < out->len; i++)
            {
              LayoutLeafRect *a = &g_array_index (out, LayoutLeafRect, i);

              if (!a->hidden)
                total += (long) a->rect.width * a->rect.height;
            }
          if (visible)
            g_assert_cmpint (total, ==, (long) area.width * area.height);
        }
        g_array_free (out, TRUE);
      }
    }

  g_list_free (present);
  layout_tree_free (t);
}

/* --- scrolling --------------------------------------------------------- */

static LayoutTree *
four_columns (void)
{
  LayoutTree *t = new_tree (1280, 720, 8, 8);
  int i;

  layout_tree_set_scrolling (t, TRUE, 0.5);
  for (i = 1; i <= 4; i++)
    layout_tree_insert_column (t, W (i), i > 1 ? W (i - 1) : NULL);
  return t;
}

static void
test_scroll_offset_pure (void)
{
  /* strip 2536, view 1264: keep when visible, align edges, centre, clamp */
  g_assert_cmpint (layout_scroll_offset (0, 628, 1264, 0, FALSE), ==, 0);
  g_assert_cmpint (layout_scroll_offset (636, 628, 1264, 0, FALSE), ==, 0);
  g_assert_cmpint (layout_scroll_offset (1272, 628, 1264, 0, FALSE), ==, 636);
  g_assert_cmpint (layout_scroll_offset (0, 628, 1264, 900, FALSE), ==, 0);
  g_assert_cmpint (layout_scroll_offset (1908, 628, 1264, 0, FALSE), ==, 1272);
  g_assert_cmpint (layout_scroll_offset (636, 628, 1264, 0, TRUE), ==, 318);
  /* centring is not limited to the strip's ends */
  g_assert_cmpint (layout_scroll_offset (0, 628, 1264, 0, TRUE), ==, -318);
  /* in view, nothing moves, even with the view left of the strip */
  g_assert_cmpint (layout_scroll_offset (0, 600, 1264, -50, FALSE), ==, -50);
}

static void
test_scroll_arrange (void)
{
  LayoutTree *t = four_columns ();
  g_autoptr (GArray) out = g_array_new (FALSE, FALSE, sizeof (LayoutLeafRect));
  LayoutLeafRect *l;

  assert_dump (t, "(H 1 2 3 4)");
  assert_rect (t, 1, 8, 8, 628, 704);
  assert_rect (t, 2, 644, 8, 628, 704);
  assert_rect (t, 3, 1280, 8, 628, 704);

  layout_tree_arrange (t, out);
  l = (LayoutLeafRect *) out->data;
  g_assert_false (l[0].offscreen);
  g_assert_false (l[1].offscreen);
  g_assert_true (l[2].offscreen);
  g_assert_true (l[3].offscreen);
  g_assert_false (layout_tree_is_offscreen (t, W (2)));
  g_assert_true (layout_tree_is_offscreen (t, W (3)));

  /* Pan to 3: columns 2 and 3 are in view. */
  g_assert_true (layout_tree_scroll_to (t, W (3), FALSE));
  assert_rect (t, 2, 8, 8, 628, 704);
  assert_rect (t, 3, 644, 8, 628, 704);
  g_assert_true (layout_tree_is_offscreen (t, W (1)));
  g_assert_false (layout_tree_is_offscreen (t, W (3)));
  g_assert_true (layout_tree_is_offscreen (t, W (4)));
  /* Already in view: no change. */
  g_assert_false (layout_tree_scroll_to (t, W (2), FALSE));

  /* Pan to the end, then back. */
  layout_tree_scroll_to (t, W (4), FALSE);
  assert_rect (t, 4, 644, 8, 628, 704);
  layout_tree_scroll_to (t, W (1), FALSE);
  assert_rect (t, 1, 8, 8, 628, 704);

  /* Tiling again ignores the strip. */
  layout_tree_set_scrolling (t, FALSE, 0.5);
  assert_rect (t, 4, 962, 8, 310, 704);
  layout_tree_free (t);
}

static void
test_scroll_columns (void)
{
  LayoutTree *t = four_columns ();
  int n;

  g_assert_cmpint (layout_tree_get_column (t, W (3), &n), ==, 2);
  g_assert_cmpint (n, ==, 4);

  /* New column goes after the column of near. */
  layout_tree_insert_column (t, W (5), W (2));
  assert_dump (t, "(H 1 2 5 3 4)");

  /* Width of one column only. */
  g_assert_true (layout_tree_set_column_width (t, W (1), 1.0));
  assert_rect (t, 1, 8, 8, 1264, 704);
  assert_rect (t, 2, 1280, 8, 628, 704);
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (2)), ==, 0.5);
  layout_tree_free (t);

  /* One column only: root is the window itself. */
  t = new_tree (1280, 720, 8, 8);
  layout_tree_set_scrolling (t, TRUE, 0.5);
  layout_tree_insert_column (t, W (1), NULL);
  assert_dump (t, "1");
  assert_rect (t, 1, 8, 8, 628, 704);
  layout_tree_insert_column (t, W (2), W (1));
  assert_dump (t, "(H 1 2)");
  layout_tree_remove (t, W (2));
  assert_dump (t, "1");
  layout_tree_free (t);
}

static void
test_scroll_consume_expel (void)
{
  LayoutTree *t = four_columns ();

  /* 2 pulls 3 into its column. */
  g_assert_true (layout_tree_consume (t, W (2)));
  assert_dump (t, "(H 1 (V 2 3) 4)");
  assert_rect (t, 2, 644, 8, 628, 348);
  assert_rect (t, 3, 644, 364, 628, 348);

  /* Expelling 2 makes it a column of its own after the old one. */
  g_assert_true (layout_tree_expel (t, W (2)));
  assert_dump (t, "(H 1 3 2 4)");
  /* A lone window has nothing to expel; the last column nothing to consume. */
  g_assert_false (layout_tree_expel (t, W (1)));
  g_assert_false (layout_tree_consume (t, W (4)));
  layout_tree_free (t);
}

static void
test_scroll_random (void)
{
  GRand *rnd = g_rand_new_with_seed (7);
  int iter;

  for (iter = 0; iter < 300; iter++)
    {
      LayoutTree *t = new_tree (1280, 720, 8, 8);
      int next = 1, i;

      layout_tree_set_scrolling (t, TRUE, 0.5);
      for (i = 0; i < 60; i++)
        {
          int n = (int) layout_tree_get_n_windows (t);
          int op = g_rand_int_range (rnd, 0, 7);
          gpointer w = W (g_rand_int_range (rnd, 1, next + 1));

          if (op < 2 || n == 0)
            layout_tree_insert_column (t, W (next++), n ? w : NULL);
          else if (op == 2 && layout_tree_contains (t, w))
            layout_tree_remove (t, w);
          else if (op == 3 && layout_tree_contains (t, w))
            layout_tree_consume (t, w);
          else if (op == 4 && layout_tree_contains (t, w))
            layout_tree_expel (t, w);
          else if (op == 5 && layout_tree_contains (t, w))
            layout_tree_scroll_to (t, w, g_rand_boolean (rnd));
          else if (op == 6 && layout_tree_contains (t, w))
            layout_tree_set_column_width (t, w, 0.2 + g_rand_double (rnd) * 0.8);

          /* Every visible-flagged column lies inside the view; the focused
           * (scrolled-to) one always does. */
          {
            g_autoptr (GArray) out = g_array_new (FALSE, FALSE, sizeof (LayoutLeafRect));
            guint k;

            layout_tree_arrange (t, out);
            g_assert_cmpuint (out->len, ==, layout_tree_get_n_windows (t));
            for (k = 0; k < out->len; k++)
              {
                LayoutLeafRect *l = &g_array_index (out, LayoutLeafRect, k);

                g_assert_cmpint (l->rect.width, >, 0);
                g_assert_cmpint (l->rect.height, >, 0);
                if (!l->offscreen)
                  {
                    g_assert_cmpint (l->rect.x, >=, 8);
                    g_assert_cmpint (l->rect.x + l->rect.width, <=, 1272);
                  }
              }
          }
        }
      layout_tree_free (t);
    }
  g_rand_free (rnd);
}

/* --- more scrolling tests ---------------------------------------------- */

static void
test_scroll_offset_edges (void)
{
  g_assert_cmpint (layout_scroll_offset (0, 100, 1000, 500, TRUE), ==, -450);
  g_assert_cmpint (layout_scroll_offset (1900, 100, 1000, 0, TRUE), ==, 1450);
  /* left of the view: align the left edge; right of it: the right edge */
  g_assert_cmpint (layout_scroll_offset (200, 100, 1000, 600, FALSE), ==, 200);
  g_assert_cmpint (layout_scroll_offset (1500, 100, 1000, 100, FALSE), ==, 600);
  /* partly visible counts as not visible */
  g_assert_cmpint (layout_scroll_offset (1050, 100, 1000, 100, FALSE), ==, 150);
  g_assert_cmpint (layout_scroll_offset (150, 100, 1000, 200, FALSE), ==, 150);
  /* as wide as the view or wider: always left-aligned, even when centring */
  g_assert_cmpint (layout_scroll_offset (100, 1500, 1000, 0, FALSE), ==, 100);
  g_assert_cmpint (layout_scroll_offset (100, 1500, 1000, 700, TRUE), ==, 100);
  g_assert_cmpint (layout_scroll_offset (300, 1000, 1000, 0, FALSE), ==, 300);
}

/* The focused window does not move on screen when things change to its left. */
static void
test_scroll_view_stability (void)
{
  LayoutTree *t = four_columns ();

  layout_tree_scroll_to (t, W (3), FALSE);
  assert_rect (t, 3, 644, 8, 628, 704);

  /* closing a column on the left, even past the strip's start */
  layout_tree_remove (t, W (1));
  assert_rect (t, 3, 644, 8, 628, 704);
  layout_tree_remove (t, W (2));
  assert_rect (t, 3, 644, 8, 628, 704);
  /* opening one on the left */
  layout_tree_insert_column (t, W (5), W (3));
  layout_tree_move_column (t, W (5), -1);
  assert_dump (t, "(H 5 3 4)");
  layout_tree_free (t);

  /* resizing a column on the left */
  t = four_columns ();
  layout_tree_scroll_to (t, W (3), FALSE);
  layout_tree_set_column_width (t, W (1), 1.0);
  assert_rect (t, 3, 644, 8, 628, 704);
  layout_tree_resize (t, W (2), LAYOUT_DIR_RIGHT, -200);
  assert_rect (t, 3, 644, 8, 628, 704);
  /* a column opened on the right changes nothing either */
  layout_tree_insert_column (t, W (5), W (3));
  assert_rect (t, 3, 644, 8, 628, 704);
  layout_tree_free (t);

  /* closing the anchor: the next column takes its place */
  t = four_columns ();
  layout_tree_scroll_to (t, W (2), FALSE);
  layout_tree_scroll_to (t, W (3), FALSE);
  layout_tree_remove (t, W (3));
  assert_rect (t, 4, 644, 8, 628, 704);
  assert_rect (t, 2, 8, 8, 628, 704);
  /* closing the last one: the view comes back to what is left */
  layout_tree_remove (t, W (4));
  g_assert_false (layout_tree_is_offscreen (t, W (2)));
  layout_tree_free (t);

  /* a window leaving the anchor's column keeps the column in place */
  t = four_columns ();
  layout_tree_scroll_to (t, W (3), FALSE);
  layout_tree_consume (t, W (3));
  assert_rect (t, 3, 644, 8, 628, 348);
  layout_tree_remove (t, W (3));
  assert_rect (t, 4, 644, 8, 628, 704);
  layout_tree_free (t);

  /* moving the focused column moves it on screen, not the others */
  t = four_columns ();
  layout_tree_scroll_to (t, W (2), FALSE);
  layout_tree_move_column (t, W (2), -1);
  assert_dump (t, "(H 2 1 3 4)");
  assert_rect (t, 2, 8, 8, 628, 704);
  assert_rect (t, 1, 644, 8, 628, 704);
  layout_tree_free (t);
}

static void
test_scroll_to_variants (void)
{
  LayoutTree *t = four_columns ();

  /* unknown window / not scrolling */
  g_assert_false (layout_tree_scroll_to (t, W (99), FALSE));
  g_assert_false (layout_tree_scroll_to (t, W (99), TRUE));

  /* centre pans even when already in view */
  g_assert_true (layout_tree_scroll_to (t, W (2), TRUE));
  /* strip 4*628+3*8 = 2536; col 2 x=636 w=628 -> offset 318 */
  assert_rect (t, 2, 8 + 636 - 318 - 0, 8, 628, 704);
  g_assert_false (layout_tree_scroll_to (t, W (2), TRUE));

  /* the ends of the strip are centred too */
  layout_tree_scroll_to (t, W (4), TRUE);
  assert_rect (t, 4, 326, 8, 628, 704);
  layout_tree_scroll_to (t, W (1), TRUE);
  assert_rect (t, 1, 326, 8, 628, 704);
  layout_tree_free (t);

  /* a window inside a V column scrolls its whole column into view */
  t = four_columns ();
  layout_tree_consume (t, W (3));      /* (H 1 2 (V 3 4)) */
  assert_dump (t, "(H 1 2 (V 3 4))");
  g_assert_true (layout_tree_scroll_to (t, W (4), FALSE));
  assert_rect (t, 3, 644, 8, 628, 348);
  assert_rect (t, 4, 644, 364, 628, 348);
  g_assert_false (layout_tree_is_offscreen (t, W (3)));
  g_assert_false (layout_tree_is_offscreen (t, W (4)));
  g_assert_true (layout_tree_is_offscreen (t, W (1)));
  layout_tree_free (t);

  /* not scrolling: scroll_to refuses */
  t = new_tree (1280, 720, 8, 8);
  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  g_assert_false (layout_tree_scroll_to (t, W (2), FALSE));
  g_assert_false (layout_tree_is_offscreen (t, W (2)));
  layout_tree_free (t);
}

static void
test_scroll_column_widths (void)
{
  LayoutTree *t = new_tree (1280, 720, 8, 8);
  int i;

  /* 2 columns of 1/2 tile the view exactly */
  layout_tree_set_scrolling (t, TRUE, 0.5);
  layout_tree_insert_column (t, W (1), NULL);
  layout_tree_insert_column (t, W (2), W (1));
  assert_rect (t, 1, 8, 8, 628, 704);
  assert_rect (t, 2, 644, 8, 628, 704);
  g_assert_cmpint (644 + 628, ==, 1272);

  /* 3 columns of 1/3 tile (rounding keeps the last edge at 1272, +-1) */
  layout_tree_set_scrolling (t, TRUE, 1.0 / 3.0);
  layout_tree_insert_column (t, W (3), W (2));
  for (i = 1; i <= 3; i++)
    {
      LayoutRect r;

      g_assert_true (layout_tree_get_rect (t, W (i), &r));
      g_assert_cmpint (r.width, ==, 416);
      g_assert_cmpint (r.x, ==, 8 + (i - 1) * 424);
    }

  /* a full-width column */
  layout_tree_set_scrolling (t, TRUE, 1.0);
  assert_rect (t, 1, 8, 8, 1264, 704);
  layout_tree_free (t);

  /* clamping and unknown */
  t = four_columns ();
  g_assert_true (layout_tree_set_column_width (t, W (1), 0.01));
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (1)), ==, 0.1);
  g_assert_true (layout_tree_set_column_width (t, W (1), 7.0));
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (1)), ==, 1.0);
  g_assert_false (layout_tree_set_column_width (t, W (99), 0.5));
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (99)), ==, 0.0);

  /* default_frac applies to unset columns only */
  layout_tree_set_column_width (t, W (2), 0.25);
  layout_tree_set_scrolling (t, TRUE, 1.0);
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (1)), ==, 1.0);
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (3)), ==, 1.0);
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (2)), ==, 0.25);

  /* width of a window in a V column is the column's */
  layout_tree_set_scrolling (t, TRUE, 0.5);
  layout_tree_consume (t, W (3));
  assert_dump (t, "(H 1 2 (V 3 4))");
  layout_tree_set_column_width (t, W (4), 0.75);
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (3)), ==, 0.75);
  layout_tree_free (t);

  /* not scrolling */
  t = new_tree (1280, 720, 8, 8);
  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  g_assert_false (layout_tree_set_column_width (t, W (1), 0.5));
  layout_tree_free (t);
}

static void
test_scroll_geometry (void)
{
  LayoutTree *t = four_columns ();
  LayoutRect small = { 0, 0, 800, 600 };
  LayoutRect area = { 0, 0, 1280, 720 };

  /* remove the focused last column: the view stays, the previous column is
   * already in it */
  layout_tree_scroll_to (t, W (4), FALSE);
  assert_rect (t, 4, 644, 8, 628, 704);
  layout_tree_remove (t, W (4));
  assert_dump (t, "(H 1 2 3)");
  assert_rect (t, 3, 8, 8, 628, 704);
  g_assert_true (layout_tree_is_offscreen (t, W (2)));
  layout_tree_scroll_to (t, W (2), FALSE);
  assert_rect (t, 2, 8, 8, 628, 704);
  assert_rect (t, 3, 644, 8, 628, 704);

  /* the area shrinks: widths follow it and the anchor stays in view */
  layout_tree_set_geometry (t, &small, 8, 8);
  assert_rect (t, 2, 8, 8, 388, 584);
  assert_rect (t, 3, 404, 8, 388, 584);
  layout_tree_scroll_to (t, W (3), FALSE);
  layout_tree_set_geometry (t, &area, 8, 8);
  g_assert_false (layout_tree_is_offscreen (t, W (3)));
  layout_tree_free (t);

  /* no gaps at all */
  t = new_tree (1200, 600, 0, 0);
  layout_tree_set_scrolling (t, TRUE, 0.5);
  layout_tree_insert_column (t, W (1), NULL);
  layout_tree_insert_column (t, W (2), W (1));
  layout_tree_insert_column (t, W (3), W (2));
  assert_rect (t, 1, 0, 0, 600, 600);
  assert_rect (t, 2, 600, 0, 600, 600);
  assert_rect (t, 3, 1200, 0, 600, 600);
  layout_tree_scroll_to (t, W (3), FALSE);
  assert_rect (t, 2, 0, 0, 600, 600);
  assert_rect (t, 3, 600, 0, 600, 600);
  layout_tree_free (t);

  /* an area that does not start at the origin */
  t = new_tree (1280, 720, 8, 8);
  {
    LayoutRect off = { 100, 50, 1000, 500 };

    layout_tree_set_geometry (t, &off, 0, 0);
  }
  layout_tree_set_scrolling (t, TRUE, 0.5);
  layout_tree_insert_column (t, W (1), NULL);
  layout_tree_insert_column (t, W (2), W (1));
  layout_tree_insert_column (t, W (3), W (2));
  assert_rect (t, 1, 100, 50, 500, 500);
  assert_rect (t, 3, 1100, 50, 500, 500);
  layout_tree_scroll_to (t, W (3), FALSE);
  assert_rect (t, 3, 600, 50, 500, 500);
  layout_tree_free (t);
}

static void
test_scroll_insert_column (void)
{
  LayoutTree *t = new_tree (1280, 720, 8, 8);

  /* empty tree: the window becomes the root */
  layout_tree_set_scrolling (t, TRUE, 0.5);
  g_assert_true (layout_tree_insert_column (t, W (1), W (42)));
  assert_dump (t, "1");
  /* duplicates are refused */
  g_assert_false (layout_tree_insert_column (t, W (1), NULL));
  g_assert_cmpuint (layout_tree_get_n_windows (t), ==, 1);

  /* unknown or NULL near: at the end */
  layout_tree_insert_column (t, W (2), W (99));
  layout_tree_insert_column (t, W (3), NULL);
  assert_dump (t, "(H 1 2 3)");

  /* near inside a V column: after that column */
  layout_tree_consume (t, W (1));
  assert_dump (t, "(H (V 1 2) 3)");
  layout_tree_insert_column (t, W (4), W (2));
  assert_dump (t, "(H (V 1 2) 4 3)");

  /* near is the last column */
  layout_tree_insert_column (t, W (5), W (3));
  assert_dump (t, "(H (V 1 2) 4 3 5)");

  /* a single V column wrapped by a new H root */
  layout_tree_free (t);
  t = new_tree (1280, 720, 8, 8);
  layout_tree_set_scrolling (t, TRUE, 0.5);
  layout_tree_insert_column (t, W (1), NULL);
  layout_tree_insert_column (t, W (2), W (1));
  layout_tree_consume (t, W (1));
  assert_dump (t, "(V 1 2)");
  layout_tree_insert_column (t, W (3), W (1));
  assert_dump (t, "(H (V 1 2) 3)");
  assert_rect (t, 1, 8, 8, 628, 348);
  assert_rect (t, 3, 644, 8, 628, 704);

  /* back to tiling: valid weights, everything inside the area */
  layout_tree_set_scrolling (t, FALSE, 0.5);
  {
    GList *l, *ws = layout_tree_get_windows (t);

    for (l = ws; l; l = l->next)
      {
        LayoutRect r;

        g_assert_true (layout_tree_get_rect (t, l->data, &r));
        g_assert_cmpint (r.width, >, 0);
        g_assert_cmpint (r.x + r.width, <=, 1272);
      }
    g_list_free (ws);
  }
  layout_tree_free (t);
}

static void
test_scroll_consume_variants (void)
{
  LayoutTree *t;
  int n;

  /* consume into a column that already has several windows */
  t = four_columns ();
  layout_tree_consume (t, W (1));
  g_assert_true (layout_tree_consume (t, W (2)));
  assert_dump (t, "(H (V 1 2 3) 4)");
  assert_rect (t, 4, 644, 8, 628, 704);
  layout_tree_get_column (t, W (3), &n);
  g_assert_cmpint (n, ==, 2);

  /* pulling from a V column takes only its first window */
  layout_tree_free (t);
  t = four_columns ();
  layout_tree_consume (t, W (3));          /* (H 1 2 (V 3 4)) */
  g_assert_true (layout_tree_consume (t, W (2)));
  assert_dump (t, "(H 1 (V 2 3) 4)");

  /* expel round trip */
  g_assert_true (layout_tree_expel (t, W (3)));
  assert_dump (t, "(H 1 2 3 4)");
  layout_tree_free (t);

  /* consume then expel returns the original shape */
  t = four_columns ();
  layout_tree_consume (t, W (2));
  layout_tree_expel (t, W (3));
  assert_dump (t, "(H 1 2 3 4)");
  layout_tree_free (t);

  /* expel from a column of 3: the expelled window becomes the next column */
  t = four_columns ();
  layout_tree_consume (t, W (1));
  layout_tree_consume (t, W (2));
  assert_dump (t, "(H (V 1 2 3) 4)");
  g_assert_true (layout_tree_expel (t, W (1)));
  assert_dump (t, "(H (V 2 3) 1 4)");
  g_assert_true (layout_tree_expel (t, W (3)));
  assert_dump (t, "(H 2 3 1 4)");
  layout_tree_free (t);

  /* consuming from a stack pulls its active tab only; the rest stays */
  t = four_columns ();
  layout_tree_stack (t, W (3), W (4));
  assert_dump (t, "(H 1 2 (S 4 [3]))");
  g_assert_true (layout_tree_consume (t, W (2)));
  assert_dump (t, "(H 1 (V 2 3) 4)");
  g_assert_cmpuint (layout_tree_get_n_windows (t), ==, 4);
  g_assert_cmpint (layout_tree_get_column (t, W (4), &n), ==, 2);
  g_assert_cmpint (n, ==, 3);
  layout_tree_free (t);

  /* unknown window, tiling mode */
  t = four_columns ();
  g_assert_false (layout_tree_consume (t, W (99)));
  g_assert_false (layout_tree_expel (t, W (99)));
  layout_tree_set_scrolling (t, FALSE, 0.5);
  g_assert_false (layout_tree_consume (t, W (1)));
  g_assert_false (layout_tree_expel (t, W (1)));
  layout_tree_free (t);

  /* too short to hold another window: nothing is lost, column restored */
  t = new_tree (1280, 40, 8, 8);
  layout_tree_set_min_size (t, 20);
  layout_tree_set_scrolling (t, TRUE, 0.5);
  layout_tree_insert_column (t, W (1), NULL);
  layout_tree_insert_column (t, W (2), W (1));
  layout_tree_insert_column (t, W (3), W (2));
  g_assert_false (layout_tree_consume (t, W (1)));
  g_assert_cmpuint (layout_tree_get_n_windows (t), ==, 3);
  g_assert_true (layout_tree_contains (t, W (2)));
  layout_tree_get_column (t, W (2), &n);
  g_assert_cmpint (n, ==, 3);
  layout_tree_free (t);
}

static void
test_scroll_move_column (void)
{
  LayoutTree *t = four_columns ();
  int n;

  g_assert_true (layout_tree_move_column (t, W (2), 1));
  assert_dump (t, "(H 1 3 2 4)");
  g_assert_true (layout_tree_move_column (t, W (2), -1));
  assert_dump (t, "(H 1 2 3 4)");

  /* ends */
  g_assert_false (layout_tree_move_column (t, W (1), -1));
  g_assert_false (layout_tree_move_column (t, W (4), 1));
  assert_dump (t, "(H 1 2 3 4)");

  /* the column keeps its width and moves whole */
  layout_tree_consume (t, W (1));          /* (H (V 1 2) 3 4) */
  layout_tree_set_column_width (t, W (1), 1.0);
  g_assert_true (layout_tree_move_column (t, W (2), 1));
  assert_dump (t, "(H 3 (V 1 2) 4)");
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (1)), ==, 1.0);
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (3)), ==, 0.5);
  g_assert_cmpint (layout_tree_get_column (t, W (2), &n), ==, 1);

  /* unknown / one column / tiling */
  g_assert_false (layout_tree_move_column (t, W (99), 1));
  layout_tree_set_scrolling (t, FALSE, 0.5);
  g_assert_false (layout_tree_move_column (t, W (3), 1));
  layout_tree_free (t);

  t = new_tree (1280, 720, 8, 8);
  layout_tree_set_scrolling (t, TRUE, 0.5);
  layout_tree_insert_column (t, W (1), NULL);
  g_assert_false (layout_tree_move_column (t, W (1), 1));
  g_assert_cmpint (layout_tree_get_column (t, W (1), &n), ==, 0);
  g_assert_cmpint (n, ==, 1);
  g_assert_cmpint (layout_tree_get_column (t, W (9), &n), ==, -1);
  layout_tree_free (t);
}

static void
test_scroll_resize (void)
{
  LayoutTree *t = four_columns ();

  /* growing the right edge of column 1 by 127px: frac += 127/1272 ~ 0.1 */
  g_assert_true (layout_tree_resize (t, W (1), LAYOUT_DIR_RIGHT, 127));
  g_assert_cmpfloat_with_epsilon (layout_tree_get_column_width (t, W (1)),
                                  0.6, 0.001);
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (2)), ==, 0.5);
  g_assert_true (layout_tree_resize (t, W (1), LAYOUT_DIR_RIGHT, -127));
  g_assert_cmpfloat_with_epsilon (layout_tree_get_column_width (t, W (1)),
                                  0.5, 0.001);

  /* negative px shrinks, and clamps at 0.1 */
  g_assert_true (layout_tree_resize (t, W (2), LAYOUT_DIR_RIGHT, -100000));
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (2)), ==, 0.1);
  g_assert_false (layout_tree_resize (t, W (2), LAYOUT_DIR_RIGHT, -40));
  /* and at 1.0 */
  g_assert_true (layout_tree_resize (t, W (3), LAYOUT_DIR_RIGHT, 100000));
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (3)), ==, 1.0);
  g_assert_false (layout_tree_resize (t, W (3), LAYOUT_DIR_RIGHT, 40));

  /* zero and unknown */
  g_assert_false (layout_tree_resize (t, W (1), LAYOUT_DIR_RIGHT, 0));
  g_assert_false (layout_tree_resize (t, W (99), LAYOUT_DIR_RIGHT, 10));
  layout_tree_free (t);

  /* up/down use the vertical weights inside a column */
  t = four_columns ();
  layout_tree_consume (t, W (1));
  assert_dump (t, "(H (V 1 2) 3 4)");
  g_assert_true (layout_tree_resize (t, W (1), LAYOUT_DIR_DOWN, 40));
  assert_rect (t, 1, 8, 8, 628, 348 + 40);
  assert_rect (t, 2, 8 + 0 + 0, 8 + 348 + 40 + 8, 628, 348 - 40);
  /* and no column was resized */
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (1)), ==, 0.5);
  /* no neighbour above the first window */
  g_assert_false (layout_tree_resize (t, W (1), LAYOUT_DIR_UP, 40));
  layout_tree_free (t);

  /* resizing keeps the column in the strip: strip grows, offscreen follows */
  t = four_columns ();
  layout_tree_resize (t, W (1), LAYOUT_DIR_RIGHT, 636);   /* 1.0 */
  assert_rect (t, 1, 8, 8, 1264, 704);
  g_assert_true (layout_tree_is_offscreen (t, W (2)));
  layout_tree_free (t);
}

static void
test_scroll_interactions (void)
{
  LayoutTree *t;

  /* focus movement walks across columns and within them */
  t = four_columns ();
  layout_tree_consume (t, W (2));          /* (H 1 (V 2 3) 4) */
  g_assert_true (layout_tree_neighbor (t, W (1), LAYOUT_DIR_RIGHT) == W (2)
                 || layout_tree_neighbor (t, W (1), LAYOUT_DIR_RIGHT) == W (3));
  g_assert_true (layout_tree_neighbor (t, W (2), LAYOUT_DIR_DOWN) == W (3));
  g_assert_true (layout_tree_neighbor (t, W (3), LAYOUT_DIR_RIGHT) == W (4));
  g_assert_true (layout_tree_neighbor (t, W (4), LAYOUT_DIR_LEFT) == W (3)
                 || layout_tree_neighbor (t, W (4), LAYOUT_DIR_LEFT) == W (2));
  g_assert_null (layout_tree_neighbor (t, W (1), LAYOUT_DIR_LEFT));
  g_assert_null (layout_tree_neighbor (t, W (4), LAYOUT_DIR_RIGHT));
  g_assert_null (layout_tree_neighbor (t, W (1), LAYOUT_DIR_UP));

  /* a neighbour that is off-screen is still found */
  g_assert_true (layout_tree_is_offscreen (t, W (4)));
  g_assert_true (layout_tree_neighbor (t, W (3), LAYOUT_DIR_RIGHT) == W (4));
  layout_tree_free (t);

  /* swapping two columns' windows keeps the strip valid */
  t = four_columns ();
  g_assert_true (layout_tree_swap (t, W (1), W (4)));
  assert_dump (t, "(H 4 2 3 1)");
  layout_tree_free (t);

  /* a stack is one tile in a column and one column wide */
  t = four_columns ();
  layout_tree_stack (t, W (2), W (3));
  assert_dump (t, "(H 1 (S 3 [2]) 4)");
  assert_rect (t, 2, 644, 8, 628, 704);
  assert_rect (t, 3, 644, 8, 628, 704);
  g_assert_true (layout_tree_scroll_to (t, W (4), FALSE));
  g_assert_false (layout_tree_is_offscreen (t, W (2)));
  g_assert_true (layout_tree_is_offscreen (t, W (1)));
  /* removing the stack's windows one by one */
  layout_tree_remove (t, W (2));
  assert_dump (t, "(H 1 3 4)");
  layout_tree_free (t);

  /* a stack inside a V column */
  t = four_columns ();
  layout_tree_consume (t, W (1));
  layout_tree_stack (t, W (1), W (2));
  assert_dump (t, "(H (S 2 [1]) 3 4)");
  layout_tree_free (t);

  /* flipping a V column to H merges it into the root: more columns */
  t = four_columns ();
  layout_tree_consume (t, W (2));
  assert_dump (t, "(H 1 (V 2 3) 4)");
  layout_tree_toggle_orientation (t, W (2));
  assert_dump (t, "(H 1 2 3 4)");
  {
    int n;

    layout_tree_get_column (t, W (3), &n);
    g_assert_cmpint (n, ==, 4);
  }
  layout_tree_free (t);

  /* removing a column's only windows */
  t = four_columns ();
  layout_tree_remove (t, W (1));
  layout_tree_remove (t, W (2));
  layout_tree_remove (t, W (3));
  assert_dump (t, "4");
  assert_rect (t, 4, 8, 8, 628, 704);
  layout_tree_remove (t, W (4));
  g_assert_cmpuint (layout_tree_get_n_windows (t), ==, 0);
  layout_tree_free (t);
}

static const char *
dump_owned (LayoutTree *t)
{
  static char *d;

  g_free (d);
  d = layout_tree_dump (t, name_of);
  return d;
}

/* Regressions: behaviour the API documents (and niri has). */

static void
test_scroll_resize_left_sign (void)
{
  LayoutTree *t = four_columns ();
  double before = layout_tree_get_column_width (t, W (2));

  /* "Moves the edge in @dir outwards by @pixels": +px on Left grows. */
  layout_tree_resize (t, W (2), LAYOUT_DIR_LEFT, 127);
  g_assert_true (layout_tree_get_column_width (t, W (2)) > before);
  layout_tree_resize (t, W (2), LAYOUT_DIR_LEFT, -127);
  g_assert_cmpfloat_with_epsilon (layout_tree_get_column_width (t, W (2)),
                                  before, 0.001);
  layout_tree_free (t);
}

static void
test_scroll_column_keeps_width (void)
{
  LayoutTree *t = four_columns ();

  layout_tree_set_column_width (t, W (1), 1.0);
  layout_tree_consume (t, W (1));
  assert_dump (t, "(H (V 1 2) 3 4)");
  g_assert_true (layout_tree_get_column_width (t, W (1)) == 1.0);
  layout_tree_expel (t, W (2));
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (1)), ==, 1.0);
  layout_tree_free (t);

  t = four_columns ();
  layout_tree_consume (t, W (2));
  layout_tree_set_column_width (t, W (2), 0.25);
  layout_tree_expel (t, W (3));
  assert_dump (t, "(H 1 2 3 4)");
  g_assert_true (layout_tree_get_column_width (t, W (2)) == 0.25);
  layout_tree_free (t);
}

static void
test_scroll_consume_appends (void)
{
  LayoutTree *t = four_columns ();

  layout_tree_consume (t, W (1));
  layout_tree_consume (t, W (1));
  /* niri appends the pulled window at the bottom of the column. */
  g_assert_true (g_strcmp0 (dump_owned (t), "(H (V 1 2 3) 4)") == 0);
  layout_tree_free (t);
}

static void
check_scroll_invariants (LayoutTree *t, int gap, int outer, int w, int h)
{
  g_autoptr (GArray) out = g_array_new (FALSE, FALSE, sizeof (LayoutLeafRect));
  g_autoptr (GList) ws = layout_tree_get_windows (t);
  guint k;
  int view_l = outer, view_r = w - outer;

  layout_tree_arrange (t, out);
  g_assert_cmpuint (out->len, ==, layout_tree_get_n_windows (t));
  g_assert_cmpuint (out->len, ==, g_list_length (ws));

  for (k = 0; k < out->len; k++)
    {
      LayoutLeafRect *l = &g_array_index (out, LayoutLeafRect, k);
      gboolean outside = l->rect.x < view_l || l->rect.x + l->rect.width > view_r;
      int n_cols;
      guint j;

      g_assert_cmpint (l->rect.width, >, 0);
      g_assert_cmpint (l->rect.height, >, 0);
      g_assert_cmpint (l->rect.y, >=, outer);
      g_assert_cmpint (l->rect.y + l->rect.height, <=, h - outer);
      /* flag matches geometry, and the query agrees with the flag */
      /* The flag is per column: a tile inside the view is never flagged,
       * and the query agrees with the tile's own geometry. (A tile of a nested split can lie
       * inside the view while its column does not.) */
      if (outside)
        g_assert_true (l->offscreen);
      g_assert_true (layout_tree_is_offscreen (t, l->window) == outside);
      g_assert_cmpint (layout_tree_get_column (t, l->window, &n_cols), >=, 0);

      /* no two tiles overlap */
      for (j = k + 1; j < out->len; j++)
        {
          LayoutLeafRect *o = &g_array_index (out, LayoutLeafRect, j);
          gboolean disjoint = l->rect.x + l->rect.width <= o->rect.x
                              || o->rect.x + o->rect.width <= l->rect.x
                              || l->rect.y + l->rect.height <= o->rect.y
                              || o->rect.y + o->rect.height <= l->rect.y;

          /* stacked tabs share one tile */
          if (l->rect.x == o->rect.x && l->rect.y == o->rect.y
              && l->rect.width == o->rect.width && l->rect.height == o->rect.height)
            continue;
          g_assert_true (disjoint);
        }
    }
  (void) gap;
}

static void
test_scroll_random_invariants (void)
{
  GRand *rnd = g_rand_new_with_seed (11);
  int iter;

  for (iter = 0; iter < 400; iter++)
    {
      int gap = g_rand_int_range (rnd, 0, 3) * 4;
      int outer = g_rand_int_range (rnd, 0, 3) * 4;
      LayoutTree *t = new_tree (1280, 720, gap, outer);
      int next = 1, i;

      layout_tree_set_scrolling (t, TRUE, 0.25 + g_rand_double (rnd) * 0.75);
      for (i = 0; i < 80; i++)
        {
          int n = (int) layout_tree_get_n_windows (t);
          int op = g_rand_int_range (rnd, 0, 21);
          gpointer w = W (g_rand_int_range (rnd, 1, next + 1));
          gpointer v = W (g_rand_int_range (rnd, 1, next + 1));
          gboolean has = layout_tree_contains (t, w);

          if (op < 2 || n == 0)
            layout_tree_insert_column (t, W (next++), n ? w : NULL);
          else if (op == 2 && has)
            layout_tree_remove (t, w);
          else if (op == 3 && has)
            layout_tree_consume (t, w);
          else if (op == 4 && has)
            layout_tree_expel (t, w);
          else if (op == 5 && has)
            layout_tree_move_column (t, w, g_rand_boolean (rnd) ? 1 : -1);
          else if (op == 6 && has)
            layout_tree_scroll_to (t, w, g_rand_boolean (rnd));
          else if (op == 7 && has)
            layout_tree_set_column_width (t, w, g_rand_double (rnd) * 1.2);
          else if (op == 8 && has)
            layout_tree_resize (t, w, (LayoutDirection) g_rand_int_range (rnd, 0, 4),
                                g_rand_int_range (rnd, -200, 200));
          else if (op == 9 && has && layout_tree_contains (t, v) && w != v)
            layout_tree_stack (t, w, v);
          else if (op == 10 && has)
            layout_tree_toggle_orientation (t, w);
          else if (op == 11 && has && layout_tree_contains (t, v) && w != v)
            layout_tree_swap (t, w, v);
          else if (op == 12 && has)
            layout_tree_move (t, w, (LayoutDirection) g_rand_int_range (rnd, 0, 4));
          else if (op == 13 && has)
            layout_tree_consume_or_expel (t, w, g_rand_boolean (rnd) ? 1 : -1);
          else if (op == 14 && has)
            layout_tree_move_column_to_end (t, w, g_rand_boolean (rnd) ? 1 : -1);
          else if (op == 15 && has)
            layout_tree_toggle_full_width (t, w);
          else if (op == 16 && has)
            layout_tree_expand_column (t, w);
          else if (op == 17 && has)
            layout_tree_center_visible (t, w);
          else if (op == 18 && has)
            {
              gpointer to = layout_tree_close (t, w);

              g_assert_true (!to || layout_tree_contains (t, to));
            }
          else if (op == 19 && has)
            layout_tree_note_focus (t, w);
          else if (op == 20 && has)
            {
              layout_tree_note_opening (t, W (next), w);
              layout_tree_insert_column (t, W (next++), w);
            }

          check_scroll_invariants (t, gap, outer, 1280, 720);

          /* scroll_to leaves the target column inside the view unless wider */
          if (has && layout_tree_contains (t, w) && op == 6)
            {
              LayoutRect r;
              int nc;

              layout_tree_get_rect (t, w, &r);
              layout_tree_get_column (t, w, &nc);
              if (r.width <= 1280 - 2 * outer)
                g_assert_false (layout_tree_is_offscreen (t, w));
            }
        }
      layout_tree_free (t);
    }
  g_rand_free (rnd);
}

static void
test_scroll_consume_or_expel (void)
{
  LayoutTree *t = four_columns ();
  int scroll;

  /* Nothing beyond the ends for a lone window. */
  g_assert_false (layout_tree_consume_or_expel (t, W (1), -1));
  g_assert_false (layout_tree_consume_or_expel (t, W (4), 1));
  assert_dump (t, "(H 1 2 3 4)");

  /* Alone: joins the bottom of the neighbour. */
  g_assert_true (layout_tree_consume_or_expel (t, W (2), -1));
  assert_dump (t, "(H (V 1 2) 3 4)");
  g_assert_true (layout_tree_consume_or_expel (t, W (3), -1));
  assert_dump (t, "(H (V 1 2 3) 4)");

  /* Shared: leaves to that side, with the column's width. */
  layout_tree_set_column_width (t, W (1), 0.25);
  g_assert_true (layout_tree_consume_or_expel (t, W (2), -1));
  assert_dump (t, "(H 2 (V 1 3) 4)");
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (2)), ==, 0.25);
  g_assert_true (layout_tree_consume_or_expel (t, W (1), 1));
  assert_dump (t, "(H 2 3 1 4)");
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (1)), ==, 0.25);
  layout_tree_free (t);

  /* A column that is a stack is shared too. */
  t = four_columns ();
  layout_tree_stack (t, W (2), W (1));
  g_assert_true (layout_tree_consume_or_expel (t, W (2), 1));
  assert_dump (t, "(H 1 2 3 4)");
  layout_tree_free (t);

  /* Expelling to the left does not move the view. */
  t = four_columns ();
  layout_tree_consume (t, W (3));
  layout_tree_scroll_to (t, W (3), FALSE);
  scroll = layout_tree_get_scroll (t);
  g_assert_true (layout_tree_consume_or_expel (t, W (4), -1));
  assert_dump (t, "(H 1 2 4 3)");
  g_assert_cmpint (layout_tree_get_scroll (t), ==, scroll);
  g_assert_false (layout_tree_is_offscreen (t, W (4)));
  layout_tree_free (t);

  /* No room: the tree is left as it was. */
  t = four_columns ();
  layout_tree_set_min_size (t, 400);
  layout_tree_set_column_width (t, W (2), 0.25);
  g_assert_false (layout_tree_consume_or_expel (t, W (2), -1));
  g_assert_false (layout_tree_consume (t, W (1)));
  assert_dump (t, "(H 1 2 3 4)");
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (2)), ==, 0.25);
  layout_tree_free (t);
}

static void
test_scroll_join_tabbed (void)
{
  LayoutTree *t = four_columns ();

  /* A window joining a tabbed column becomes a tab, the active one. */
  layout_tree_stack (t, W (2), W (1));
  g_assert_true (layout_tree_consume_or_expel (t, W (3), -1));
  assert_dump (t, "(H (S 1 2 [3]) 4)");

  /* Pulled in by consume, it stays behind the focused tab. A tab needs no
   * room. */
  layout_tree_set_min_size (t, 400);
  g_assert_true (layout_tree_consume (t, W (3)));
  assert_dump (t, "(S 1 2 [3] 4)");
  layout_tree_free (t);
}

/* Columns 1 2 3 with 2 and 3 in view, then 4 opened from 3 and focused. */
static LayoutTree *
opened_from_third (void)
{
  LayoutTree *t = four_columns ();

  layout_tree_remove (t, W (4));
  layout_tree_scroll_to (t, W (3), FALSE);
  layout_tree_note_opening (t, W (4), W (3));
  layout_tree_insert_column (t, W (4), W (3));
  layout_tree_scroll_to (t, W (4), FALSE);
  layout_tree_note_focus (t, W (4));
  return t;
}

static void
test_scroll_close (void)
{
  LayoutTree *t = opened_from_third ();

  /* Open, then close: the opener and its view. */
  g_assert_true (layout_tree_close (t, W (4)) == W (3));
  assert_rect (t, 2, 8, 8, 628, 704);
  assert_rect (t, 3, 644, 8, 628, 704);
  layout_tree_free (t);

  /* A focus change in between: the column taking its place (the last one),
   * and the view only moves as far as needed. */
  t = opened_from_third ();
  layout_tree_note_focus (t, W (3));
  layout_tree_note_focus (t, W (4));
  g_assert_true (layout_tree_close (t, W (4)) == W (3));
  assert_rect (t, 3, 8, 8, 628, 704);
  layout_tree_free (t);

  /* A focus change before the new window ever had it does not count. */
  t = four_columns ();
  layout_tree_scroll_to (t, W (1), FALSE);
  layout_tree_note_opening (t, W (5), W (1));
  layout_tree_insert_column (t, W (5), W (1));
  layout_tree_note_focus (t, W (2));
  layout_tree_note_focus (t, W (5));
  g_assert_true (layout_tree_close (t, W (5)) == W (1));
  layout_tree_free (t);

  /* A column left of the opener closing meanwhile does not spoil the view. */
  t = opened_from_third ();
  layout_tree_remove (t, W (1));
  g_assert_true (layout_tree_close (t, W (4)) == W (3));
  assert_rect (t, 2, 8, 8, 628, 704);
  assert_rect (t, 3, 644, 8, 628, 704);
  layout_tree_free (t);

  /* No way back once the new window has moved away, or the opener is gone. */
  t = opened_from_third ();
  layout_tree_move_column (t, W (4), -1);
  g_assert_true (layout_tree_close (t, W (4)) == W (3));
  layout_tree_free (t);

  t = opened_from_third ();
  layout_tree_remove (t, W (3));
  g_assert_true (layout_tree_close (t, W (4)) == W (2));
  layout_tree_free (t);

  /* Any other close goes to the right neighbour. */
  t = four_columns ();
  layout_tree_scroll_to (t, W (2), FALSE);
  g_assert_true (layout_tree_close (t, W (2)) == W (3));
  assert_rect (t, 3, 644, 8, 628, 704);
  layout_tree_free (t);

  /* A shared column or a stack keeps the focus. */
  t = four_columns ();
  layout_tree_consume (t, W (2));        /* (H 1 (V 2 3) 4) */
  g_assert_true (layout_tree_close (t, W (3)) == W (2));
  layout_tree_stack (t, W (2), W (4));
  g_assert_true (layout_tree_close (t, W (2)) == W (4));
  layout_tree_free (t);

  /* The last window. */
  t = new_tree (1280, 720, 8, 8);
  layout_tree_set_scrolling (t, TRUE, 0.5);
  layout_tree_insert_column (t, W (1), NULL);
  g_assert_null (layout_tree_close (t, W (1)));
  g_assert_cmpuint (layout_tree_get_n_windows (t), ==, 0);
  layout_tree_free (t);
}

static void
test_scroll_center_single (void)
{
  LayoutTree *t = new_tree (1280, 720, 8, 8);

  layout_tree_set_scrolling (t, TRUE, 0.5);
  layout_tree_set_center_single (t, TRUE);
  layout_tree_insert_column (t, W (1), NULL);
  layout_tree_scroll_to (t, W (1), FALSE);
  assert_rect (t, 1, 326, 8, 628, 704);

  /* A second column: both halves tile the view again. */
  layout_tree_insert_column (t, W (2), W (1));
  layout_tree_scroll_to (t, W (2), FALSE);
  assert_rect (t, 1, 8, 8, 628, 704);
  assert_rect (t, 2, 644, 8, 628, 704);

  /* Back to one. */
  layout_tree_remove (t, W (1));
  assert_rect (t, 2, 326, 8, 628, 704);

  layout_tree_set_center_single (t, FALSE);
  assert_rect (t, 2, 8, 8, 628, 704);
  layout_tree_free (t);
}

static void
test_scroll_full_width (void)
{
  LayoutTree *t = four_columns ();

  layout_tree_set_column_width (t, W (1), 0.25);
  g_assert_true (layout_tree_toggle_full_width (t, W (1)));
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (1)), ==, 1.0);
  /* Stays with the column when windows join and leave. */
  layout_tree_consume (t, W (1));
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (2)), ==, 1.0);
  layout_tree_remove (t, W (2));
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (1)), ==, 1.0);
  g_assert_true (layout_tree_toggle_full_width (t, W (1)));
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (1)), ==, 0.25);

  /* Setting or resizing the width ends it. */
  layout_tree_toggle_full_width (t, W (1));
  layout_tree_set_column_width (t, W (1), 0.5);
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (1)), ==, 0.5);
  layout_tree_toggle_full_width (t, W (1));
  g_assert_true (layout_tree_resize (t, W (1), LAYOUT_DIR_RIGHT, -100));
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (1)), <, 1.0);
  layout_tree_free (t);
}

static void
test_scroll_column_ends (void)
{
  LayoutTree *t = four_columns ();

  g_assert_true (layout_tree_get_end_column_window (t, -1) == W (1));
  g_assert_true (layout_tree_get_end_column_window (t, 1) == W (4));
  g_assert_false (layout_tree_move_column_to_end (t, W (1), -1));
  g_assert_true (layout_tree_move_column_to_end (t, W (1), 1));
  assert_dump (t, "(H 2 3 4 1)");
  g_assert_true (layout_tree_move_column_to_end (t, W (4), -1));
  assert_dump (t, "(H 4 2 3 1)");
  layout_tree_free (t);
}

static void
test_scroll_expand_and_center_visible (void)
{
  LayoutTree *t = four_columns ();

  /* Two halves already fill the view. */
  g_assert_false (layout_tree_expand_column (t, W (1)));
  g_assert_false (layout_tree_center_visible (t, W (1)));

  /* 0.25 + 0.5 in view: the second takes the rest. */
  layout_tree_set_column_width (t, W (1), 0.25);
  layout_tree_set_column_width (t, W (3), 1.0);
  g_assert_true (layout_tree_expand_column (t, W (2)));
  assert_rect (t, 1, 8, 8, 310, 704);
  assert_rect (t, 2, 326, 8, 946, 704);
  g_assert_false (layout_tree_expand_column (t, W (3))); /* not in view */

  layout_tree_set_column_width (t, W (2), 0.25);
  g_assert_true (layout_tree_center_visible (t, W (1)));
  assert_rect (t, 1, 326, 8, 310, 704);
  assert_rect (t, 2, 644, 8, 310, 704);
  layout_tree_free (t);
}

static void
set_limits (LayoutTree *t, int w, int min_w, int min_h, int max_w, int max_h)
{
  LayoutSizeLimits l = { min_w, min_h, max_w, max_h };

  layout_tree_set_limits (t, W (w), &l);
}

static void
set_min_width (LayoutTree *t, int w, int min_w)
{
  set_limits (t, w, min_w, 0, 0, 0);
}

/* A window with a size of its own: its neighbours get the rest. */
static void
test_limits (void)
{
  LayoutTree *t = new_tree (1000, 600, 0, 0);

  layout_tree_insert (t, W (1), NULL, LAYOUT_ORIENT_HORIZONTAL);
  layout_tree_insert (t, W (2), W (1), LAYOUT_ORIENT_HORIZONTAL);
  /* narrower than its half */
  set_limits (t, 1, 0, 0, 300, 0);
  assert_rect (t, 1, 0, 0, 300, 600);
  assert_rect (t, 2, 300, 0, 700, 600);
  /* wider than its half */
  set_limits (t, 1, 800, 0, 0, 0);
  assert_rect (t, 1, 0, 0, 800, 600);
  assert_rect (t, 2, 800, 0, 200, 600);
  /* gone again: the weights were never touched */
  layout_tree_set_limits (t, W (1), NULL);
  assert_rect (t, 1, 0, 0, 500, 600);
  /* more than there is: nothing leaves the screen */
  set_limits (t, 1, 900, 0, 0, 0);
  set_limits (t, 2, 900, 0, 0, 0);
  assert_rect (t, 2, 500, 0, 500, 600);
  layout_tree_free (t);

  /* three rows of a column: one stays short, two share the rest
   * by their weights (a half and a quarter) */
  t = new_tree (1280, 720, 0, 0);
  layout_tree_set_scrolling (t, TRUE, 0.5);
  layout_tree_insert_column (t, W (1), NULL);
  layout_tree_insert_column (t, W (2), W (1));
  layout_tree_insert_column (t, W (3), W (2));
  layout_tree_consume (t, W (1));
  layout_tree_consume (t, W (1));
  set_limits (t, 2, 0, 0, 0, 120);
  assert_rect (t, 1, 0, 0, 640, 400);
  assert_rect (t, 2, 0, 400, 640, 120);
  assert_rect (t, 3, 0, 520, 640, 200);
  /* one narrow window does not narrow a column others fill */
  set_limits (t, 2, 0, 0, 300, 120);
  assert_rect (t, 1, 0, 0, 640, 400);
  layout_tree_free (t);

  /* a lone narrow window narrows its column, the next one moves up */
  t = four_columns ();
  set_limits (t, 1, 0, 0, 300, 0);
  assert_rect (t, 1, 8, 8, 300, 704);
  assert_rect (t, 2, 316, 8, 628, 704);
  layout_tree_free (t);
}

static void
test_scroll_min_width (void)
{
  LayoutTree *t = four_columns ();

  /* a column is widened to what its window needs */
  set_min_width (t, 1, 900);
  assert_rect (t, 1, 8, 8, 900, 704);
  assert_rect (t, 2, 916, 8, 628, 704);
  g_assert_cmpfloat (layout_tree_get_column_width (t, W (1)), >, 0.7);
  /* but no wider than the view */
  set_min_width (t, 1, 5000);
  assert_rect (t, 1, 8, 8, 1264, 704);
  /* shrinking below the minimum changes nothing, growing works at once */
  set_min_width (t, 1, 900);
  g_assert_false (layout_tree_resize (t, W (1), LAYOUT_DIR_RIGHT, -100));
  g_assert_true (layout_tree_resize (t, W (1), LAYOUT_DIR_RIGHT, 100));
  assert_rect (t, 1, 8, 8, 1000, 704);
  /* any window of the column counts, and leaving takes the minimum along */
  layout_tree_set_column_width (t, W (1), 0.5);
  set_min_width (t, 1, 0);
  set_min_width (t, 2, 900);
  layout_tree_consume (t, W (1));
  assert_rect (t, 1, 8, 8, 900, 348);
  layout_tree_remove (t, W (2));
  assert_rect (t, 1, 8, 8, 628, 704);
  layout_tree_free (t);
}

static void
test_watch (void)
{
  LayoutWatch w = { 0 };
  LayoutSizeLimits none = { 0 }, min = { 900, 0, 0, 0 }, max = { 0, 0, 300, 0 };
  LayoutRect tile = { 8, 8, 628, 704 };
  LayoutRect ok = { 8, 8, 620, 700 }, wide = { 8, 8, 900, 704 };
  LayoutRect narrow = { 8, 8, 300, 704 }, moved = { 50, 8, 628, 704 };
  gint64 s = G_USEC_PER_SEC, now = 100 * G_USEC_PER_SEC;

  g_assert_cmpint (layout_watch_check (&w, &tile, &ok, &none, 48, 3, now), ==, LAYOUT_WATCH_OK);
  /* declared limits are not a fault */
  g_assert_cmpint (layout_watch_check (&w, &tile, &wide, &min, 48, 3, now), ==, LAYOUT_WATCH_OK);
  g_assert_cmpint (layout_watch_check (&w, &tile, &narrow, &max, 48, 3, now), ==, LAYOUT_WATCH_OK);

  /* an undeclared refusal is asked once, given time, then reported */
  g_assert_cmpint (layout_watch_check (&w, &tile, &wide, &none, 48, 3, now), ==, LAYOUT_WATCH_FIX);
  g_assert_cmpint (layout_watch_check (&w, &tile, &wide, &none, 48, 3, now + s / 4), ==, LAYOUT_WATCH_WAIT);
  g_assert_cmpint (layout_watch_check (&w, &tile, &wide, &none, 48, 3, now + 2 * s), ==, LAYOUT_WATCH_REFUSED);
  g_assert_cmpint (layout_watch_check (&w, &tile, &wide, &none, 48, 3, now + 60 * s), ==, LAYOUT_WATCH_REFUSED);
  /* until it looks different, or the tile changes */
  g_assert_cmpint (layout_watch_check (&w, &tile, &moved, &none, 48, 3, now), ==, LAYOUT_WATCH_FIX);
  tile.width = 500;
  g_assert_cmpint (layout_watch_check (&w, &tile, &moved, &none, 48, 3, now), ==, LAYOUT_WATCH_FIX);

  /* one that keeps changing runs out of retries, then gets a new burst */
  w = (LayoutWatch) { 0 };
  g_assert_cmpint (layout_watch_check (&w, &tile, &wide, &none, 48, 2, now), ==, LAYOUT_WATCH_FIX);
  g_assert_cmpint (layout_watch_check (&w, &tile, &narrow, &none, 48, 2, now), ==, LAYOUT_WATCH_FIX);
  g_assert_cmpint (layout_watch_check (&w, &tile, &wide, &none, 48, 2, now), ==, LAYOUT_WATCH_OK);
  g_assert_cmpint (layout_watch_check (&w, &tile, &wide, &none, 48, 2, now + 3 * s), ==, LAYOUT_WATCH_FIX);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/layout/tree/single-two", test_single_and_two);
  g_test_add_func ("/layout/tree/gaps", test_gaps);
  g_test_add_func ("/layout/tree/insert-shapes", test_insert_shapes);
  g_test_add_func ("/layout/tree/remove-collapse", test_remove_collapse);
  g_test_add_func ("/layout/tree/remove-merges", test_remove_merges_same_orientation);
  g_test_add_func ("/layout/tree/auto-orientation", test_auto_orientation);
  g_test_add_func ("/layout/tree/swap-toggle", test_swap_and_toggle);
  g_test_add_func ("/layout/tree/resize", test_resize);
  g_test_add_func ("/layout/tree/neighbors", test_neighbors);
  g_test_add_func ("/layout/tree/rotate", test_rotate);
  g_test_add_func ("/layout/tree/move", test_move);
  g_test_add_func ("/layout/tree/min-size", test_min_size);
  g_test_add_func ("/layout/spring", test_spring);
  g_test_add_func ("/layout/tree/random-invariants", test_random_invariants);
  g_test_add_func ("/layout/stack/basic", test_stack_basic);
  g_test_add_func ("/layout/stack/remove", test_stack_remove);
  g_test_add_func ("/layout/stack/toggle", test_stack_toggle);
  g_test_add_func ("/layout/scroll/offset", test_scroll_offset_pure);
  g_test_add_func ("/layout/scroll/arrange", test_scroll_arrange);
  g_test_add_func ("/layout/scroll/columns", test_scroll_columns);
  g_test_add_func ("/layout/scroll/consume-expel", test_scroll_consume_expel);
  g_test_add_func ("/layout/scroll/random", test_scroll_random);
  g_test_add_func ("/layout/scroll/min-width", test_scroll_min_width);
  g_test_add_func ("/layout/limits", test_limits);
  g_test_add_func ("/layout/watch", test_watch);
  g_test_add_func ("/layout/scroll/offset-edges", test_scroll_offset_edges);
  g_test_add_func ("/layout/scroll/view-stability", test_scroll_view_stability);
  g_test_add_func ("/layout/scroll/scroll-to", test_scroll_to_variants);
  g_test_add_func ("/layout/scroll/column-widths", test_scroll_column_widths);
  g_test_add_func ("/layout/scroll/geometry", test_scroll_geometry);
  g_test_add_func ("/layout/scroll/insert-column", test_scroll_insert_column);
  g_test_add_func ("/layout/scroll/consume-variants", test_scroll_consume_variants);
  g_test_add_func ("/layout/scroll/move-column", test_scroll_move_column);
  g_test_add_func ("/layout/scroll/resize", test_scroll_resize);
  g_test_add_func ("/layout/scroll/interactions", test_scroll_interactions);
  g_test_add_func ("/layout/scroll/resize-left-sign", test_scroll_resize_left_sign);
  g_test_add_func ("/layout/scroll/keeps-width", test_scroll_column_keeps_width);
  g_test_add_func ("/layout/scroll/consume-appends", test_scroll_consume_appends);
  g_test_add_func ("/layout/scroll/consume-or-expel", test_scroll_consume_or_expel);
  g_test_add_func ("/layout/scroll/join-tabbed", test_scroll_join_tabbed);
  g_test_add_func ("/layout/scroll/close", test_scroll_close);
  g_test_add_func ("/layout/scroll/center-single", test_scroll_center_single);
  g_test_add_func ("/layout/scroll/full-width", test_scroll_full_width);
  g_test_add_func ("/layout/scroll/column-ends", test_scroll_column_ends);
  g_test_add_func ("/layout/scroll/expand-center-visible", test_scroll_expand_and_center_visible);
  g_test_add_func ("/layout/scroll/random-invariants", test_scroll_random_invariants);
  g_test_add_func ("/layout/stack/insert-tab", test_stack_insert_tab);
  g_test_add_func ("/layout/stack/neighbors", test_stack_neighbors);
  g_test_add_func ("/layout/stack/move", test_stack_move);
  g_test_add_func ("/layout/stack/unstack-swap", test_stack_unstack_swap);
  g_test_add_func ("/layout/stack/random", test_stack_random);
  g_test_add_func ("/layout/focus/floating", test_floating_focus);
  g_test_add_func ("/layout/focus/spill", test_spill);

  return g_test_run ();
}
