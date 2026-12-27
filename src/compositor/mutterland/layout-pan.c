/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include <math.h>

#include "compositor/mutterland/layout-pan.h"

#include "meta/window.h"

/* After landing, wait this long at most for the real windows to be in place. */
#define SETTLE_STEP_MS 16
#define SETTLE_STEPS 20
/* A client this close to the asked size is snapping to its cells, not behind. */
#define SIZE_SLACK 48

typedef struct
{
  LayoutPan *pan;
  MetaWindowActor *actor;   /* NULL once destroyed */
  ClutterActor *clip;       /* monitor sized, right above the real actor */
  ClutterActor *clone;
  gulong destroy_id;
  gboolean visible;
  MtkRectangle from, to;
  graphene_rect_t now;      /* where the clone is seen */
} PanItem;

struct _LayoutPan
{
  MtkRectangle rect;
  GPtrArray *items;         /* PanItem*, bottom to top */
  ClutterTimeline *timeline;
  gboolean retarget;
  float lag_x, lag_y;       /* how far the strip is behind its targets */
  guint settle_id;
  int settle_steps;
  LayoutPanDone done;
  gpointer user_data;
};

static void
on_actor_destroy (ClutterActor *actor,
                  PanItem      *item)
{
  item->actor = NULL;
  clutter_actor_hide (item->clip);
}

static void
pan_item_free (PanItem *item)
{
  clutter_actor_destroy (item->clip);
  if (item->actor)
    {
      g_clear_signal_handler (&item->destroy_id, item->actor);
      clutter_actor_set_opacity (CLUTTER_ACTOR (item->actor), 255);
    }
  g_free (item);
}

ClutterActor *
layout_pan_floor (ClutterActor *real)
{
  ClutterActor *floor = real, *child;

  for (child = clutter_actor_get_first_child (clutter_actor_get_parent (real));
       child;
       child = clutter_actor_get_next_sibling (child))
    {
      MetaWindow *window;

      if (!META_IS_WINDOW_ACTOR (child))
        continue;

      window = meta_window_actor_get_meta_window (META_WINDOW_ACTOR (child));
      if (window &&
          meta_window_get_window_type (window) == META_WINDOW_DESKTOP)
        floor = child;
    }

  return floor;
}

/* Each clone sits right above its window, so that floating windows and
 * dialogs stay where they are in the stack (or above the wallpaper, see
 * layout_pan_floor()). Mutter's restacking lowers the window actors past other
 * children, hence this on every frame. */
static void
pan_item_restack (PanItem *item)
{
  ClutterActor *real = CLUTTER_ACTOR (item->actor);
  ClutterActor *group = clutter_actor_get_parent (real);
  ClutterActor *floor, *below;

  if (!group)
    return;

  /* Other clones may share the floor: only windows must not be in between. */
  floor = layout_pan_floor (real);
  below = clutter_actor_get_previous_sibling (item->clip);
  while (below && below != floor && !META_IS_WINDOW_ACTOR (below))
    below = clutter_actor_get_previous_sibling (below);

  if (below != floor)
    clutter_actor_set_child_above_sibling (group, item->clip, floor);
}

/* Places the clone so that the window's frame is seen at item->now. A clone
 * covers the whole actor, whose origin is off the frame's by the shadows. */
static void
pan_item_place (PanItem *item)
{
  MetaWindow *window;
  MtkRectangle frame;
  float x, y, sx, sy;
  int ref_w, ref_h;

  if (!item->actor)
    return;

  pan_item_restack (item);
  window = meta_window_actor_get_meta_window (item->actor);
  meta_window_get_frame_rect (window, &frame);
  clutter_actor_get_position (CLUTTER_ACTOR (item->actor), &x, &y);

  /* Scale the content from the size it has. One that is only snapped to
   * cells is left unscaled at the target, to stay sharp. */
  ref_w = abs (item->to.width - frame.width) <= SIZE_SLACK ? item->to.width
                                                           : frame.width;
  ref_h = abs (item->to.height - frame.height) <= SIZE_SLACK ? item->to.height
                                                             : frame.height;
  sx = item->now.size.width / MAX (ref_w, 1);
  sy = item->now.size.height / MAX (ref_h, 1);

  clutter_actor_set_scale (item->clone, sx, sy);
  clutter_actor_set_position (item->clone,
                              item->now.origin.x + (x - frame.x) * sx - item->pan->rect.x,
                              item->now.origin.y + (y - frame.y) * sy - item->pan->rect.y);
}

