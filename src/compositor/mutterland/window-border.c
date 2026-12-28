/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * Rounded border decoration: a ClutterOffscreenEffect on the window actor
 * that clips the window content to a rounded rectangle and paints a ring of
 * `thickness` inside the window's frame rect.
 */

#include "config.h"

#include "compositor/mutterland/window-border.h"

#include <math.h>
#include <json-glib/json-glib.h>
#include <stdio.h>

#include "compositor/mutterland/titlebar.h"
#include "compositor/mutterland/window-behavior.h"
#include "compositor/mutterland/xdg-decoration.h"
#include "meta/compositor.h"
#include "meta/display.h"
#include "meta/meta-later.h"
#include "meta/window.h"

#define BORDER_EFFECT_NAME "meta-window-border"
#define RELAYOUT_PENDING "-meta-window-border-relayout"

static const char *border_glsl_declarations =
  "uniform vec2 border_tex_size;\n"
  "uniform vec4 border_frame;\n"      /* x, y, w, h in texture px */
  "uniform vec2 border_params;\n"     /* thickness, radius in texture px */
  "uniform vec4 border_color;\n"      /* premultiplied */
  "float border_sd_round_box (vec2 p, vec2 half_size, float r)\n"
  "{\n"
  "  vec2 q = abs (p) - half_size + r;\n"
  "  return length (max (q, 0.0)) + min (max (q.x, q.y), 0.0) - r;\n"
  "}\n";

static const char *border_glsl =
  "vec2 uv = cogl_tex_coord_in[0].st;\n"
  "vec4 src = texture2D (cogl_sampler, uv);\n"
  "vec2 half_size = border_frame.zw * 0.5;\n"
  "vec2 p = uv * border_tex_size - (border_frame.xy + half_size);\n"
  "float thick = border_params.x;\n"
  "float rad = min (border_params.y, min (half_size.x, half_size.y));\n"
  "float d_out = border_sd_round_box (p, half_size, rad);\n"
  "float d_in = border_sd_round_box (p, half_size - vec2 (thick),\n"
  "                                  max (rad - thick, 0.0));\n"
  "float outer_cov = clamp (0.5 - d_out, 0.0, 1.0);\n"
  "float inner_cov = clamp (0.5 - d_in, 0.0, 1.0);\n"
  "cogl_texel = src * inner_cov + border_color * (outer_cov - inner_cov);\n";

/* ---- effect ---- */

#define META_TYPE_BORDER_EFFECT (meta_border_effect_get_type ())
G_DECLARE_FINAL_TYPE (MetaBorderEffect, meta_border_effect,
                      META, BORDER_EFFECT, ClutterOffscreenEffect)

struct _MetaBorderEffect
{
  ClutterOffscreenEffect parent;

  CoglPipeline *pipeline;
  MetaBorderStyle style;

  int tex_size_uniform;
  int frame_uniform;
  int params_uniform;
  int color_uniform;
};

G_DEFINE_FINAL_TYPE (MetaBorderEffect, meta_border_effect,
                     CLUTTER_TYPE_OFFSCREEN_EFFECT)

/*
 * Where the offscreen texture starts, relative to @actor. Clutter sizes it from
 * the paint volume, which reaches beyond the actor when something is drawn
 * outside the main surface (client side decorations and shadows in
 * subsurfaces, our titlebar), then pads it (see
 * _clutter_actor_box_enlarge_for_effects).
 */
static void
offscreen_origin (ClutterActor *actor,
                  float        *off_x,
                  float        *off_y)
{
  const ClutterPaintVolume *volume = clutter_actor_get_paint_volume (actor);
  float x = 0.0f, y = 0.0f, w, h;

  if (volume)
    {
      graphene_point3d_t origin;

      clutter_paint_volume_get_origin (volume, &origin);
      x = origin.x;
      y = origin.y;
      w = clutter_paint_volume_get_width (volume);
      h = clutter_paint_volume_get_height (volume);
    }
  else
    {
      clutter_actor_get_size (actor, &w, &h);
    }

  *off_x = (float) (int) (ceilf (x + w + 0.75f) - nearbyintf (w) - 3.0f);
  *off_y = (float) (int) (ceilf (y + h + 0.75f) - nearbyintf (h) - 3.0f);
}

