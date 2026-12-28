/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/titlebar.h"

#include "clutter/clutter-pango.h"

#include <json-glib/json-glib.h>
#include <math.h>
#include <string.h>

#include "compositor/mutterland/gtk-colors.h"
#include "compositor/mutterland/layout-manager.h"
#include "compositor/mutterland/plugin-events.h"
#include "compositor/mutterland/window-behavior.h"
#include "compositor/mutterland/xdg-decoration.h"
#include "meta/compositor.h"
#include "meta/display.h"
#include "meta/prefs.h"

#define BAR_QUARK "-meta-titlebar-actor"

#define DOUBLE_CLICK_MS 400
#define GLYPH_SIZE 24           /* texels, shown at half that */
#define MARGIN 8
#define SPACING 4

typedef enum
{
  BUTTON_MINIMIZE,
  BUTTON_MAXIMIZE,
  BUTTON_CLOSE,
  N_BUTTON_KINDS,
} ButtonKind;

typedef enum
{
  GLYPH_MINIMIZE,
  GLYPH_MAXIMIZE,
  GLYPH_CLOSE,
  GLYPH_RESTORE,
} Glyph;

typedef struct
{
  ButtonKind kind[N_BUTTON_KINDS];
  int n;
} ButtonList;

typedef struct
{
  CoglColor color;
  CoglColor color2;
  CoglColor text;
} Fill;

struct _MetaTitlebar
{
  MetaDisplay *display;

  gboolean enabled;             /* "ssd": true */
  gboolean disabled;            /* "ssd": false; neither when not set */
  int height;                   /* logical px */
  gboolean floating;
  gboolean tiled;
  gboolean maximized;
  gboolean gtk_colors;
  gboolean vertical;            /* gradient direction */
  Fill focused;
  Fill unfocused;
  char *font;
  ButtonList left;
  ButtonList right;

  gulong window_created_id;
  guint events_id;
};

static MetaTitlebar *manager;

/* ---- bar actor ---- */

#define META_TYPE_TITLEBAR_ACTOR (meta_titlebar_actor_get_type ())
G_DECLARE_FINAL_TYPE (MetaTitlebarActor, meta_titlebar_actor,
                      META, TITLEBAR_ACTOR, ClutterActor)

struct _MetaTitlebarActor
{
  ClutterActor parent;

  CoglTexture *texture;         /* two texels: the ends of the gradient */
  const Fill *fill;
  gboolean vertical;
  gboolean whole;               /* a glyph, not a gradient */
};

typedef struct
{
  ClutterActor *actor;          /* paints the hover background */
  ClutterActor *glyph;
  ButtonKind kind;
  MetaWindowActor *window_actor;
  gboolean hover;
  gboolean pressed;
  int glyph_shown;              /* Glyph, -1 none */
  const Fill *fill;
} Button;

typedef struct
{
  MetaWindowActor *window_actor;
  ClutterActor *content;        /* laid out in logical px, then scaled */
  ClutterActor *title;
  Button *left[N_BUTTON_KINDS];
  Button *right[N_BUTTON_KINDS];
  int n_left;
  int n_right;
  uint32_t last_press_time;
  float last_x, last_y;
} Bar;

G_DEFINE_FINAL_TYPE (MetaTitlebarActor, meta_titlebar_actor,
                     CLUTTER_TYPE_ACTOR)

static void
set_texel (uint8_t         *texel,
           const CoglColor *color)
{
  /* Premultiplied. */
  texel[0] = color->red * color->alpha / 255;
  texel[1] = color->green * color->alpha / 255;
  texel[2] = color->blue * color->alpha / 255;
  texel[3] = color->alpha;
}

static void
meta_titlebar_actor_set_fill (MetaTitlebarActor *self,
                              const Fill        *fill,
                              gboolean           vertical)
{
  CoglContext *ctx =
    clutter_backend_get_cogl_context (clutter_get_default_backend ());
  g_autoptr (GError) error = NULL;
  uint8_t data[8];

  if (self->fill == fill)
    return;

  set_texel (data, &fill->color);
  set_texel (data + 4, &fill->color2);

  g_clear_object (&self->texture);
  self->texture = cogl_texture_2d_new_from_data (ctx,
                                                 vertical ? 1 : 2,
                                                 vertical ? 2 : 1,
                                                 COGL_PIXEL_FORMAT_RGBA_8888_PRE,
                                                 vertical ? 4 : 8,
                                                 data, &error);
  if (!self->texture)
    g_warning ("Failed to create titlebar texture: %s", error->message);

  self->fill = fill;
  self->vertical = vertical;
  clutter_actor_queue_redraw (CLUTTER_ACTOR (self));
}

