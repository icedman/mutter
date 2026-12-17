/*
 * Backdrop blur effect for the default plugin.
 *
 * Derived from gnome-shell's src/shell-blur-effect.c (Copyright 2019
 * Georges Basile Stavracas Neto), BACKGROUND mode only, without the
 * brightness control and the actor-mode caching. It blurs a list of
 * rectangles (actor coordinates) of whatever was painted beneath the
 * actor, so it has to sit first in the effect list of a window actor,
 * before any effect that redirects the actor to an offscreen buffer.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "config.h"

#include "compositor/mutterland/blur-effect.h"

#include <math.h>

#include "cogl/cogl.h"
#include "mtk/mtk.h"

#define MIN_DOWNSCALE_SIZE 256.f
#define MAX_RADIUS 12.f

typedef struct
{
  CoglFramebuffer *framebuffer;
  CoglPipeline *pipeline;
  CoglTexture *texture;
} FramebufferData;

typedef struct
{
  MtkRectangle rect;
  unsigned int tex_width;
  unsigned int tex_height;
  float downscale_factor;
  FramebufferData background_fb;
  FramebufferData blur_fb;
} BlurRegion;

struct _MetaPluginBlurEffect
{
  ClutterEffect parent_instance;

  ClutterActor *actor;
  GArray *regions;
  int radius;
};

G_DEFINE_FINAL_TYPE (MetaPluginBlurEffect, meta_plugin_blur_effect,
                     CLUTTER_TYPE_EFFECT)

static CoglPipeline *
create_pipeline (CoglContext *ctx)
{
  CoglPipeline *pipeline = cogl_pipeline_new (ctx);

  cogl_pipeline_set_layer_null_texture (pipeline, 0);
  cogl_pipeline_set_layer_filters (pipeline, 0,
                                   COGL_PIPELINE_FILTER_LINEAR,
                                   COGL_PIPELINE_FILTER_LINEAR);
  cogl_pipeline_set_layer_wrap_mode (pipeline, 0,
                                     COGL_PIPELINE_WRAP_MODE_CLAMP_TO_EDGE);
  return pipeline;
}

static void
setup_projection_matrix (CoglFramebuffer *framebuffer,
                         float            width,
                         float            height)
{
  graphene_matrix_t projection;

  graphene_matrix_init_translate (&projection,
                                  &GRAPHENE_POINT3D_INIT (-width / 2.0,
                                                          -height / 2.0,
                                                          0.f));
  graphene_matrix_scale (&projection, 2.0 / width, -2.0 / height, 1.f);

  cogl_framebuffer_set_projection_matrix (framebuffer, &projection);
}

static void
clear_framebuffer_data (FramebufferData *data)
{
  g_clear_object (&data->texture);
  g_clear_object (&data->framebuffer);
}

static gboolean
update_fbo (CoglContext     *ctx,
            FramebufferData *data,
            unsigned int     width,
            unsigned int     height,
            float            downscale_factor)
{
  float new_width = floorf (width / downscale_factor);
  float new_height = floorf (height / downscale_factor);

  clear_framebuffer_data (data);

  if (new_width < 1.f || new_height < 1.f)
    return FALSE;

  if (!data->pipeline)
    data->pipeline = create_pipeline (ctx);

  data->texture = cogl_texture_2d_new_with_size (ctx, new_width, new_height);
  if (!data->texture)
    return FALSE;

  cogl_pipeline_set_layer_texture (data->pipeline, 0, data->texture);

  data->framebuffer =
    COGL_FRAMEBUFFER (cogl_offscreen_new_with_texture (data->texture));
  if (!data->framebuffer)
    return FALSE;

  setup_projection_matrix (data->framebuffer, new_width, new_height);
  return TRUE;
}

static float
calculate_downscale_factor (float width,
                            float height,
                            float radius)
{
  float downscale_factor = 1.0;
  float scaled_width = width;
  float scaled_height = height;
  float scaled_radius = radius;

  /* Same algorithm as Firefox: downscale until the radius is small
   * enough or the texture would get too small. */
  while (scaled_radius > MAX_RADIUS &&
         scaled_width > MIN_DOWNSCALE_SIZE &&
         scaled_height > MIN_DOWNSCALE_SIZE)
    {
      downscale_factor *= 2.f;
      scaled_width = width / downscale_factor;
      scaled_height = height / downscale_factor;
      scaled_radius = radius / downscale_factor;
    }

  return downscale_factor;
}

static void
blur_region_clear (gpointer data)
{
  BlurRegion *region = data;

  clear_framebuffer_data (&region->background_fb);
  clear_framebuffer_data (&region->blur_fb);
  g_clear_object (&region->background_fb.pipeline);
  g_clear_object (&region->blur_fb.pipeline);
}