/* Uniforms depend on focus/frame state, so refresh them on every paint:
 * create_pipeline only runs when the offscreen buffer is reallocated. */
static void
update_uniforms (ClutterOffscreenEffect *offscreen_effect,
                 CoglTexture            *texture)
{
  MetaBorderEffect *effect = META_BORDER_EFFECT (offscreen_effect);
  ClutterActor *actor =
    clutter_actor_meta_get_actor (CLUTTER_ACTOR_META (effect));
  MetaWindow *window;
  MtkRectangle frame_rect, buffer_rect;
  float tex_w, tex_h, scale, off_x, off_y;
  const float *rgba;
  float tex_size[2], frame[4], params[2], color[4];

  if (!actor)
    goto out;

  window = meta_window_actor_get_meta_window (META_WINDOW_ACTOR (actor));
  meta_window_get_frame_rect (window, &frame_rect);
  meta_window_get_buffer_rect (window, &buffer_rect);

  tex_w = cogl_texture_get_width (texture);
  tex_h = cogl_texture_get_height (texture);
  /* The offscreen texture is padded by a few px (see
   * _clutter_actor_box_enlarge_for_effects), so tex_w / buffer width is not
   * the scale. The texture origin is the actor origin; use the real scale. */
  scale = ceilf (clutter_actor_get_resource_scale (actor));

  offscreen_origin (actor, &off_x, &off_y);

  tex_size[0] = tex_w;
  tex_size[1] = tex_h;
  frame[0] = (frame_rect.x - buffer_rect.x - off_x) * scale;
  frame[1] = (frame_rect.y - buffer_rect.y - off_y) * scale;
  frame[2] = frame_rect.width * scale;
  frame[3] = frame_rect.height * scale;
  params[0] = effect->style.thickness * scale;
  params[1] = effect->style.radius * scale;

  rgba = meta_window_appears_focused (window) ? effect->style.color
                                              : effect->style.color_unfocused;
  color[0] = rgba[0] * rgba[3];
  color[1] = rgba[1] * rgba[3];
  color[2] = rgba[2] * rgba[3];
  color[3] = rgba[3];

  cogl_pipeline_set_uniform_float (effect->pipeline, effect->tex_size_uniform,
                                   2, 1, tex_size);
  cogl_pipeline_set_uniform_float (effect->pipeline, effect->frame_uniform,
                                   4, 1, frame);
  cogl_pipeline_set_uniform_float (effect->pipeline, effect->params_uniform,
                                   2, 1, params);
  cogl_pipeline_set_uniform_float (effect->pipeline, effect->color_uniform,
                                   4, 1, color);

out:
  return;
}

static CoglPipeline *
meta_border_effect_create_pipeline (ClutterOffscreenEffect *offscreen_effect,
                                    CoglTexture            *texture)
{
  MetaBorderEffect *effect = META_BORDER_EFFECT (offscreen_effect);

  update_uniforms (offscreen_effect, texture);
  cogl_pipeline_set_layer_texture (effect->pipeline, 0, texture);
  return g_object_ref (effect->pipeline);
}

static void
meta_border_effect_paint_target (ClutterOffscreenEffect *offscreen_effect,
                                 ClutterPaintNode       *node,
                                 ClutterPaintContext    *paint_context)
{
  CoglTexture *texture = clutter_offscreen_effect_get_texture (offscreen_effect);
  ClutterOffscreenEffectClass *parent_class =
    CLUTTER_OFFSCREEN_EFFECT_CLASS (meta_border_effect_parent_class);

  if (texture)
    update_uniforms (offscreen_effect, texture);

  parent_class->paint_target (offscreen_effect, node, paint_context);
}

