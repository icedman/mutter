/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include <stdlib.h>

#include "compositor/mutterland/layout-focus.h"

static gboolean
is_horizontal (LayoutDirection dir)
{
  return dir == LAYOUT_DIR_LEFT || dir == LAYOUT_DIR_RIGHT;
}

static int
sign_of (LayoutDirection dir)
{
  return (dir == LAYOUT_DIR_RIGHT || dir == LAYOUT_DIR_DOWN) ? 1 : -1;
}

int
layout_focus_cross_pos (const LayoutRect *rect,
                        LayoutDirection   dir)
{
  return is_horizontal (dir) ?
         rect->y + rect->height / 2 : rect->x + rect->width / 2;
}

gpointer
layout_focus_floating_neighbor (const LayoutFocusRect *rects,
                                guint                  n_rects,
                                gpointer               focused,
                                LayoutDirection        dir)
{
  const LayoutFocusRect *from = NULL;
  gpointer best = NULL;
  long best_score = 0;
  guint i;

  for (i = 0; i < n_rects; i++)
    {
      if (rects[i].window == focused)
        from = &rects[i];
    }

  if (!from)
    return NULL;

  for (i = 0; i < n_rects; i++)
    {
      const LayoutRect *r = &rects[i].rect;
      long ahead, perp, score;

      if (rects[i].window == focused)
        continue;

      if (is_horizontal (dir))
        {
          ahead = sign_of (dir) * ((long) (r->x + r->width / 2) -
                                   (long) (from->rect.x + from->rect.width / 2));
          perp = labs ((long) layout_focus_cross_pos (r, dir) -
                       (long) layout_focus_cross_pos (&from->rect, dir));
        }
      else
        {
          ahead = sign_of (dir) * ((long) (r->y + r->height / 2) -
                                   (long) (from->rect.y + from->rect.height / 2));
          perp = labs ((long) layout_focus_cross_pos (r, dir) -
                       (long) layout_focus_cross_pos (&from->rect, dir));
        }

      if (ahead <= 0)
        continue;

      /* Close along the axis and well aligned across it. */
      score = ahead + 2 * perp;
      if (!best || score < best_score)
        {
          best = rects[i].window;
          best_score = score;
        }
    }

  return best;
}

gpointer
layout_focus_floating_entry (const LayoutFocusRect *rects,
                             guint                  n_rects,
                             LayoutDirection        moving,
                             int                    cross_pos)
{
  gpointer best = NULL;
  long best_score = 0;
  guint i;

  for (i = 0; i < n_rects; i++)
    {
      const LayoutRect *r = &rects[i].rect;
      long along, perp, score;

      if (is_horizontal (moving))
        {
          long c = r->x + r->width / 2;

          /* Moving right enters from the left: smallest x wins. */
          along = sign_of (moving) > 0 ? c : -c;
        }
      else
        {
          long c = r->y + r->height / 2;

          along = sign_of (moving) > 0 ? c : -c;
        }

      perp = labs ((long) layout_focus_cross_pos (r, moving) - (long) cross_pos);
      score = along + 2 * perp;

      if (!best || score < best_score)
        {
          best = rects[i].window;
          best_score = score;
        }
    }

  return best;
}

int
layout_focus_spill_step (LayoutDirection     dir,
                         LayoutWorkspaceAxis axis)
{
  switch (axis)
    {
    case LAYOUT_WS_AXIS_HORIZONTAL:
      return is_horizontal (dir) ? sign_of (dir) : 0;
    case LAYOUT_WS_AXIS_VERTICAL:
      return is_horizontal (dir) ? 0 : sign_of (dir);
    case LAYOUT_WS_AXIS_BOTH:
      return sign_of (dir);
    }

  return 0;
}

gboolean
layout_focus_spill_target (LayoutDirection     dir,
                           LayoutWorkspaceAxis axis,
                           int                 index,
                           int                 n_workspaces,
                           gboolean            wrap,
                           gboolean            skip_empty,
                           const gboolean     *non_empty,
                           int                *out_index)
{
  int step = layout_focus_spill_step (dir, axis);
  int i, candidate = index;

  if (step == 0 || n_workspaces <= 1 || index < 0 || index >= n_workspaces)
    return FALSE;

  for (i = 0; i < n_workspaces - 1; i++)
    {
      candidate += step;

      if (candidate < 0 || candidate >= n_workspaces)
        {
          if (!wrap)
            return FALSE;
          candidate = (candidate + n_workspaces) % n_workspaces;
        }

      if (skip_empty && non_empty && !non_empty[candidate])
        continue;

      *out_index = candidate;
      return TRUE;
    }

  return FALSE;
}
