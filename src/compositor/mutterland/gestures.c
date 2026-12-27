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

#include "compositor/mutterland/gestures.h"
#include "compositor/mutterland/session-lock.h"

#include "clutter/clutter.h"
#include "compositor/mutterland/commands.h"
#include "compositor/mutterland/plugin-config.h"
#include "compositor/mutterland/workspace-grab.h"
#include "meta/display.h"
#include "meta/meta-backend.h"
#include "meta/meta-context.h"

/* "swipes": [{ "fingers": 3, "direction": "left|right|up|down", "command": "focusMonitorRight" }]
 * direction is the direction the fingers move. */
#define MAX_SWIPES 16

typedef struct
{
  guint fingers;
  int dx, dy;   /* unit direction */
  char *command;
} SwipeBinding;

#define VEL_SAMPLES 6
/* Travel before a swipe that could be a drag or a command is told apart. */
#define SHARED_DECIDE_DISTANCE 16.0

typedef struct
{
  gboolean enabled;
  guint fingers;
  gboolean natural;      /* content follows the fingers */
  double begin_distance; /* px of horizontal travel before the grab starts */
  double threshold;      /* minimum travel in px to commit ... */
  double threshold_percent; /* ... or this % of the screen width */
  double flick_velocity;    /* px/ms at release that commits regardless of travel */
  SwipeBinding swipes[MAX_SWIPES];
  guint n_swipes;
} GestureConfig;

struct _MetaGestures
{
  MetaPlugin *plugin;
  ClutterActor *stage;
  gulong handler_id;
  GestureConfig config;

  guint fingers;
  gboolean swallow; /* whole gesture is ours; clients never see it */
  double ax, ay;   /* motion before the grab begins */
  gboolean grabbing;
  gboolean vertical; /* the running grab follows y instead of x */
  double fx;       /* motion since the grab began, along the slide axis */
  double samples_dx[VEL_SAMPLES]; /* recent offset deltas with event times (ms) */
  guint32 samples_t[VEL_SAMPLES];
  guint n_samples;
  double bx, by;   /* total motion of a command swipe */
  gboolean crosswise; /* drag fingers, but moving across the workspaces: a command */
};

static void
config_defaults (GestureConfig *c)
{
  c->enabled = TRUE;
  c->fingers = 4;
  c->natural = TRUE;
  c->begin_distance = 8;
  c->threshold = 100;
  c->threshold_percent = 10;
  c->flick_velocity = 2;
}

static void
get_number (JsonObject *obj,
            const char *key,
            double      min,
            double      max,
            double     *out)
{
  JsonNode *node;
  double v;

  if (!json_object_has_member (obj, key))
    return;

  node = json_object_get_member (obj, key);
  if (!JSON_NODE_HOLDS_VALUE (node) ||
      (json_node_get_value_type (node) != G_TYPE_DOUBLE &&
       json_node_get_value_type (node) != G_TYPE_INT64))
    {
      g_warning ("gestures.%s must be a number", key);
      return;
    }

  v = json_node_get_double (node);
  if (v < min || v > max)
    {
      g_warning ("gestures.%s must be between %g and %g", key, min, max);
      return;
    }
  *out = v;
}

static void
get_bool (JsonObject *obj,
          const char *key,
          gboolean   *out)
{
  JsonNode *node;

  if (!json_object_has_member (obj, key))
    return;

  node = json_object_get_member (obj, key);
  if (!JSON_NODE_HOLDS_VALUE (node) ||
      json_node_get_value_type (node) != G_TYPE_BOOLEAN)
    {
      g_warning ("gestures.%s must be a boolean", key);
      return;
    }
  *out = json_node_get_boolean (node);
}