static void
meta_border_effect_dispose (GObject *object)
{
  MetaBorderEffect *effect = META_BORDER_EFFECT (object);

  g_clear_object (&effect->pipeline);

  G_OBJECT_CLASS (meta_border_effect_parent_class)->dispose (object);
}

static void
meta_border_effect_class_init (MetaBorderEffectClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterOffscreenEffectClass *offscreen_class =
    CLUTTER_OFFSCREEN_EFFECT_CLASS (klass);

  object_class->dispose = meta_border_effect_dispose;
  offscreen_class->create_pipeline = meta_border_effect_create_pipeline;
  offscreen_class->paint_target = meta_border_effect_paint_target;
}

static void
meta_border_effect_init (MetaBorderEffect *effect)
{
  static CoglPipelineKey base_key = "meta-window-border-pipeline-private";
  CoglContext *ctx =
    clutter_backend_get_cogl_context (clutter_get_default_backend ());
  CoglPipeline *base;

  base = cogl_context_get_named_pipeline (ctx, &base_key);
  if (G_UNLIKELY (!base))
    {
      CoglSnippet *snippet;

      base = cogl_pipeline_new (ctx);
      cogl_pipeline_set_static_name (base, "MetaBorderEffect (base)");
      cogl_pipeline_set_layer_null_texture (base, 0);
      cogl_pipeline_set_layer_filters (base, 0,
                                       COGL_PIPELINE_FILTER_LINEAR,
                                       COGL_PIPELINE_FILTER_LINEAR);
      cogl_pipeline_set_layer_wrap_mode (base, 0,
                                         COGL_PIPELINE_WRAP_MODE_CLAMP_TO_EDGE);

      snippet = cogl_snippet_new (COGL_SNIPPET_HOOK_TEXTURE_LOOKUP,
                                  border_glsl_declarations, NULL);
      cogl_snippet_set_replace (snippet, border_glsl);
      cogl_pipeline_add_layer_snippet (base, 0, snippet);
      g_object_unref (snippet);

      cogl_context_set_named_pipeline (ctx, &base_key, base);
    }

  effect->pipeline = cogl_pipeline_copy (base);
  effect->tex_size_uniform =
    cogl_pipeline_get_uniform_location (effect->pipeline, "border_tex_size");
  effect->frame_uniform =
    cogl_pipeline_get_uniform_location (effect->pipeline, "border_frame");
  effect->params_uniform =
    cogl_pipeline_get_uniform_location (effect->pipeline, "border_params");
  effect->color_uniform =
    cogl_pipeline_get_uniform_location (effect->pipeline, "border_color");
}

/* ---- eligibility + wiring ---- */

/* Whether @window takes part in decorating at all: a border, resize handles
 * or both. */
static gboolean
window_is_decoratable (MetaWindow            *window,
                       const MetaBorderStyle *style)
{
  /* Titlebar and content are decorated together, dialogs too. */
  if (meta_window_get_decoration_height (window) > 0 &&
      !meta_window_is_fullscreen (window))
    return TRUE;

  if (meta_window_get_client_type (window) != META_WINDOW_CLIENT_TYPE_WAYLAND)
    return FALSE;
  if (meta_window_get_window_type (window) != META_WINDOW_NORMAL)
    return FALSE;
  if (meta_window_get_transient_for (window))
    return FALSE;
  if (meta_window_is_fullscreen (window))
    return FALSE;
  if (style->scope == META_BORDER_SCOPE_SSD &&
      !meta_xdg_decoration_window_is_ssd (window))
    return FALSE;

  return TRUE;
}

/* Whether the border effect is drawn around @window. */
static gboolean
window_has_border (MetaWindow            *window,
                   const MetaBorderStyle *style)
{
  /* "ssd": false leaves decorating to the clients. */
  if (meta_titlebar_ssd_disabled ())
    return FALSE;

  if (!window_is_decoratable (window, style))
    return FALSE;

  /* A titlebar gets its corners rounded even without a ring. */
  if (meta_window_get_decoration_height (window) > 0)
    return style->thickness > 0.0f || style->radius > 0.0f;

  return style->thickness > 0.0f;
}

