/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/layout-anim.h"

#include <stdarg.h>
#include <stdlib.h>

static gboolean anim_enabled = TRUE;
static unsigned int anim_duration = 200;
static unsigned int slide_min = 100;
static unsigned int slide_max = 350;

typedef struct
{
  GWeakRef       actor;
  LayoutAnimDone done;
  gpointer       user_data;
} AnimData;

static void
anim_data_free (AnimData *data)
{
  g_weak_ref_clear (&data->actor);
  g_free (data);
}

static gboolean
env_disabled (void)
{
  return g_strcmp0 (g_getenv ("MUTTER_DEBUG_DISABLE_ANIMATIONS"), "1") == 0;
}

void
layout_anim_configure (JsonObject *root)
{
  JsonObject *cfg;
  int v;

  anim_enabled = TRUE;
  anim_duration = 200;
  slide_min = 100;
  slide_max = 350;

  if (!root || !json_object_has_member (root, "animations") ||
      !JSON_NODE_HOLDS_OBJECT (json_object_get_member (root, "animations")))
    return;

  cfg = json_object_get_object_member (root, "animations");
  anim_enabled = json_object_get_boolean_member_with_default (cfg, "enabled", TRUE);

  v = json_object_get_int_member_with_default (cfg, "duration", 200);
  anim_duration = CLAMP (v, 0, 2000);
  v = json_object_get_int_member_with_default (cfg, "workspace_min", 100);
  slide_min = CLAMP (v, 0, 2000);
  v = json_object_get_int_member_with_default (cfg, "workspace_max", 350);
  slide_max = CLAMP (v, (int) slide_min, 2000);
}

gboolean
layout_anim_enabled (void)
{
  return anim_enabled && !env_disabled ();
}

void
layout_anim_set_enabled (gboolean enabled)
{
  anim_enabled = enabled;
}

unsigned int
layout_anim_duration (void)
{
  return anim_duration;
}

unsigned int
layout_anim_slide_min (void)
{
  return slide_min;
}

unsigned int
layout_anim_slide_max (void)
{
  return slide_max;
}

static void
on_transition_stopped (ClutterTimeline *timeline,
                       gboolean         is_finished,
                       AnimData        *data)
{
  g_autoptr (ClutterActor) actor = g_weak_ref_get (&data->actor);

  if (actor && data->done)
    data->done (actor, is_finished, data->user_data);
}

void
layout_anim_actor_to (ClutterActor        *actor,
                      ClutterAnimationMode mode,
                      unsigned int         duration,
                      LayoutAnimDone       done,
                      gpointer             user_data,
                      const char          *first_property,
                      ...)
{
  ClutterTransition *transition;
  gboolean animate = layout_anim_enabled () && duration > 0;
  va_list args;

  g_return_if_fail (CLUTTER_IS_ACTOR (actor));
  g_return_if_fail (first_property != NULL);

  clutter_actor_save_easing_state (actor);
  clutter_actor_set_easing_mode (actor, mode);
  clutter_actor_set_easing_duration (actor, animate ? duration : 0);

  va_start (args, first_property);
  g_object_set_valist (G_OBJECT (actor), first_property, args);
  va_end (args);

  transition = animate ? clutter_actor_get_transition (actor, first_property) : NULL;
  clutter_actor_restore_easing_state (actor);

  if (!transition)
    {
      /* Disabled, zero duration, or nothing to change: already final. */
      if (done)
        done (actor, TRUE, user_data);
      return;
    }

  if (done)
    {
      AnimData *data = g_new0 (AnimData, 1);

      g_weak_ref_init (&data->actor, actor);
      data->done = done;
      data->user_data = user_data;
      g_signal_connect_data (CLUTTER_TIMELINE (transition), "stopped",
                             G_CALLBACK (on_transition_stopped), data,
                             (GClosureNotify) anim_data_free, 0);
    }
}

void
layout_anim_actor_stop (ClutterActor *actor)
{
  g_return_if_fail (CLUTTER_IS_ACTOR (actor));

  clutter_actor_remove_all_transitions (actor);
}