static void
meta_titlebar_actor_paint_node (ClutterActor        *actor,
                                ClutterPaintNode    *root,
                                ClutterPaintContext *paint_context)
{
  MetaTitlebarActor *self = META_TITLEBAR_ACTOR (actor);
  uint8_t opacity = clutter_actor_get_paint_opacity (actor);
  CoglColor tint = COGL_COLOR_INIT (opacity, opacity, opacity, opacity);
  ClutterActorBox box = { 0 };
  ClutterPaintNode *node;
  /* Sample from texel centre to texel centre, so the ends are exact. */
  float from = 0.25f, to = 0.75f;

  if (!self->texture)
    return;

  clutter_actor_get_size (actor, &box.x2, &box.y2);
  if (self->whole)
    from = 0.0f, to = 1.0f;

  node = clutter_texture_node_new (self->texture, &tint,
                                   CLUTTER_SCALING_FILTER_LINEAR,
                                   CLUTTER_SCALING_FILTER_LINEAR);
  clutter_paint_node_add_texture_rectangle (node, &box,
                                            self->vertical && !self->whole ? 0.0f : from,
                                            self->vertical || self->whole ? from : 0.0f,
                                            self->vertical && !self->whole ? 1.0f : to,
                                            self->vertical || self->whole ? to : 1.0f);
  clutter_paint_node_add_child (root, node);
  clutter_paint_node_unref (node);
}

static gboolean
meta_titlebar_actor_get_paint_volume (ClutterActor       *actor,
                                      ClutterPaintVolume *volume)
{
  return clutter_paint_volume_set_from_allocation (volume, actor);
}

static void
meta_titlebar_actor_dispose (GObject *object)
{
  g_clear_object (&META_TITLEBAR_ACTOR (object)->texture);

  G_OBJECT_CLASS (meta_titlebar_actor_parent_class)->dispose (object);
}

static void
meta_titlebar_actor_class_init (MetaTitlebarActorClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = meta_titlebar_actor_dispose;
  actor_class->paint_node = meta_titlebar_actor_paint_node;
  actor_class->get_paint_volume = meta_titlebar_actor_get_paint_volume;
}

static void
meta_titlebar_actor_init (MetaTitlebarActor *self)
{
}

/* ---- glyphs ---- */

static float
segment_distance (float        px,
                  float        py,
                  const float *seg)
{
  float dx = seg[2] - seg[0], dy = seg[3] - seg[1];
  float t = ((px - seg[0]) * dx + (py - seg[1]) * dy) / (dx * dx + dy * dy);

  t = CLAMP (t, 0.0f, 1.0f);
  return hypotf (px - seg[0] - t * dx, py - seg[1] - t * dy);
}

/* Drawn here so that it needs no icon theme or symbol font. */
static void
meta_titlebar_actor_set_glyph (MetaTitlebarActor *self,
                               Glyph              glyph,
                               const CoglColor   *color)
{
  static const float minimize[][4] = {
    { .2f, .5f, .8f, .5f },
  };
  static const float maximize[][4] = {
    { .2f, .2f, .8f, .2f }, { .8f, .2f, .8f, .8f },
    { .8f, .8f, .2f, .8f }, { .2f, .8f, .2f, .2f },
  };
  static const float close_[][4] = {
    { .2f, .2f, .8f, .8f }, { .8f, .2f, .2f, .8f },
  };
  static const float restore[][4] = {
    { .35f, .2f, .8f, .2f }, { .8f, .2f, .8f, .65f },
    { .2f, .35f, .65f, .35f }, { .65f, .35f, .65f, .8f },
    { .65f, .8f, .2f, .8f }, { .2f, .8f, .2f, .35f },
  };
  static const struct { const float (*segments)[4]; int n; } glyphs[] = {
    [GLYPH_MINIMIZE] = { minimize, G_N_ELEMENTS (minimize) },
    [GLYPH_MAXIMIZE] = { maximize, G_N_ELEMENTS (maximize) },
    [GLYPH_CLOSE] = { close_, G_N_ELEMENTS (close_) },
    [GLYPH_RESTORE] = { restore, G_N_ELEMENTS (restore) },
  };
  CoglContext *ctx =
    clutter_backend_get_cogl_context (clutter_get_default_backend ());
  g_autoptr (GError) error = NULL;
  uint8_t data[GLYPH_SIZE * GLYPH_SIZE * 4];
  int x, y, i;

  for (y = 0; y < GLYPH_SIZE; y++)
    {
      for (x = 0; x < GLYPH_SIZE; x++)
        {
          uint8_t *texel = &data[(y * GLYPH_SIZE + x) * 4];
          float coverage = 0.0f;
          int alpha;

          for (i = 0; i < glyphs[glyph].n; i++)
            {
              float seg[4];
              int k;

              for (k = 0; k < 4; k++)
                seg[k] = glyphs[glyph].segments[i][k] * GLYPH_SIZE;
              /* 3 texels wide, anti-aliased. */
              coverage = MAX (coverage,
                              CLAMP (2.0f - segment_distance (x + .5f, y + .5f,
                                                              seg),
                                     0.0f, 1.0f));
            }

          alpha = (int) (coverage * color->alpha);
          texel[0] = color->red * alpha / 255;
          texel[1] = color->green * alpha / 255;
          texel[2] = color->blue * alpha / 255;
          texel[3] = alpha;
        }
    }

  g_clear_object (&self->texture);
  self->texture = cogl_texture_2d_new_from_data (ctx, GLYPH_SIZE, GLYPH_SIZE,
                                                 COGL_PIXEL_FORMAT_RGBA_8888_PRE,
                                                 GLYPH_SIZE * 4, data, &error);
  if (!self->texture)
    g_warning ("Failed to create titlebar glyph: %s", error->message);
  self->whole = TRUE;
  clutter_actor_queue_redraw (CLUTTER_ACTOR (self));
}