static GQuark
style_quark (void)
{
  return g_quark_from_static_string ("-meta-window-border-style");
}

static MetaBorderStyle *
get_style_data (MetaWindowActor *window_actor)
{
  return g_object_get_qdata (G_OBJECT (window_actor), style_quark ());
}

/* NULL @style forgets it. */
static void
set_style_data (MetaWindowActor       *window_actor,
                const MetaBorderStyle *style)
{
  g_object_set_qdata_full (G_OBJECT (window_actor), style_quark (),
                           style ? g_memdup2 (style, sizeof (*style)) : NULL,
                           g_free);
}

/* ---- resize handles ----
 *
 * Reactive, transparent actors laid over the border ring (edges and
 * corners). They are picked instead of the client surface, so a press on the
 * ring starts a resize grab and the client never sees it. Without a drawn
 * ring they are the outermost pixel of the window. */

#define DOUBLE_CLICK_MS 400

enum { H_NW, H_N, H_NE, H_W, H_E, H_SW, H_S, H_SE, H_MOVE, N_HANDLES };

static const MetaGrabOp handle_ops[N_HANDLES] = {
  META_GRAB_OP_RESIZING_NW, META_GRAB_OP_RESIZING_N, META_GRAB_OP_RESIZING_NE,
  META_GRAB_OP_RESIZING_W,  META_GRAB_OP_RESIZING_E,
  META_GRAB_OP_RESIZING_SW, META_GRAB_OP_RESIZING_S, META_GRAB_OP_RESIZING_SE,
  META_GRAB_OP_MOVING,
};

/* Shown while hovering; the drag strip keeps the default cursor. */
static const ClutterCursorType handle_cursors[N_HANDLES] = {
  CLUTTER_CURSOR_NW_RESIZE, CLUTTER_CURSOR_N_RESIZE, CLUTTER_CURSOR_NE_RESIZE,
  CLUTTER_CURSOR_W_RESIZE,  CLUTTER_CURSOR_E_RESIZE,
  CLUTTER_CURSOR_SW_RESIZE, CLUTTER_CURSOR_S_RESIZE, CLUTTER_CURSOR_SE_RESIZE,
  CLUTTER_CURSOR_DEFAULT,
};

typedef struct
{
  ClutterActor *handle[N_HANDLES];
} HandleSet;

static GQuark
handles_quark (void)
{
  return g_quark_from_static_string ("-meta-window-border-handles");
}

static void
handle_set_free (HandleSet *set)
{
  int i;

  for (i = 0; i < N_HANDLES; i++)
    {
      if (set->handle[i])
        clutter_actor_destroy (set->handle[i]);
    }
  g_free (set);
}

static gboolean
on_handle_button_press (ClutterActor       *handle,
                        const ClutterEvent *event,
                        MetaWindowActor    *window_actor)
{
  MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
  ClutterBackend *backend = clutter_get_default_backend ();
  ClutterStage *stage = CLUTTER_STAGE (clutter_actor_get_stage (handle));
  ClutterSprite *sprite;
  MetaGrabOp op;

  if (clutter_event_get_button (event) != 1 || !stage)
    return CLUTTER_EVENT_PROPAGATE;

  op = GPOINTER_TO_UINT (g_object_get_data (G_OBJECT (handle), "grab-op"));
  if (op == META_GRAB_OP_MOVING ? !meta_window_allows_move (window)
                                : !meta_window_allows_resize (window))
    return CLUTTER_EVENT_PROPAGATE;
  sprite = clutter_backend_get_sprite (backend, stage, event);

  if (op == META_GRAB_OP_MOVING)
    {
      /* Clutter has no click count: detect a double press ourselves. */
      guint32 time = clutter_event_get_time (event);
      float x, y;
      guint32 last_time = GPOINTER_TO_UINT (g_object_get_data (G_OBJECT (handle),
                                                               "last-time"));
      float last_x = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (handle),
                                                         "last-x"));
      float last_y = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (handle),
                                                         "last-y"));

      clutter_event_get_coords (event, &x, &y);

      if (meta_window_behavior_maximize_on_double_click () &&
          last_time != 0 && time - last_time <= DOUBLE_CLICK_MS &&
          fabsf (x - last_x) <= 5.0f && fabsf (y - last_y) <= 5.0f)
        {
          g_object_set_data (G_OBJECT (handle), "last-time", NULL);

          if (meta_window_is_maximized (window))
            meta_window_unmaximize (window);
          else if (meta_window_can_maximize (window))
            meta_window_maximize (window);
          else
            return CLUTTER_EVENT_PROPAGATE;

          return CLUTTER_EVENT_STOP;
        }

      g_object_set_data (G_OBJECT (handle), "last-time",
                         GUINT_TO_POINTER (time ? time : 1));
      g_object_set_data (G_OBJECT (handle), "last-x",
                         GINT_TO_POINTER ((int) x));
      g_object_set_data (G_OBJECT (handle), "last-y",
                         GINT_TO_POINTER ((int) y));
    }

  meta_window_raise (window);
  if (meta_window_begin_grab_op (window, op, sprite,
                                 clutter_event_get_time (event), NULL))
    return CLUTTER_EVENT_STOP;

  return CLUTTER_EVENT_PROPAGATE;
}

