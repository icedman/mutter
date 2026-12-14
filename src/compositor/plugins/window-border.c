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

#include "compositor/plugins/window-border.h"

#include <math.h>
#include <json-glib/json-glib.h>
#include <stdio.h>

#include "compositor/plugins/xdg-decoration.h"
#include "meta/window.h"

#define BORDER_EFFECT_NAME "meta-window-border"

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
  "float outer_cov = 1.0 - smoothstep (-1.0, 0.0, d_out);\n"
  "float inner_cov = 1.0 - smoothstep (-1.0, 0.0, d_in);\n"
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

static CoglPipeline *
meta_border_effect_create_pipeline (ClutterOffscreenEffect *offscreen_effect,
                                    CoglTexture            *texture)
{
  MetaBorderEffect *effect = META_BORDER_EFFECT (offscreen_effect);
  ClutterActor *actor =
    clutter_actor_meta_get_actor (CLUTTER_ACTOR_META (effect));
  MetaWindow *window;
  MtkRectangle frame_rect, buffer_rect;
  float tex_w, tex_h, scale;
  const float *rgba;
  float tex_size[2], frame[4], params[2], color[4];

  if (!actor)
    goto out;

  window = meta_window_actor_get_meta_window (META_WINDOW_ACTOR (actor));
  meta_window_get_frame_rect (window, &frame_rect);
  meta_window_get_buffer_rect (window, &buffer_rect);

  tex_w = cogl_texture_get_width (texture);
  tex_h = cogl_texture_get_height (texture);
  /* The texture covers the buffer rect; derive the px-per-logical-px. */
  scale = buffer_rect.width > 0 ? tex_w / buffer_rect.width : 1.0f;

  tex_size[0] = tex_w;
  tex_size[1] = tex_h;
  frame[0] = (frame_rect.x - buffer_rect.x) * scale;
  frame[1] = (frame_rect.y - buffer_rect.y) * scale;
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
  cogl_pipeline_set_layer_texture (effect->pipeline, 0, texture);
  return g_object_ref (effect->pipeline);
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

static gboolean
window_is_eligible (MetaWindow            *window,
                    const MetaBorderStyle *style)
{
  if (style->thickness <= 0.0f)
    return FALSE;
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

static MetaBorderStyle *
get_style_data (MetaWindowActor *window_actor)
{
  static GQuark quark = 0;

  if (!quark)
    quark = g_quark_from_static_string ("-meta-window-border-style");

  return g_object_get_qdata (G_OBJECT (window_actor), quark);
}

static void
set_style_data (MetaWindowActor       *window_actor,
                const MetaBorderStyle *style)
{
  static GQuark quark = 0;

  if (!quark)
    quark = g_quark_from_static_string ("-meta-window-border-style");

  g_object_set_qdata_full (G_OBJECT (window_actor), quark,
                           g_memdup2 (style, sizeof (*style)), g_free);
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

  if (window_is_eligible (window, style))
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
}

static void
on_window_state_changed (GObject         *object,
                         GParamSpec      *pspec,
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
      g_signal_connect_object (window, "size-changed",
                               G_CALLBACK (on_window_state_changed),
                               window_actor, 0);
    }

  sync_effect (window_actor);
}

void
meta_window_border_detach (MetaWindowActor *window_actor)
{
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  ClutterEffect *effect = clutter_actor_get_effect (actor, BORDER_EFFECT_NAME);

  if (effect)
    clutter_actor_remove_effect (actor, effect);
  /* Style data stays; handlers become no-ops via sync on a detached style. */
  if (get_style_data (window_actor))
    get_style_data (window_actor)->thickness = 0.0f;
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

  if (g_str_equal (key, "thickness") || g_str_equal (key, "radius"))
    {
      d = g_ascii_strtod (value, &end);
      if (*value == '\0' || *end != '\0' || !isfinite (d) || d < 0 ||
          d > 256)
        return FALSE;
      if (g_str_equal (key, "thickness"))
        style->thickness = (float) d;
      else
        style->radius = (float) d;
      return TRUE;
    }
  else if (g_str_equal (key, "color"))
    return parse_color (value, style->color);
  else if (g_str_equal (key, "color_unfocused"))
    return parse_color (value, style->color_unfocused);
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