/* ---- actions ---- */

static void
toggle_maximize (MetaWindow *window)
{
  if (meta_window_is_maximized (window))
    meta_window_unmaximize (window);
  else if (meta_window_can_maximize (window))
    meta_window_maximize (window);
}

/* The GNOME titlebar click actions; the plugin has no window menu, and only
 * full maximize is offered. */
static void
titlebar_action (MetaWindow             *window,
                 GDesktopTitlebarAction  action)
{
  switch (action)
    {
    case G_DESKTOP_TITLEBAR_ACTION_TOGGLE_MAXIMIZE:
      toggle_maximize (window);
      break;
    case G_DESKTOP_TITLEBAR_ACTION_MINIMIZE:
      if (meta_window_can_minimize (window))
        meta_window_minimize (window);
      break;
    case G_DESKTOP_TITLEBAR_ACTION_LOWER:
      meta_window_lower (window);
      break;
    default:
      break;
    }
}

/* A press of the primary button, or a touch, on the bar itself. */
static void
bar_primary_press (ClutterActor       *actor,
                   const ClutterEvent *event,
                   Bar                *bar)
{
  MetaWindow *window = meta_window_actor_get_meta_window (bar->window_actor);
  ClutterStage *stage = CLUTTER_STAGE (clutter_actor_get_stage (actor));
  uint32_t time = clutter_event_get_time (event);
  float x, y;

  clutter_event_get_coords (event, &x, &y);
  meta_window_focus (window, time);
  meta_window_raise (window);

  if (bar->last_press_time != 0 &&
      time - bar->last_press_time <= DOUBLE_CLICK_MS &&
      fabsf (x - bar->last_x) <= 5.0f && fabsf (y - bar->last_y) <= 5.0f)
    {
      bar->last_press_time = 0;
      if (meta_window_behavior_maximize_on_double_click ())
        titlebar_action (window,
                         meta_prefs_get_action_double_click_titlebar ());
      return;
    }

  bar->last_press_time = time ? time : 1;
  bar->last_x = x;
  bar->last_y = y;

  if (stage && meta_window_allows_move (window))
    {
      ClutterSprite *sprite =
        clutter_backend_get_sprite (clutter_get_default_backend (), stage,
                                    event);

      meta_window_begin_grab_op (window, META_GRAB_OP_MOVING, sprite, time,
                                 NULL);
    }
}

static gboolean
on_bar_event (ClutterActor *actor,
              ClutterEvent *event,
              Bar          *bar)
{
  MetaWindow *window = meta_window_actor_get_meta_window (bar->window_actor);

  switch (clutter_event_type (event))
    {
    case CLUTTER_TOUCH_BEGIN:
      bar_primary_press (actor, event, bar);
      return CLUTTER_EVENT_STOP;
    case CLUTTER_BUTTON_PRESS:
      switch (clutter_event_get_button (event))
        {
        case 1:
          bar_primary_press (actor, event, bar);
          break;
        case 2:
          titlebar_action (window,
                           meta_prefs_get_action_middle_click_titlebar ());
          break;
        case 3:
          titlebar_action (window,
                           meta_prefs_get_action_right_click_titlebar ());
          break;
        }
      return CLUTTER_EVENT_STOP;
    default:
      return CLUTTER_EVENT_PROPAGATE;
    }
}

/* ---- buttons ---- */

static void
button_paint (Button *button)
{
  CoglColor background = { 0 };

  if (button->fill && button->hover)
    {
      if (button->kind == BUTTON_CLOSE)
        background = (CoglColor) COGL_COLOR_INIT (0xe0, 0x55, 0x61, 0xff);
      else
        background = button->fill->text;
      if (button->kind != BUTTON_CLOSE)
        background.alpha = button->pressed ? 80 : 40;
      else if (button->pressed)
        background = (CoglColor) COGL_COLOR_INIT (0xb0, 0x3d, 0x48, 0xff);
    }

  clutter_actor_set_background_color (button->actor, &background);
}

static void
button_activate (Button             *button,
                 const ClutterEvent *event)
{
  MetaWindow *window = meta_window_actor_get_meta_window (button->window_actor);
  uint32_t time = clutter_event_get_time (event);

  switch (button->kind)
    {
    case BUTTON_MINIMIZE:
      meta_window_minimize (window);
      break;
    case BUTTON_MAXIMIZE:
      toggle_maximize (window);
      break;
    case BUTTON_CLOSE:
      meta_window_delete (window, time);
      break;
    default:
      break;
    }
}

