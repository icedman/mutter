/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/layout-tabbar.h"

#include "clutter/clutter-pango.h"

typedef struct
{
  LayoutTabBarFunc func;
  gpointer user_data;
  MetaWindow *window;
} CellData;

static gboolean
on_cell_press (ClutterActor       *cell,
               const ClutterEvent *event,
               CellData           *data)
{
  guint button = clutter_event_get_button (event);

  if (button != 1 && button != 2)
    return CLUTTER_EVENT_PROPAGATE;

  data->func (data->user_data, data->window, button);
  return CLUTTER_EVENT_STOP;
}

ClutterActor *
layout_tabbar_new (const MtkRectangle *rect,
                   GPtrArray          *windows,
                   MetaWindow         *active,
                   LayoutTabBarFunc    func,
                   gpointer            user_data)
{
  ClutterActor *bar = clutter_actor_new ();
  guint n = windows->len, i;
  const CoglColor bg = COGL_COLOR_INIT (38, 38, 43, 235);
  const CoglColor bg_active = COGL_COLOR_INIT (86, 88, 105, 245);
  const CoglColor fg = COGL_COLOR_INIT (235, 235, 240, 255);

  clutter_actor_set_position (bar, rect->x, rect->y);
  clutter_actor_set_size (bar, rect->width, rect->height);

  for (i = 0; i < n; i++)
    {
      MetaWindow *window = g_ptr_array_index (windows, i);
      int x0 = rect->width * i / n;
      int x1 = rect->width * (i + 1) / n;
      ClutterActor *cell = clutter_actor_new ();
      ClutterActor *label = clutter_text_new ();
      CellData *data = g_new0 (CellData, 1);
      const char *title = meta_window_get_title (window);

      data->func = func;
      data->user_data = user_data;
      data->window = window;
      g_object_set_data_full (G_OBJECT (cell), "tab-data", data, g_free);

      clutter_actor_set_position (cell, x0, 0);
      /* A one pixel seam between cells. */
      clutter_actor_set_size (cell, MAX (x1 - x0 - (i + 1 < n ? 1 : 0), 1),
                              rect->height);
      clutter_actor_set_background_color (cell, window == active ? &bg_active : &bg);
      clutter_actor_set_reactive (cell, TRUE);
      g_signal_connect (cell, "button-press-event",
                        G_CALLBACK (on_cell_press), data);

      clutter_text_set_text (CLUTTER_TEXT (label), title ? title : "");
      clutter_text_set_color (CLUTTER_TEXT (label), &fg);
      clutter_text_set_single_line_mode (CLUTTER_TEXT (label), TRUE);
      clutter_text_set_ellipsize (CLUTTER_TEXT (label), PANGO_ELLIPSIZE_END);
      clutter_actor_set_position (label, 8, 0);
      clutter_actor_set_size (label, MAX (x1 - x0 - 16, 1), rect->height);
      clutter_actor_set_y_align (label, CLUTTER_ACTOR_ALIGN_CENTER);
      clutter_actor_set_y_expand (label, TRUE);

      clutter_actor_add_child (cell, label);
      clutter_actor_add_child (bar, cell);
    }

  return bar;
}