static void
meta_plugin_blur_effect_set_actor (ClutterActorMeta *meta,
                                   ClutterActor     *actor)
{
  MetaPluginBlurEffect *self = META_PLUGIN_BLUR_EFFECT (meta);

  CLUTTER_ACTOR_META_CLASS (meta_plugin_blur_effect_parent_class)->set_actor (meta, actor);
  self->actor = clutter_actor_meta_get_actor (meta);
}

/* Box of the region in the paint framebuffer's pixel coordinates. */
static gboolean
get_source_box (MetaPluginBlurEffect *self,
                BlurRegion           *region,
                ClutterPaintContext  *paint_context,
                ClutterActorBox      *box)
{
  ClutterStageView *stage_view =
    clutter_paint_context_get_stage_view (paint_context);
  graphene_point3d_t v1 = { region->rect.x, region->rect.y, 0.f };
  graphene_point3d_t v2 = { region->rect.x + region->rect.width,
                       region->rect.y + region->rect.height, 0.f };
  graphene_point3d_t o1, o2;
  float scale = 1.0f;

  clutter_actor_apply_transform_to_point (self->actor, &v1, &o1);
  clutter_actor_apply_transform_to_point (self->actor, &v2, &o2);

  if (stage_view)
    {
      MtkRectangle layout;

      scale = clutter_stage_view_get_scale (stage_view);
      clutter_stage_view_get_layout (stage_view, &layout);
      o1.x -= layout.x;
      o1.y -= layout.y;
      o2.x -= layout.x;
      o2.y -= layout.y;
    }

  clutter_actor_box_init (box, o1.x, o1.y, o2.x, o2.y);
  clutter_actor_box_scale (box, scale);
  clutter_actor_box_clamp_to_pixel (box);
  return TRUE;
}

static void
add_region_nodes (MetaPluginBlurEffect *self,
                  BlurRegion           *region,
                  ClutterPaintNode     *node,
                  ClutterPaintContext  *paint_context)
{
  g_autoptr (ClutterPaintNode) output_node = NULL;
  g_autoptr (ClutterPaintNode) blur_node = NULL;
  g_autoptr (ClutterPaintNode) background_node = NULL;
  g_autoptr (ClutterPaintNode) blit_node = NULL;
  g_autoptr (ClutterPaintNode) final_node = NULL;
  ClutterContext *clutter_context;
  CoglContext *ctx;
  ClutterActorBox box;
  CoglColor color;
  float width, height, downscale_factor, opacity;

  clutter_context = clutter_actor_get_context (self->actor);
  ctx = clutter_backend_get_cogl_context (clutter_context_get_backend (clutter_context));

  get_source_box (self, region, paint_context, &box);
  clutter_actor_box_get_size (&box, &width, &height);
  if (width < 1.f || height < 1.f)
    return;

  downscale_factor = calculate_downscale_factor (width, height, self->radius);

  if (region->tex_width != (unsigned int) width ||
      region->tex_height != (unsigned int) height ||
      region->downscale_factor != downscale_factor ||
      !region->blur_fb.framebuffer || !region->background_fb.framebuffer)
    {
      if (!update_fbo (ctx, &region->blur_fb, width, height, downscale_factor) ||
          !update_fbo (ctx, &region->background_fb, width, height, 1.0))
        return;

      region->tex_width = width;
      region->tex_height = height;
      region->downscale_factor = downscale_factor;
    }

  opacity = clutter_actor_get_paint_opacity (self->actor) / 255.0f;
  cogl_color_init_from_4f (&color, opacity, opacity, opacity, opacity);
  cogl_pipeline_set_color (region->blur_fb.pipeline, &color);

  /* Render the blurred backdrop into blur_fb... */
  output_node =
    clutter_layer_node_new_to_framebuffer (region->blur_fb.framebuffer,
                                           region->blur_fb.pipeline);
  clutter_paint_node_set_static_name (output_node, "MetaBlurEffect (output)");
  clutter_paint_node_add_child (node, output_node);
  clutter_paint_node_add_rectangle (output_node,
                                    &(ClutterActorBox) {
                                      region->rect.x, region->rect.y,
                                      region->rect.x + region->rect.width,
                                      region->rect.y + region->rect.height });

  blur_node = clutter_blur_node_new (region->tex_width / region->downscale_factor,
                                     region->tex_height / region->downscale_factor,
                                     self->radius / region->downscale_factor);
  clutter_paint_node_set_static_name (blur_node, "MetaBlurEffect (blur)");
  clutter_paint_node_add_child (output_node, blur_node);
  clutter_paint_node_add_rectangle (blur_node,
                                    &(ClutterActorBox) {
                                      0.f, 0.f,
                                      cogl_texture_get_width (region->blur_fb.texture),
                                      cogl_texture_get_height (region->blur_fb.texture),
                                    });

  /* ...from a copy of the backdrop taken from the paint framebuffer. */
  background_node =
    clutter_layer_node_new_to_framebuffer (region->background_fb.framebuffer,
                                           region->background_fb.pipeline);
  clutter_paint_node_set_static_name (background_node,
                                      "MetaBlurEffect (background)");
  clutter_paint_node_add_child (blur_node, background_node);
  clutter_paint_node_add_rectangle (background_node,
                                    &(ClutterActorBox) {
                                      0.f, 0.f,
                                      region->tex_width / region->downscale_factor,
                                      region->tex_height / region->downscale_factor,
                                    });

  blit_node =
    clutter_blit_node_new (clutter_paint_context_get_framebuffer (paint_context));
  clutter_paint_node_set_static_name (blit_node, "MetaBlurEffect (blit)");
  clutter_paint_node_add_child (background_node, blit_node);
  clutter_blit_node_add_blit_rectangle (CLUTTER_BLIT_NODE (blit_node),
                                        box.x1, box.y1, 0, 0, width, height);
}