static gboolean
event_is_inside (ClutterActor       *actor,
                 const ClutterEvent *event)
{
  float x, y, local_x, local_y, width, height;

  clutter_event_get_coords (event, &x, &y);
  if (!clutter_actor_transform_stage_point (actor, x, y, &local_x, &local_y))
    return FALSE;
  clutter_actor_get_size (actor, &width, &height);

  return local_x >= 0 && local_y >= 0 && local_x < width && local_y < height;
}

/* Buttons act on release, so that a press can still be slid off them. */
static gboolean
on_button_event (ClutterActor *actor,
                 ClutterEvent *event,
                 Button       *button)
{
  ClutterEventType type = clutter_event_type (event);

  switch (type)
    {
    case CLUTTER_ENTER:
    case CLUTTER_LEAVE:
      button->hover = type == CLUTTER_ENTER;
      button_paint (button);
      return CLUTTER_EVENT_PROPAGATE;
    case CLUTTER_BUTTON_PRESS:
    case CLUTTER_TOUCH_BEGIN:
      if (type == CLUTTER_BUTTON_PRESS && clutter_event_get_button (event) != 1)
        return CLUTTER_EVENT_STOP;
      button->pressed = TRUE;
      button_paint (button);
      /* Or a background window would maximize behind the focused one. */
      if (button->kind == BUTTON_MAXIMIZE)
        {
          MetaWindow *window =
            meta_window_actor_get_meta_window (button->window_actor);

          meta_window_focus (window, clutter_event_get_time (event));
          meta_window_raise (window);
        }
      return CLUTTER_EVENT_STOP;
    case CLUTTER_TOUCH_CANCEL:
      button->pressed = FALSE;
      button_paint (button);
      return CLUTTER_EVENT_STOP;
    case CLUTTER_BUTTON_RELEASE:
    case CLUTTER_TOUCH_END:
      if (type == CLUTTER_BUTTON_RELEASE &&
          clutter_event_get_button (event) != 1)
        return CLUTTER_EVENT_STOP;
      if (!button->pressed)
        return CLUTTER_EVENT_STOP;
      button->pressed = FALSE;
      button_paint (button);
      if (event_is_inside (actor, event))
        button_activate (button, event);
      return CLUTTER_EVENT_STOP;
    default:
      return CLUTTER_EVENT_PROPAGATE;
    }
}

/* Minimizing hides the bar under the pointer, and no leave follows. */
static void
on_button_mapped_changed (ClutterActor *actor,
                          GParamSpec   *pspec,
                          Button       *button)
{
  if (clutter_actor_is_mapped (actor))
    return;

  button->hover = button->pressed = FALSE;
  button_paint (button);
}

static Button *
button_new (Bar        *bar,
            ButtonKind  kind)
{
  Button *button = g_new0 (Button, 1);

  button->kind = kind;
  button->window_actor = bar->window_actor;
  button->glyph_shown = -1;
  button->actor = clutter_actor_new ();
  button->glyph = g_object_new (META_TYPE_TITLEBAR_ACTOR, NULL);
  clutter_actor_set_reactive (button->actor, TRUE);
  clutter_actor_add_child (button->actor, button->glyph);
  g_signal_connect (button->actor, "event",
                    G_CALLBACK (on_button_event), button);
  g_signal_connect (button->actor, "notify::mapped",
                    G_CALLBACK (on_button_mapped_changed), button);
  /* Freed with the actor, not on "destroy": it is still unmapped after that. */
  g_object_set_data_full (G_OBJECT (button->actor), BAR_QUARK, button, g_free);
  clutter_actor_add_child (bar->content, button->actor);

  return button;
}

/* Places @button at @x if the window can do what it does. Returns the width it
 * takes. */
static int
button_layout (Button     *button,
               MetaWindow *window,
               const Fill *fill,
               int         x,
               int         size)
{
  Glyph glyph = (Glyph) button->kind;
  gboolean shown = TRUE;

  if (button->kind == BUTTON_MINIMIZE)
    shown = meta_window_can_minimize (window);
  else if (button->kind == BUTTON_MAXIMIZE)
    {
      shown = meta_window_is_maximized (window) ||
              meta_window_can_maximize (window);
      if (meta_window_is_maximized (window))
        glyph = GLYPH_RESTORE;
    }

  if (!shown)
    {
      clutter_actor_hide (button->actor);
      return 0;
    }

  clutter_actor_show (button->actor);
  clutter_actor_set_position (button->actor, x, (manager->height - size) / 2);
  clutter_actor_set_size (button->actor, size, size);
  clutter_actor_set_position (button->glyph, (size - GLYPH_SIZE / 2) / 2,
                              (size - GLYPH_SIZE / 2) / 2);
  clutter_actor_set_size (button->glyph, GLYPH_SIZE / 2, GLYPH_SIZE / 2);

  if (button->glyph_shown != (int) glyph || button->fill != fill)
    {
      button->glyph_shown = glyph;
      button->fill = fill;
      meta_titlebar_actor_set_glyph (META_TITLEBAR_ACTOR (button->glyph),
                                     glyph, &fill->text);
      button_paint (button);
    }

  return size + SPACING;
}