static float
lerp (int    a,
      int    b,
      double p)
{
  return (float) (a + (b - a) * p);
}

static void
pan_apply (LayoutPan *pan,
           double     p)
{
  guint i;

  for (i = 0; i < pan->items->len; i++)
    {
      PanItem *item = g_ptr_array_index (pan->items, i);

      item->now = GRAPHENE_RECT_INIT (
        lerp (item->from.x, item->to.x, p),
        lerp (item->from.y, item->to.y, p),
        lerp (item->from.width, item->to.width, p),
        lerp (item->from.height, item->to.height, p));
      pan_item_place (item);
    }
}

static gboolean
pan_settled (LayoutPan *pan)
{
  guint i;

  for (i = 0; i < pan->items->len; i++)
    {
      PanItem *item = g_ptr_array_index (pan->items, i);
      MtkRectangle frame;

      if (!item->actor || !item->visible)
        continue;

      meta_window_get_frame_rect (meta_window_actor_get_meta_window (item->actor),
                                  &frame);
      if (!clutter_actor_is_mapped (CLUTTER_ACTOR (item->actor)) ||
          frame.x != item->to.x || frame.y != item->to.y)
        return FALSE;
    }

  return TRUE;
}

static gboolean
on_settle (gpointer data)
{
  LayoutPan *pan = data;

  if (!pan_settled (pan) && ++pan->settle_steps < SETTLE_STEPS)
    {
      pan_apply (pan, 1.0);
      return G_SOURCE_CONTINUE;
    }

  pan->settle_id = 0;
  pan->done (pan, pan->user_data);
  return G_SOURCE_REMOVE;
}

static void
on_new_frame (ClutterTimeline *timeline,
              int              msecs,
              LayoutPan       *pan)
{
  pan_apply (pan, clutter_timeline_get_progress (timeline));
}

static void
on_completed (ClutterTimeline *timeline,
              LayoutPan       *pan)
{
  pan_apply (pan, 1.0);
  pan->settle_steps = 0;
  if (!pan->settle_id)
    pan->settle_id = g_timeout_add (SETTLE_STEP_MS, on_settle, pan);
}

LayoutPan *
layout_pan_new (const MtkRectangle *clip,
                LayoutPanDone       done,
                gpointer            user_data)
{
  LayoutPan *pan = g_new0 (LayoutPan, 1);

  pan->rect = *clip;
  pan->done = done;
  pan->user_data = user_data;
  pan->items = g_ptr_array_new_with_free_func ((GDestroyNotify) pan_item_free);

  return pan;
}

void
layout_pan_restack (LayoutPan *pan)
{
  guint i;

  for (i = 0; i < pan->items->len; i++)
    {
      PanItem *item = g_ptr_array_index (pan->items, i);

      if (item->actor)
        pan_item_restack (item);
    }
}

void
layout_pan_begin (LayoutPan *pan)
{
  guint i;

  pan->lag_x = pan->lag_y = 0;
  for (i = 0; i < pan->items->len; i++)
    {
      PanItem *item = g_ptr_array_index (pan->items, i);

      /* The whole strip scrolls together, so any column will do. */
      if (item->actor)
        {
          pan->lag_x = item->now.origin.x - item->to.x;
          pan->lag_y = item->now.origin.y - item->to.y;
          break;
        }
    }
}

