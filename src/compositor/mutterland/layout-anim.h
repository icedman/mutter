/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#pragma once

#include <clutter/clutter.h>
#include <json-glib/json-glib.h>

/* Small animation helper, see agents/ANIMATION.md.
 *
 * Animations are cosmetic: callers apply their real state first. When
 * animations are disabled the final property values are set immediately and
 * the done callback runs synchronously with finished == TRUE. */

typedef void (*LayoutAnimDone) (ClutterActor *actor,
                                gboolean      finished,
                                gpointer      user_data);

/* Reads the "animations" object of the config root ("enabled", "duration",
 * "workspace_min", "workspace_max"). Safe with NULL. The environment
 * variable MUTTER_DEBUG_DISABLE_ANIMATIONS=1 always wins. */
void     layout_anim_configure   (JsonObject *config_root);

gboolean layout_anim_enabled     (void);
void     layout_anim_set_enabled (gboolean enabled);

/* Default duration (ms) for simple effects, and the slide clamp. */
unsigned int layout_anim_duration      (void);
unsigned int layout_anim_slide_min     (void);
unsigned int layout_anim_slide_max     (void);

/* Spring mode ("animations.spring"): when enabled, transitions started by
 * layout_anim_actor_to() use a damped-spring progress curve instead of the
 * easing mode, and layout_anim_spring_duration() is the settle time callers
 * use for geometry changes. */
gboolean     layout_anim_spring_enabled  (void);
unsigned int layout_anim_spring_duration (void);

/* The spring is used only for window create, destroy, orientation change and
 * resize. layout_anim_spring_enabled() is TRUE only while a caller has opened
 * the gate with this; everything else (focus, workspace changes, slides) keeps
 * the plain easing. Close it again right after starting the animations. */
void         layout_anim_spring_allow    (gboolean allow);

/* Animate properties of @actor from their *current* value to the given ones
 * (NULL-terminated name/value list, as for g_object_set()). A running
 * animation of the same first property is replaced; its callback then runs
 * with finished == FALSE. @done may be NULL and is never called after the
 * actor has been destroyed. */
void layout_anim_actor_to (ClutterActor        *actor,
                           ClutterAnimationMode mode,
                           unsigned int         duration,
                           LayoutAnimDone       done,
                           gpointer             user_data,
                           const char          *first_property,
                           ...) G_GNUC_NULL_TERMINATED;

/* Drop running transitions of @actor, leaving it at its current value. */
void layout_anim_actor_stop (ClutterActor *actor);

/* While TRUE, spring transitions started by this module are critically
 * damped at least (no overshoot). For motion that must not leave its bounds,
 * such as workspace slide panels. Reset it to FALSE afterwards. */
void layout_anim_spring_no_overshoot (gboolean no_overshoot);

/* Give an already started transition of @property the spring curve (no-op
 * when spring mode or animations are off). For callers that start their own
 * transitions. */
void layout_anim_apply_spring (ClutterActor *actor,
                               const char   *property);