/* ---- per window ---- */

static void
on_bar_destroyed (ClutterActor *actor,
                  Bar          *bar)
{
  g_object_set_data (G_OBJECT (bar->window_actor), BAR_QUARK, NULL);
}

static ClutterActor *
bar_new (MetaWindowActor *window_actor)
{
  ClutterActor *parent = CLUTTER_ACTOR (window_actor);
  ClutterActor *actor = g_object_new (META_TYPE_TITLEBAR_ACTOR, NULL);
  Bar *bar = g_new0 (Bar, 1);
  int i;

  bar->window_actor = window_actor;
  bar->content = clutter_actor_new ();
  bar->title = clutter_text_new ();
  clutter_text_set_font_name (CLUTTER_TEXT (bar->title), manager->font);
  clutter_text_set_single_line_mode (CLUTTER_TEXT (bar->title), TRUE);
  clutter_text_set_ellipsize (CLUTTER_TEXT (bar->title), PANGO_ELLIPSIZE_END);
  clutter_actor_add_child (bar->content, bar->title);
  clutter_actor_add_child (actor, bar->content);

  for (i = 0; i < manager->left.n; i++)
    bar->left[bar->n_left++] = button_new (bar, manager->left.kind[i]);
  for (i = 0; i < manager->right.n; i++)
    bar->right[bar->n_right++] = button_new (bar, manager->right.kind[i]);

  clutter_actor_set_reactive (actor, TRUE);
  clutter_actor_set_clip_to_allocation (actor, TRUE);
  g_signal_connect (actor, "event", G_CALLBACK (on_bar_event), bar);
  /* Above the surfaces, below the resize handles. */
  clutter_actor_insert_child_at_index (parent, actor,
                                       MIN (1, clutter_actor_get_n_children (parent)));
  g_object_set_data_full (G_OBJECT (actor), BAR_QUARK, bar, g_free);
  g_signal_connect (actor, "destroy", G_CALLBACK (on_bar_destroyed), bar);
  g_object_set_data (G_OBJECT (window_actor), BAR_QUARK, actor);

  return actor;
}

static void
bar_layout (Bar        *bar,
            MetaWindow *window,
            const Fill *fill,
            int         width)
{
  int size = CLAMP (manager->height - 6, 8, 24);
  const char *title = meta_window_get_title (window);
  int left = MARGIN, right = MARGIN, avail, i;
  float title_width, title_height, x;

  for (i = 0; i < bar->n_left; i++)
    left += button_layout (bar->left[i], window, fill, left, size);

  /* The right group is placed from the edge inwards. */
  for (i = bar->n_right - 1; i >= 0; i--)
    {
      int taken = button_layout (bar->right[i], window, fill,
                                 width - right - size, size);

      right += taken;
    }

  clutter_text_set_text (CLUTTER_TEXT (bar->title), title ? title : "");
  clutter_text_set_color (CLUTTER_TEXT (bar->title), &fill->text);

  avail = MAX (width - left - right, 0);
  clutter_actor_set_width (bar->title, -1);
  clutter_actor_get_preferred_width (bar->title, -1, NULL, &title_width);
  clutter_actor_get_preferred_height (bar->title, -1, NULL, &title_height);
  title_width = MIN (title_width, avail);
  /* Centred on the window, unless the buttons are in the way. */
  x = CLAMP ((width - title_width) / 2.0f, left,
             MAX (left, width - right - title_width));
  clutter_actor_set_position (bar->title, floorf (x),
                              floorf ((manager->height - title_height) / 2.0f));
  clutter_actor_set_size (bar->title, title_width, title_height);
}

static void
sync_bar (MetaWindowActor *window_actor)
{
  MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
  ClutterActor *actor = g_object_get_data (G_OBJECT (window_actor), BAR_QUARK);
  MtkRectangle frame, buffer;
  const Fill *fill;
  float scale;
  Bar *bar;
  int height;

  if (!manager || !window)
    return;

  height = meta_window_get_decoration_height (window);
  if (height <= 0 || meta_window_is_fullscreen (window))
    {
      if (actor)
        clutter_actor_destroy (actor);
      return;
    }

  if (!actor)
    actor = bar_new (window_actor);
  bar = g_object_get_data (G_OBJECT (actor), BAR_QUARK);

  meta_window_get_frame_rect (window, &frame);
  meta_window_get_buffer_rect (window, &buffer);
  clutter_actor_set_position (actor, frame.x - buffer.x, frame.y - buffer.y);
  clutter_actor_set_size (actor, frame.width, height);

  fill = meta_window_appears_focused (window) ? &manager->focused
                                              : &manager->unfocused;
  meta_titlebar_actor_set_fill (META_TITLEBAR_ACTOR (actor), fill,
                                manager->vertical);

  scale = (float) height / manager->height;
  clutter_actor_set_scale (bar->content, scale, scale);
  bar_layout (bar, window, fill, (int) (frame.width / scale));
}