static void
config_load (GestureConfig *c)
{
  g_autoptr (JsonParser) parser = meta_plugin_config_load ();
  JsonObject *root, *obj;
  JsonNode *node;
  double fingers;

  config_defaults (c);

  if (!parser)
    return;

  root = json_node_get_object (json_parser_get_root (parser));
  if (!json_object_has_member (root, "gestures"))
    return;

  node = json_object_get_member (root, "gestures");
  if (!JSON_NODE_HOLDS_OBJECT (node))
    {
      g_warning ("'gestures' must be an object");
      return;
    }
  obj = json_node_get_object (node);

  get_bool (obj, "enabled", &c->enabled);
  get_bool (obj, "natural_scroll", &c->natural);
  get_number (obj, "begin_distance", 0, 1000, &c->begin_distance);
  get_number (obj, "threshold", 0, 10000, &c->threshold);
  get_number (obj, "threshold_percent", 0, 100, &c->threshold_percent);
  get_number (obj, "flick_velocity", 0.1, 100, &c->flick_velocity);

  fingers = c->fingers;
  get_number (obj, "fingers", 3, 5, &fingers);
  c->fingers = (guint) fingers;

  if (json_object_has_member (obj, "swipes"))
    {
      JsonNode *sn = json_object_get_member (obj, "swipes");
      JsonArray *arr;
      guint i;

      if (!JSON_NODE_HOLDS_ARRAY (sn))
        {
          g_warning ("'gestures.swipes' must be an array");
          return;
        }

      arr = json_node_get_array (sn);
      for (i = 0; i < json_array_get_length (arr) && c->n_swipes < MAX_SWIPES; i++)
        {
          JsonObject *o;
          const char *dir, *cmd;
          SwipeBinding *b;
          double f = 0;

          if (!JSON_NODE_HOLDS_OBJECT (json_array_get_element (arr, i)))
            continue;

          o = json_array_get_object_element (arr, i);
          dir = json_object_get_string_member_with_default (o, "direction", "");
          cmd = json_object_get_string_member_with_default (o, "command", "");
          get_number (o, "fingers", 3, 5, &f);
          b = &c->swipes[c->n_swipes];

          if (f == 0 || !*cmd || !meta_commands_is_known (cmd))
            {
              g_warning ("gestures.swipes[%u]: needs fingers (3-5), a direction and a known command", i);
              continue;
            }

          if (g_str_equal (dir, "left"))
            b->dx = -1, b->dy = 0;
          else if (g_str_equal (dir, "right"))
            b->dx = 1, b->dy = 0;
          else if (g_str_equal (dir, "up"))
            b->dx = 0, b->dy = -1;
          else if (g_str_equal (dir, "down"))
            b->dx = 0, b->dy = 1;
          else
            {
              g_warning ("gestures.swipes[%u]: invalid direction '%s'", i, dir);
              continue;
            }

          b->fingers = (guint) f;
          b->command = g_strdup (cmd);
          c->n_swipes++;
        }
    }
}

static gboolean
has_swipe_for (GestureConfig *c,
               guint          fingers)
{
  guint i;

  for (i = 0; i < c->n_swipes; i++)
    {
      if (c->swipes[i].fingers == fingers)
        return TRUE;
    }
  return FALSE;
}

static double
offset_for (MetaGestures *self)
{
  return self->config.natural ? self->fx : -self->fx;
}

static void
swipe_begin (MetaGestures *self,
             guint         fingers)
{
  self->fingers = fingers;
  self->swallow = fingers == self->config.fingers ||
                  has_swipe_for (&self->config, fingers);
  self->ax = self->ay = 0;
  self->bx = self->by = 0;
  self->fx = 0;
  self->crosswise = FALSE;
  self->n_samples = 0;
}

/* Remember the last few offset deltas with their times. */
static void
add_sample (MetaGestures *self,
            double        dx,
            guint32       time)
{
  double d = self->config.natural ? dx : -dx;

  if (self->n_samples == VEL_SAMPLES)
    {
      memmove (self->samples_dx, self->samples_dx + 1, (VEL_SAMPLES - 1) * sizeof (double));
      memmove (self->samples_t, self->samples_t + 1, (VEL_SAMPLES - 1) * sizeof (guint32));
      self->n_samples--;
    }
  self->samples_dx[self->n_samples] = d;
  self->samples_t[self->n_samples] = time;
  self->n_samples++;
}