static void
layout_handles (MetaWindowActor       *window_actor,
                const MetaBorderStyle *style)
{
  HandleSet *set = g_object_get_qdata (G_OBJECT (window_actor),
                                       handles_quark ());
  MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
  MtkRectangle frame, buffer;
  float g, c, x, y, w, h;
  float xs[3], ws[3], ys[3], hs[3];
  gboolean has_border, resizable;
  int i;

  if (!set)
    return;

  meta_window_get_frame_rect (window, &frame);
  meta_window_get_buffer_rect (window, &buffer);

  x = frame.x - buffer.x;
  y = frame.y - buffer.y;
  w = frame.width;
  h = frame.height;

  has_border = window_has_border (window, style);
  resizable = meta_window_allows_resize (window);

  g = has_border && style->thickness > 0.0f
    ? MAX (ceilf (style->thickness), 6.0f)
    : 1.0f;
  c = MIN (2.0f * g, MIN (w, h) / 2.0f);
  g = MIN (g, c);

  /* columns: left, middle, right; rows: top, middle, bottom */
  xs[0] = x;          ws[0] = c;
  xs[1] = x + c;      ws[1] = MAX (w - 2 * c, 0);
  xs[2] = x + w - c;  ws[2] = c;
  ys[0] = y;          hs[0] = c;
  ys[1] = y + c;      hs[1] = MAX (h - 2 * c, 0);
  ys[2] = y + h - c;  hs[2] = c;

  for (i = 0; i < N_HANDLES; i++)
    {
      int col, row;
      float hx, hy, hw, hh;

      switch (i)
        {
        case H_NW: col = 0; row = 0; break;
        case H_N:  col = 1; row = 0; break;
        case H_NE: col = 2; row = 0; break;
        case H_W:  col = 0; row = 1; break;
        case H_E:  col = 2; row = 1; break;
        case H_SW: col = 0; row = 2; break;
        case H_S:  col = 1; row = 2; break;
        case H_MOVE: col = 1; row = 0; break;
        default:   col = 2; row = 2; break;
        }

      hx = xs[col]; hy = ys[row]; hw = ws[col]; hh = hs[row];

      /* Edge handles are only as thick as the grab zone; corners are
       * square. */
      if (i == H_MOVE)
        {
          /* Drag strip directly below the top resize edge. */
          hy = y + g;
          hh = MIN (style->drag_height, MAX (h - 2 * g, 0));
          /* The titlebar replaces the strip; without a border there is none,
           * so it does not take clicks from the client. */
          if (!has_border || meta_window_get_decoration_height (window) > 0)
            hh = 0;
          clutter_actor_set_reactive (set->handle[i], hh > 0);
        }
      else if (i == H_N || i == H_S)
        {
          hh = g;
          if (i == H_S)
            hy = y + h - g;
        }
      else if (i == H_W || i == H_E)
        {
          hw = g;
          if (i == H_E)
            hx = x + w - g;
        }

      /* No resize cursor, and no swallowed clicks, on e.g. a maximized
       * window. */
      if (i != H_MOVE)
        clutter_actor_set_reactive (set->handle[i], resizable);

      clutter_actor_set_position (set->handle[i], hx, hy);
      clutter_actor_set_size (set->handle[i], hw, hh);
    }
}