static void
on_geometry_changed (MetaWindow      *window,
                     MetaWindowActor *window_actor)
{
  sync_bar (window_actor);
}

/* Focus and title. */
static void
on_focus_changed (MetaWindow      *window,
                  GParamSpec      *pspec,
                  MetaWindowActor *window_actor)
{
  sync_bar (window_actor);
}

void
meta_titlebar_window_mapped (MetaWindowActor *window_actor)
{
  MetaWindow *window = meta_window_actor_get_meta_window (window_actor);

  if (meta_window_get_client_type (window) != META_WINDOW_CLIENT_TYPE_WAYLAND)
    return;

  /* Also with "ssd" off, a reload can turn it on. */
  meta_titlebar_update (window);

  g_signal_connect_object (window, "size-changed",
                           G_CALLBACK (on_geometry_changed), window_actor, 0);
  g_signal_connect_object (window, "position-changed",
                           G_CALLBACK (on_geometry_changed), window_actor, 0);
  g_signal_connect_object (window, "notify::appears-focused",
                           G_CALLBACK (on_focus_changed), window_actor, 0);
  g_signal_connect_object (window, "notify::title",
                           G_CALLBACK (on_focus_changed), window_actor, 0);
  sync_bar (window_actor);
}

void
meta_titlebar_window_reload (MetaWindowActor *window_actor)
{
  ClutterActor *actor = g_object_get_data (G_OBJECT (window_actor), BAR_QUARK);

  /* Buttons, font and colours are only picked up by a new bar. */
  if (actor)
    clutter_actor_destroy (actor);
  sync_bar (window_actor);
}

/* ---- eligibility ---- */

static gboolean
wants_titlebar (MetaWindow *window)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();
  MetaLayoutPlacement placement = META_LAYOUT_PLACEMENT_FLOATING;

  if (!manager->enabled || !meta_xdg_decoration_window_is_ssd (window))
    return FALSE;

  if (layout)
    placement = meta_layout_manager_window_placement (layout, window);

  /* The tab bar of a stack already shows the titles. */
  if (placement == META_LAYOUT_PLACEMENT_STACKED)
    return FALSE;
  if (meta_window_is_maximized (window))
    return manager->maximized;

  return placement == META_LAYOUT_PLACEMENT_TILED ? manager->tiled
                                                  : manager->floating;
}

void
meta_titlebar_update (MetaWindow *window)
{
  if (!manager ||
      meta_window_get_client_type (window) != META_WINDOW_CLIENT_TYPE_WAYLAND)
    return;

  /* Fullscreen is left to the core, which reserves nothing then. */
  meta_window_set_decoration_height (window,
                                     wants_titlebar (window)
                                       ? manager->height : 0);
}

static void
on_maximized_changed (MetaWindow *window)
{
  meta_titlebar_update (window);
}

static void
on_window_created (MetaDisplay *display,
                   MetaWindow  *window,
                   gpointer     user_data)
{
  g_signal_connect (window, "notify::maximized-horizontally",
                    G_CALLBACK (on_maximized_changed), NULL);
  g_signal_connect (window, "notify::maximized-vertically",
                    G_CALLBACK (on_maximized_changed), NULL);

  /* A toplevel that was unmapped and mapped again keeps its decoration
   * object but is a new window. */
  meta_titlebar_update (window);
}

static void
on_plugin_event (MetaPluginEventType type,
                 gpointer            user_data)
{
  MetaTitlebar *titlebar = user_data;
  g_autoptr (GList) windows = NULL;
  GList *l;

  if (type != META_PLUGIN_EVENT_LAYOUT_CHANGED)
    return;

  windows = meta_display_list_all_windows (titlebar->display);
  for (l = windows; l; l = l->next)
    meta_titlebar_update (l->data);
}

/* ---- config ---- */

static void
get_bool (JsonObject *obj,
          const char *path,
          const char *key,
          gboolean   *out)
{
  JsonNode *node = json_object_get_member (obj, key);

  if (!node)
    return;

  if (JSON_NODE_HOLDS_VALUE (node) &&
      json_node_get_value_type (node) == G_TYPE_BOOLEAN)
    *out = json_node_get_boolean (node);
  else
    g_warning ("%s: titlebar \"%s\" must be a boolean", path, key);
}

static const char *
get_string (JsonObject *obj,
            const char *path,
            const char *key)
{
  JsonNode *node = json_object_get_member (obj, key);

  if (!node)
    return NULL;

  if (JSON_NODE_HOLDS_VALUE (node) &&
      json_node_get_value_type (node) == G_TYPE_STRING)
    return json_node_get_string (node);

  g_warning ("%s: titlebar \"%s\" must be a string", path, key);
  return NULL;
}