void
layout_pan_add (LayoutPan          *pan,
                MetaWindowActor    *actor,
                const MtkRectangle *from,
                const MtkRectangle *to,
                gboolean            visible)
{
  ClutterActor *real = CLUTTER_ACTOR (actor);
  PanItem *item = NULL;
  guint i;

  for (i = 0; i < pan->items->len; i++)
    {
      PanItem *other = g_ptr_array_index (pan->items, i);

      if (other->actor == actor)
        item = other;
    }

  if (item)
    {
      item->visible = visible;
      if (mtk_rectangle_equal (&item->to, to))
        return;

      item->to = *to;
      pan->retarget = TRUE;
      return;
    }

  item = g_new0 (PanItem, 1);
  item->pan = pan;
  item->actor = actor;
  item->visible = visible;
  item->from = *from;
  item->to = *to;
  item->now = GRAPHENE_RECT_INIT (from->x + pan->lag_x, from->y + pan->lag_y,
                                  (float) from->width, (float) from->height);
  item->destroy_id = g_signal_connect (real, "destroy",
                                       G_CALLBACK (on_actor_destroy), item);
  item->clip = clutter_actor_new ();
  clutter_actor_set_position (item->clip, pan->rect.x, pan->rect.y);
  clutter_actor_set_size (item->clip, pan->rect.width, pan->rect.height);
  clutter_actor_set_clip_to_allocation (item->clip, TRUE);
  clutter_actor_insert_child_above (clutter_actor_get_parent (real),
                                    item->clip, layout_pan_floor (real));
  item->clone = clutter_clone_new (real);
  clutter_actor_set_pivot_point (item->clone, 0, 0);
  clutter_actor_add_child (item->clip, item->clone);
  g_ptr_array_add (pan->items, item);
  pan->retarget = TRUE;

  /* A geometry animation left on the real actor would outlive the pan. */
  clutter_actor_remove_transition (real, "translation-x");
  clutter_actor_remove_transition (real, "translation-y");
  clutter_actor_remove_transition (real, "scale-x");
  clutter_actor_remove_transition (real, "scale-y");
  clutter_actor_set_translation (real, 0, 0, 0);
  clutter_actor_set_scale (real, 1, 1);

  /* The clone paints with its own opacity, not the source's. */
  clutter_actor_set_opacity (real, 0);

  pan_item_place (item);
}

gboolean
layout_pan_contains (LayoutPan       *pan,
                     MetaWindowActor *actor)
{
  guint i;

  for (i = 0; i < pan->items->len; i++)
    if (((PanItem *) g_ptr_array_index (pan->items, i))->actor == actor)
      return TRUE;

  return FALSE;
}

void
layout_pan_remove (LayoutPan       *pan,
                   MetaWindowActor *actor)
{
  guint i;

  for (i = 0; i < pan->items->len; i++)
    {
      PanItem *item = g_ptr_array_index (pan->items, i);

      if (item->actor == actor)
        {
          g_ptr_array_remove_index (pan->items, i);
          return;
        }
    }
}

void
layout_pan_run (LayoutPan    *pan,
                unsigned int  duration)
{
  guint i;

  if (!pan->retarget)
    return;

  pan->retarget = FALSE;
  g_clear_handle_id (&pan->settle_id, g_source_remove);
  if (pan->timeline)
    clutter_timeline_stop (pan->timeline);
  g_clear_object (&pan->timeline);

  for (i = 0; i < pan->items->len; i++)
    {
      PanItem *item = g_ptr_array_index (pan->items, i);

      item->from = (MtkRectangle) {
        (int) roundf (item->now.origin.x), (int) roundf (item->now.origin.y),
        (int) roundf (item->now.size.width), (int) roundf (item->now.size.height),
      };
    }

  if (!pan->items->len)
    return;

  /* Tied to the window group, which outlives any one column. */
  pan->timeline = clutter_timeline_new_for_actor (
    clutter_actor_get_parent (((PanItem *) g_ptr_array_index (pan->items, 0))->clip),
    duration);
  clutter_timeline_set_progress_mode (pan->timeline, CLUTTER_EASE_OUT_QUAD);
  g_signal_connect (pan->timeline, "new-frame", G_CALLBACK (on_new_frame), pan);
  g_signal_connect (pan->timeline, "completed", G_CALLBACK (on_completed), pan);
  clutter_timeline_start (pan->timeline);
}

void
layout_pan_free (LayoutPan *pan)
{
  g_clear_handle_id (&pan->settle_id, g_source_remove);
  if (pan->timeline)
    {
      g_signal_handlers_disconnect_by_data (pan->timeline, pan);
      clutter_timeline_stop (pan->timeline);
      g_clear_object (&pan->timeline);
    }
  g_ptr_array_unref (pan->items);
  g_free (pan);
}