static void
ensure_handles (MetaWindowActor       *window_actor,
                const MetaBorderStyle *style)
{
  HandleSet *set = g_object_get_qdata (G_OBJECT (window_actor),
                                       handles_quark ());
  int i;

  if (!set)
    {
      set = g_new0 (HandleSet, 1);
      for (i = 0; i < N_HANDLES; i++)
        {
          ClutterActor *handle = clutter_actor_new ();

          clutter_actor_set_reactive (handle, TRUE);
          clutter_actor_set_cursor_type (handle, handle_cursors[i]);
          g_object_set_data (G_OBJECT (handle), "grab-op",
                             GUINT_TO_POINTER (handle_ops[i]));
          g_signal_connect (handle, "button-press-event",
                            G_CALLBACK (on_handle_button_press),
                            window_actor);
          clutter_actor_add_child (CLUTTER_ACTOR (window_actor), handle);
          set->handle[i] = handle;
          /* Destroyed with the parent; forget the pointer then. */
          g_signal_connect_swapped (handle, "destroy",
                                    G_CALLBACK (g_nullify_pointer),
                                    &set->handle[i]);
        }
      g_object_set_qdata_full (G_OBJECT (window_actor), handles_quark (), set,
                               (GDestroyNotify) handle_set_free);
    }

  layout_handles (window_actor, style);
}

static void
remove_handles (MetaWindowActor *window_actor)
{
  g_object_set_qdata (G_OBJECT (window_actor), handles_quark (), NULL);
}

static void
sync_effect (MetaWindowActor *window_actor)
{
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
  MetaBorderStyle *style = get_style_data (window_actor);
  ClutterEffect *effect;

  if (!style)
    return;

  effect = clutter_actor_get_effect (actor, BORDER_EFFECT_NAME);

  if (window_has_border (window, style))
    {
      if (!effect)
        {
          effect = g_object_new (META_TYPE_BORDER_EFFECT, NULL);
          clutter_actor_add_effect_with_name (actor, BORDER_EFFECT_NAME,
                                              effect);
        }
      META_BORDER_EFFECT (effect)->style = *style;
      clutter_effect_queue_repaint (effect);
    }
  else if (effect)
    {
      clutter_actor_remove_effect (actor, effect);
    }

  if (style->resize_handles && window_is_decoratable (window, style))
    ensure_handles (window_actor, style);
  else
    remove_handles (window_actor);
}

static gboolean
relayout_handles_later (gpointer user_data)
{
  MetaWindowActor *window_actor = user_data;
  MetaBorderStyle *style;

  g_object_set_data (G_OBJECT (window_actor), RELAYOUT_PENDING, NULL);

  style = get_style_data (window_actor);
  if (style)
    layout_handles (window_actor, style);

  return G_SOURCE_REMOVE;
}

/*
 * The handles are placed relative to the surface, which can move inside an
 * unchanged frame: a client switching decoration modes, or changing its
 * shadow. Deferred, as this is called while the stage allocates.
 */
static void
on_actor_allocation_changed (MetaWindowActor *window_actor)
{
  MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
  MetaDisplay *display;
  MetaLaters *laters;

  if (!window ||
      g_object_get_data (G_OBJECT (window_actor), RELAYOUT_PENDING))
    return;

  display = meta_window_get_display (window);
  laters = meta_compositor_get_laters (meta_display_get_compositor (display));
  g_object_set_data (G_OBJECT (window_actor), RELAYOUT_PENDING,
                     GINT_TO_POINTER (TRUE));
  meta_laters_add (laters, META_LATER_BEFORE_REDRAW,
                   relayout_handles_later,
                   g_object_ref (window_actor), g_object_unref);
}