static gboolean
get_color (JsonObject *obj,
           const char *path,
           const char *key,
           CoglColor  *out)
{
  const char *value = get_string (obj, path, key);
  CoglColor color;

  if (!value)
    return FALSE;

  if (value[0] != '#' || !cogl_color_from_string (&color, value))
    {
      g_warning ("%s: invalid titlebar %s '%s'", path, key, value);
      return FALSE;
    }

  *out = color;
  return TRUE;
}

/* "minimize:close,maximize": before the colon on the left, after it on the
 * right, as in org.gnome.desktop.wm.preferences button-layout. */
static void
parse_buttons (MetaTitlebar *titlebar,
               const char   *path,
               const char   *value)
{
  static const char *names[] = { "minimize", "maximize", "close" };
  g_auto (GStrv) sides = g_strsplit (value, ":", 2);
  gboolean used[N_BUTTON_KINDS] = { 0 };
  int side;

  titlebar->left.n = titlebar->right.n = 0;
  for (side = 0; side < 2 && sides[0] && (side == 0 || sides[1]); side++)
    {
      ButtonList *list = side == 0 ? &titlebar->left : &titlebar->right;
      g_auto (GStrv) items = g_strsplit (sides[side], ",", -1);
      int i, kind;

      for (i = 0; items[i]; i++)
        {
          if (!*items[i])
            continue;
          for (kind = 0; kind < N_BUTTON_KINDS; kind++)
            {
              if (g_str_equal (items[i], names[kind]))
                break;
            }
          if (kind == N_BUTTON_KINDS || used[kind])
            {
              g_warning ("%s: unknown or repeated titlebar button '%s'",
                         path, items[i]);
              continue;
            }
          used[kind] = TRUE;
          list->kind[list->n++] = kind;
        }
    }
}

static CoglColor
mix_colors (const CoglColor *a,
            const CoglColor *b)
{
  return (CoglColor) COGL_COLOR_INIT ((a->red + b->red) / 2,
                                      (a->green + b->green) / 2,
                                      (a->blue + b->blue) / 2,
                                      a->alpha);
}

/* The header bar colours of the GTK theme; names without one keep the
 * default. */
static void
load_gtk_colors (MetaTitlebar *titlebar)
{
  g_autoptr (GHashTable) colors = meta_gtk_colors_load ();
  CoglColor text_unfocused;
  gboolean has_bg, has_text;

  /* libadwaita names first, then those of GTK 3 themes. */
  has_bg = meta_gtk_colors_lookup (colors, "headerbar_bg_color",
                                   &titlebar->focused.color) ||
           meta_gtk_colors_lookup (colors, "theme_bg_color",
                                   &titlebar->focused.color);
  has_text = meta_gtk_colors_lookup (colors, "headerbar_fg_color",
                                     &titlebar->focused.text) ||
             meta_gtk_colors_lookup (colors, "theme_fg_color",
                                     &titlebar->focused.text);

  if (!meta_gtk_colors_lookup (colors, "headerbar_backdrop_color",
                               &titlebar->unfocused.color) &&
      !meta_gtk_colors_lookup (colors, "theme_unfocused_bg_color",
                               &titlebar->unfocused.color) &&
      has_bg)
    titlebar->unfocused.color = titlebar->focused.color;

  /* Dimmed: themes often give focused and unfocused the same colours, and
   * the title is then all that shows the focus. */
  text_unfocused = titlebar->focused.text;
  if (meta_gtk_colors_lookup (colors, "theme_unfocused_fg_color",
                              &text_unfocused) ||
      has_text)
    titlebar->unfocused.text = mix_colors (&text_unfocused,
                                           &titlebar->unfocused.color);
}