static void
meta_plugin_blur_effect_paint_node (ClutterEffect           *effect,
                                    ClutterPaintNode        *node,
                                    ClutterPaintContext     *paint_context,
                                    ClutterEffectPaintFlags  flags)
{
  MetaPluginBlurEffect *self = META_PLUGIN_BLUR_EFFECT (effect);
  g_autoptr (ClutterPaintNode) actor_node = NULL;
  unsigned int i;

  if (self->radius > 0)
    {
      for (i = 0; i < self->regions->len; i++)
        add_region_nodes (self,
                          &g_array_index (self->regions, BlurRegion, i),
                          node, paint_context);
    }

  /* The window is painted over its blurred backdrop. */
  actor_node = clutter_actor_node_new (self->actor, -1);
  clutter_paint_node_add_child (node, actor_node);
}

static void
meta_plugin_blur_effect_finalize (GObject *object)
{
  MetaPluginBlurEffect *self = META_PLUGIN_BLUR_EFFECT (object);

  g_clear_pointer (&self->regions, g_array_unref);

  G_OBJECT_CLASS (meta_plugin_blur_effect_parent_class)->finalize (object);
}

static void
meta_plugin_blur_effect_class_init (MetaPluginBlurEffectClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorMetaClass *meta_class = CLUTTER_ACTOR_META_CLASS (klass);
  ClutterEffectClass *effect_class = CLUTTER_EFFECT_CLASS (klass);

  object_class->finalize = meta_plugin_blur_effect_finalize;
  meta_class->set_actor = meta_plugin_blur_effect_set_actor;
  effect_class->paint_node = meta_plugin_blur_effect_paint_node;
}

static void
meta_plugin_blur_effect_init (MetaPluginBlurEffect *self)
{
  self->radius = 30;
  self->regions = g_array_new (FALSE, TRUE, sizeof (BlurRegion));
  g_array_set_clear_func (self->regions, blur_region_clear);
}

void
meta_plugin_blur_effect_set_radius (MetaPluginBlurEffect *self,
                                    int                   radius)
{
  if (self->radius == radius)
    return;

  self->radius = radius;
  if (self->actor)
    clutter_effect_queue_repaint (CLUTTER_EFFECT (self));
}

/* Replaces the blurred rectangles (actor coordinates). The effect is
 * disabled while the list is empty so it costs nothing. */
void
meta_plugin_blur_effect_set_rectangles (MetaPluginBlurEffect *self,
                                        const MtkRectangle   *rects,
                                        int                   n_rects)
{
  int i;

  g_array_set_size (self->regions, 0);
  for (i = 0; i < n_rects; i++)
    {
      BlurRegion region = { .rect = rects[i], .downscale_factor = 1.0 };

      g_array_append_val (self->regions, region);
    }

  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self), n_rects > 0);
  if (self->actor)
    clutter_effect_queue_repaint (CLUTTER_EFFECT (self));
}

ClutterEffect *
meta_plugin_blur_effect_new (int radius)
{
  MetaPluginBlurEffect *self =
    g_object_new (META_TYPE_PLUGIN_BLUR_EFFECT, NULL);

  self->radius = radius;
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self), FALSE);
  return CLUTTER_EFFECT (self);
}