static void
on_window_state_changed (GObject         *object,
                         GParamSpec      *pspec,
                         MetaWindowActor *window_actor)
{
  sync_effect (window_actor);
}

static void
on_window_size_changed (MetaWindow      *window,
                        MetaWindowActor *window_actor)
{
  sync_effect (window_actor);
}

void
meta_window_border_attach (MetaWindowActor       *window_actor,
                           const MetaBorderStyle *style)
{
  MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
  gboolean first = get_style_data (window_actor) == NULL;

  set_style_data (window_actor, style);

  if (first)
    {
      /* Auto-disconnected when the actor is finalized. */
      g_signal_connect_object (window, "notify::appears-focused",
                               G_CALLBACK (on_window_state_changed),
                               window_actor, 0);
      g_signal_connect_object (window, "notify::fullscreen",
                               G_CALLBACK (on_window_state_changed),
                               window_actor, 0);
      g_signal_connect_object (window, "notify::maximized-horizontally",
                               G_CALLBACK (on_window_state_changed),
                               window_actor, 0);
      g_signal_connect_object (window, "notify::maximized-vertically",
                               G_CALLBACK (on_window_state_changed),
                               window_actor, 0);
      g_signal_connect_object (window, "size-changed",
                               G_CALLBACK (on_window_size_changed),
                               window_actor, 0);
      g_signal_connect (window_actor, "notify::allocation",
                        G_CALLBACK (on_actor_allocation_changed), NULL);
    }

  sync_effect (window_actor);
}

void
meta_window_border_update (MetaWindowActor       *window_actor,
                           const MetaBorderStyle *style)
{
  /* Never attached, or detached already. */
  if (!get_style_data (window_actor))
    return;

  set_style_data (window_actor, style);
  sync_effect (window_actor);
}

void
meta_window_border_detach (MetaWindowActor *window_actor)
{
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  ClutterEffect *effect = clutter_actor_get_effect (actor, BORDER_EFFECT_NAME);

  if (effect)
    clutter_actor_remove_effect (actor, effect);
  remove_handles (window_actor);
  /* Without a style the signal handlers do nothing. */
  set_style_data (window_actor, NULL);
}

/* ---- style parsing ---- */

static gboolean
parse_color (const char *str,
             float      *out)
{
  unsigned int r, g, b, a = 255;
  int n;

  if (*str == '#')
    str++;

  n = strlen (str);
  if (n == 6 && sscanf (str, "%2x%2x%2x", &r, &g, &b) == 3)
    ;
  else if (n == 8 && sscanf (str, "%2x%2x%2x%2x", &r, &g, &b, &a) == 4)
    ;
  else
    return FALSE;

  out[0] = r / 255.0f;
  out[1] = g / 255.0f;
  out[2] = b / 255.0f;
  out[3] = a / 255.0f;
  return TRUE;
}

static gboolean
apply_option (MetaBorderStyle *style,
              const char      *key,
              const char      *value)
{
  char *end = NULL;
  double d;

  if (g_str_equal (key, "thickness") || g_str_equal (key, "radius") ||
      g_str_equal (key, "drag_height"))
    {
      d = g_ascii_strtod (value, &end);
      if (*value == '\0' || *end != '\0' || !isfinite (d) || d < 0 ||
          d > 256)
        return FALSE;
      if (g_str_equal (key, "thickness"))
        style->thickness = (float) d;
      else if (g_str_equal (key, "drag_height"))
        style->drag_height = (float) d;
      else
        style->radius = (float) d;
      return TRUE;
    }
  else if (g_str_equal (key, "color"))
    return parse_color (value, style->color);
  else if (g_str_equal (key, "color_unfocused"))
    return parse_color (value, style->color_unfocused);
  else if (g_str_equal (key, "resize_handles"))
    {
      if (g_str_equal (value, "true") || g_str_equal (value, "1"))
        style->resize_handles = TRUE;
      else if (g_str_equal (value, "false") || g_str_equal (value, "0"))
        style->resize_handles = FALSE;
      else
        return FALSE;
      return TRUE;
    }
  else if (g_str_equal (key, "scope"))
    {
      if (g_str_equal (value, "ssd"))
        style->scope = META_BORDER_SCOPE_SSD;
      else if (g_str_equal (value, "all"))
        style->scope = META_BORDER_SCOPE_ALL;
      else
        return FALSE;
      return TRUE;
    }

  return FALSE;
}