/* Signed velocity (px/ms, along the offset) over the last ~100 ms. */
static double
current_velocity (MetaGestures *self)
{
  guint newest, i, oldest;
  double sum = 0;
  guint32 dt;

  if (self->n_samples < 2)
    return 0;

  newest = self->n_samples - 1;
  oldest = newest;
  while (oldest > 0 && self->samples_t[newest] - self->samples_t[oldest - 1] <= 100)
    oldest--;
  if (oldest == newest)
    oldest = newest - 1;

  /* deltas after the oldest sample happened within (t_oldest, t_newest] */
  for (i = oldest + 1; i <= newest; i++)
    sum += self->samples_dx[i];

  dt = self->samples_t[newest] - self->samples_t[oldest];
  return dt > 0 ? sum / dt : 0;
}

static gboolean
swipe_update (MetaGestures *self,
              double        dx,
              double        dy,
              guint32       time)
{
  double along, across;
  gboolean shared;

  if (self->grabbing)
    {
      double d = self->vertical ? dy : dx;

      self->fx += d;
      add_sample (self, d, time);
      meta_default_plugin_grab_update (self->plugin, (float) offset_for (self));
      return TRUE;
    }

  self->bx += dx;
  self->by += dy;
  if (self->fingers != self->config.fingers || self->crosswise)
    return FALSE;

  self->ax += dx;
  self->ay += dy;

  self->vertical = meta_default_plugin_grab_is_vertical (self->plugin);
  along = self->vertical ? self->ay : self->ax;
  across = self->vertical ? self->ax : self->ay;

  /* With swipe commands on the same fingers, the first real motion settles
   * which one this is: the drag owns the workspace axis, the commands the
   * other. */
  shared = has_swipe_for (&self->config, self->fingers);
  if (shared &&
      hypot (along, across) < MAX (self->config.begin_distance,
                                   SHARED_DECIDE_DISTANCE))
    return FALSE;
  if (shared && fabs (across) >= fabs (along))
    {
      self->crosswise = TRUE;
      return FALSE;
    }

  if (fabs (along) >= self->config.begin_distance &&
      fabs (along) > fabs (across) &&
      meta_default_plugin_grab_begin (self->plugin))
    {
      self->grabbing = TRUE;
      self->fx = along;
      add_sample (self, self->vertical ? dy : dx, time);
      meta_default_plugin_grab_update (self->plugin, (float) offset_for (self));
      return TRUE;
    }

  return FALSE;
}

static gboolean
swipe_end (MetaGestures *self,
           gboolean      cancelled)
{
  MetaDisplay *display;
  int width, height;
  double threshold, travel, off, velocity = 0, aligned = 0;
  int direction = 0;

  if (!self->grabbing)
    {
      if (!cancelled &&
          (self->fingers != self->config.fingers || self->crosswise) &&
          has_swipe_for (&self->config, self->fingers))
        {
          double ax = fabs (self->bx), ay = fabs (self->by);
          int dx = 0, dy = 0;
          guint i;

          meta_display_get_size (meta_plugin_get_display (self->plugin), &width, &height);
          /* A command swipe on the drag fingers must end up crosswise too,
           * not turn onto the workspace axis. */
          if (self->crosswise && (self->vertical ? ay >= ax : ax >= ay))
            return FALSE;

          if (MAX (ax, ay) >= MAX (self->config.threshold,
                                   width * self->config.threshold_percent / 100.0))
            {
              if (ax > ay)
                dx = self->bx > 0 ? 1 : -1;
              else
                dy = self->by > 0 ? 1 : -1;

              for (i = 0; i < self->config.n_swipes; i++)
                {
                  SwipeBinding *b = &self->config.swipes[i];

                  if (b->fingers == self->fingers && b->dx == dx && b->dy == dy)
                    {
                      meta_commands_dispatch (self->plugin, b->command);
                      break;
                    }
                }
            }
        }
      return FALSE;
    }
  self->grabbing = FALSE;

  display = meta_plugin_get_display (self->plugin);
  meta_display_get_size (display, &width, &height);

  threshold = MAX (self->config.threshold,
                   (self->vertical ? height : width) *
                   self->config.threshold_percent / 100.0);
  off = offset_for (self);
  travel = fabs (off);
  velocity = current_velocity (self);
  aligned = off >= 0 ? velocity : -velocity; /* > 0: still moving the way it was dragged */

  /* Commit when dragged far enough unless flung back, or when flicked
   * forward. Cancel (or flick back) returns the windows. */
  if (!cancelled && travel > 0 &&
      ((travel >= threshold && aligned > -self->config.flick_velocity) ||
       aligned >= self->config.flick_velocity))
    direction = off > 0 ? -1 : 1;

  meta_default_plugin_grab_end (self->plugin, direction,
                                direction != 0 && aligned > 0 ? (float) aligned : 0.f);
  return TRUE;
}