/* The vocabulary of "background": color, and color2 with a shading. */
static void
config_load (MetaTitlebar *titlebar)
{
  g_autofree char *path = g_build_filename (g_get_user_config_dir (),
                                            "mutterland", "config.json", NULL);
  g_autoptr (JsonParser) parser = json_parser_new ();
  g_autoptr (GError) error = NULL;
  const char *shading;
  gboolean gradient = FALSE;
  JsonNode *root, *node;
  JsonObject *obj;

  titlebar->height = 30;
  titlebar->floating = titlebar->tiled = titlebar->maximized = TRUE;
  titlebar->focused.color = (CoglColor) COGL_COLOR_INIT (0x3b, 0x42, 0x52, 0xff);
  titlebar->unfocused.color = (CoglColor) COGL_COLOR_INIT (0x2e, 0x34, 0x40, 0xff);
  titlebar->focused.text = (CoglColor) COGL_COLOR_INIT (0xec, 0xef, 0xf4, 0xff);
  titlebar->unfocused.text = (CoglColor) COGL_COLOR_INIT (0x9a, 0xa4, 0xb8, 0xff);
  titlebar->font = g_strdup ("Sans Bold 10");
  parse_buttons (titlebar, path, ":minimize,maximize,close");

  if (!g_file_test (path, G_FILE_TEST_IS_REGULAR))
    return;

  if (!json_parser_load_from_file (parser, path, &error))
    {
      g_warning ("Failed to parse %s: %s", path, error->message);
      return;
    }

  root = json_parser_get_root (parser);
  if (!root || !JSON_NODE_HOLDS_OBJECT (root))
    return;

  node = json_object_get_member (json_node_get_object (root), "ssd");
  if (node)
    {
      if (JSON_NODE_HOLDS_VALUE (node) &&
          json_node_get_value_type (node) == G_TYPE_BOOLEAN)
        {
          titlebar->enabled = json_node_get_boolean (node);
          titlebar->disabled = !titlebar->enabled;
        }
      else
        {
          g_warning ("%s: \"ssd\" must be a boolean", path);
        }
    }

  node = json_object_get_member (json_node_get_object (root), "titlebar");
  if (!node)
    return;

  if (!JSON_NODE_HOLDS_OBJECT (node))
    {
      g_warning ("%s: \"titlebar\" must be an object", path);
      return;
    }
  obj = json_node_get_object (node);

  get_bool (obj, path, "floating", &titlebar->floating);
  get_bool (obj, path, "tiled", &titlebar->tiled);
  get_bool (obj, path, "maximized", &titlebar->maximized);
  get_bool (obj, path, "gtk_colors", &titlebar->gtk_colors);
  /* Before the colour keys, which override the theme. */
  if (titlebar->gtk_colors)
    load_gtk_colors (titlebar);

  node = json_object_get_member (obj, "height");
  if (node)
    {
      gint64 height = JSON_NODE_HOLDS_VALUE (node) &&
                      json_node_get_value_type (node) == G_TYPE_INT64
                        ? json_node_get_int (node) : 0;

      if (height >= 8 && height <= 128)
        titlebar->height = height;
      else
        g_warning ("%s: titlebar \"height\" must be 8 to 128", path);
    }

  if (get_string (obj, path, "buttons"))
    parse_buttons (titlebar, path, get_string (obj, path, "buttons"));
  if (get_string (obj, path, "font"))
    g_set_str (&titlebar->font, get_string (obj, path, "font"));
  get_color (obj, path, "text_color", &titlebar->focused.text);
  get_color (obj, path, "text_color_unfocused", &titlebar->unfocused.text);

  shading = get_string (obj, path, "shading");
  if (shading)
    {
      if (g_str_equal (shading, "vertical"))
        gradient = titlebar->vertical = TRUE;
      else if (g_str_equal (shading, "horizontal"))
        gradient = TRUE;
      else if (!g_str_equal (shading, "solid"))
        g_warning ("%s: invalid titlebar shading '%s'", path, shading);
    }

  get_color (obj, path, "color", &titlebar->focused.color);
  get_color (obj, path, "color_unfocused", &titlebar->unfocused.color);

  if (!gradient ||
      !get_color (obj, path, "color2", &titlebar->focused.color2))
    titlebar->focused.color2 = titlebar->focused.color;
  if (!gradient ||
      !get_color (obj, path, "color2_unfocused", &titlebar->unfocused.color2))
    titlebar->unfocused.color2 = titlebar->unfocused.color;
}

static void
load (MetaTitlebar *titlebar)
{
  config_load (titlebar);
  /* Used when the shading is solid or color2 is not set. */
  if (!titlebar->focused.color2.alpha)
    titlebar->focused.color2 = titlebar->focused.color;
  if (!titlebar->unfocused.color2.alpha)
    titlebar->unfocused.color2 = titlebar->unfocused.color;
}

gboolean
meta_titlebar_enabled (void)
{
  return manager && manager->enabled;
}

gboolean
meta_titlebar_ssd_disabled (void)
{
  return manager && manager->disabled;
}

void
meta_titlebar_reload (MetaTitlebar *titlebar)
{
  MetaTitlebar fresh = {
    .display = titlebar->display,
    .window_created_id = titlebar->window_created_id,
    .events_id = titlebar->events_id,
  };

  g_free (titlebar->font);
  *titlebar = fresh;
  load (titlebar);
}

gboolean
meta_titlebar_uses_gtk_colors (void)
{
  return manager && manager->gtk_colors;
}

MetaTitlebar *
meta_titlebar_new (MetaPlugin *plugin)
{
  MetaTitlebar *titlebar = g_new0 (MetaTitlebar, 1);

  titlebar->display = meta_plugin_get_display (plugin);
  load (titlebar);

  manager = titlebar;

  titlebar->window_created_id =
    g_signal_connect (titlebar->display, "window-created",
                      G_CALLBACK (on_window_created), NULL);
  titlebar->events_id =
    meta_plugin_events_connect (on_plugin_event, titlebar);

  return titlebar;
}

void
meta_titlebar_free (MetaTitlebar *titlebar)
{
  if (!titlebar)
    return;

  g_clear_signal_handler (&titlebar->window_created_id, titlebar->display);
  if (titlebar->events_id)
    meta_plugin_events_disconnect (titlebar->events_id);
  if (manager == titlebar)
    manager = NULL;
  g_free (titlebar->font);
  g_free (titlebar);
}