static void
load_from_config_file (MetaBorderStyle *style)
{
  g_autofree char *path = NULL;
  g_autoptr (JsonParser) parser = NULL;
  g_autoptr (GError) error = NULL;
  JsonNode *root;
  JsonObject *border;
  GList *members, *l;

  path = g_build_filename (g_get_user_config_dir (), "mutterland",
                           "config.json", NULL);
  if (!g_file_test (path, G_FILE_TEST_IS_REGULAR))
    return;

  parser = json_parser_new ();
  if (!json_parser_load_from_file (parser, path, &error))
    {
      g_warning ("Failed to parse %s: %s", path, error->message);
      return;
    }

  root = json_parser_get_root (parser);
  if (!root || !JSON_NODE_HOLDS_OBJECT (root))
    return;

  if (!json_object_has_member (json_node_get_object (root), "border"))
    return;

  {
    JsonNode *node = json_object_get_member (json_node_get_object (root),
                                             "border");

    if (!JSON_NODE_HOLDS_OBJECT (node))
      {
        g_warning ("%s: \"border\" must be an object", path);
        return;
      }
    border = json_node_get_object (node);
  }

  members = json_object_get_members (border);
  for (l = members; l; l = l->next)
    {
      const char *key = l->data;
      JsonNode *node = json_object_get_member (border, key);
      g_autofree char *value = NULL;

      if (JSON_NODE_HOLDS_VALUE (node))
        {
          GType type = json_node_get_value_type (node);

          if (type == G_TYPE_STRING)
            value = g_strdup (json_node_get_string (node));
          else if (type == G_TYPE_BOOLEAN)
            value = g_strdup (json_node_get_boolean (node) ? "true" : "false");
          else if (type == G_TYPE_DOUBLE || type == G_TYPE_INT64)
            {
              char buf[G_ASCII_DTOSTR_BUF_SIZE];

              g_ascii_dtostr (buf, sizeof buf, json_node_get_double (node));
              value = g_strdup (buf);
            }
        }

      if (!value || !apply_option (style, key, value))
        g_warning ("%s: ignoring invalid border option '%s'", path, key);
    }
  g_list_free (members);
}

/* Defaults < ~/.config/mutterland/config.json ("border") < MUTTER_BORDER. */
void
meta_border_style_load (MetaBorderStyle *style)
{
  const char *value = g_getenv ("MUTTER_BORDER");
  g_auto (GStrv) items = NULL;
  int i;

  *style = (MetaBorderStyle) {
    .thickness = 2.0f,
    .radius = 0.0f,
    .color = { 0x88 / 255.0f, 0xc0 / 255.0f, 0xd0 / 255.0f, 1.0f },
    .color_unfocused = { 0x4c / 255.0f, 0x56 / 255.0f, 0x6a / 255.0f, 1.0f },
    .scope = META_BORDER_SCOPE_ALL,
    .resize_handles = TRUE,
    .drag_height = 10.0f,
  };

  load_from_config_file (style);

  if (!value || !*value)
    return;

  items = g_strsplit (value, ",", -1);
  for (i = 0; items[i]; i++)
    {
      g_auto (GStrv) kv = g_strsplit (items[i], "=", 2);

      if (!kv[0] || !kv[1] || !apply_option (style, kv[0], kv[1]))
        g_warning ("Ignoring invalid MUTTER_BORDER entry '%s'", items[i]);
    }
}