static gboolean
phase_is_final (ClutterEvent *event)
{
  ClutterTouchpadGesturePhase phase = clutter_event_get_gesture_phase (event);

  return phase == CLUTTER_TOUCHPAD_GESTURE_PHASE_END ||
         phase == CLUTTER_TOUCHPAD_GESTURE_PHASE_CANCEL;
}

static gboolean
on_captured_event (ClutterActor *actor,
                   ClutterEvent *event,
                   MetaGestures *self)
{
  double dx, dy;
  gboolean handled = FALSE;

  if (clutter_event_type (event) != CLUTTER_TOUCHPAD_SWIPE)
    return CLUTTER_EVENT_PROPAGATE;

  /* No compositor gestures while the session is locked. */
  if (meta_session_lock_is_active ())
    return CLUTTER_EVENT_PROPAGATE;

  switch (clutter_event_get_gesture_phase (event))
    {
    case CLUTTER_TOUCHPAD_GESTURE_PHASE_BEGIN:
      swipe_begin (self, clutter_event_get_touchpad_gesture_finger_count (event));
      break;
    case CLUTTER_TOUCHPAD_GESTURE_PHASE_UPDATE:
      clutter_event_get_gesture_motion_delta (event, &dx, &dy);
      swipe_update (self, dx, dy, clutter_event_get_time (event));
      break;
    case CLUTTER_TOUCHPAD_GESTURE_PHASE_END:
      swipe_end (self, FALSE);
      break;
    case CLUTTER_TOUCHPAD_GESTURE_PHASE_CANCEL:
      swipe_end (self, TRUE);
      break;
    }

  handled = self->swallow;
  if (phase_is_final (event))
    self->swallow = FALSE;

  return handled ? CLUTTER_EVENT_STOP : CLUTTER_EVENT_PROPAGATE;
}

MetaGestures *
meta_gestures_new (MetaPlugin *plugin)
{
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaContext *context = meta_display_get_context (display);
  MetaBackend *backend = meta_context_get_backend (context);
  MetaGestures *self;

  self = g_new0 (MetaGestures, 1);
  self->plugin = plugin;
  config_load (&self->config);

  if (!self->config.enabled)
    {
      meta_gestures_free (self);
      return NULL;
    }

  self->stage = meta_backend_get_stage (backend);
  g_object_add_weak_pointer (G_OBJECT (self->stage), (gpointer *) &self->stage);
  self->handler_id = g_signal_connect (self->stage, "captured-event::touchpad",
                                       G_CALLBACK (on_captured_event), self);
  return self;
}

void
meta_gestures_free (MetaGestures *self)
{
  guint i;

  if (!self)
    return;

  for (i = 0; i < self->config.n_swipes; i++)
    g_free (self->config.swipes[i].command);

  if (self->stage)
    {
      g_clear_signal_handler (&self->handler_id, self->stage);
      g_object_remove_weak_pointer (G_OBJECT (self->stage),
                                    (gpointer *) &self->stage);
    }

  g_free (self);
}
