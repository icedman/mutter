/*
 * ext-background-effect-v1 for the default plugin.
 *
 * set_blur_region is double-buffered: it is stored with the pending
 * surface state and takes effect when that state is applied on commit.
 * The blur is a ClutterEffect on the window actor that blurs the
 * rectangles of the region of whatever is painted beneath the window.
 * It is added when the window is mapped, ahead of the border effect
 * (which redirects the window to an offscreen buffer where the backdrop
 * is no longer reachable), and stays disabled until a region is set.
 * The rectangles are in surface-local coordinates, which are also the
 * window actor's coordinates.
 */

#include "config.h"

#include "compositor/mutterland/background-effect.h"

#include <wayland-server.h>

#include "compositor/mutterland/blur-effect.h"
#include "core/window-private.h"
#include "compositor/mutterland/plugin-config.h"
#include "meta/display.h"
#include "meta/meta-context.h"
#include "meta/meta-wayland-compositor.h"
#include "meta/meta-window-actor.h"
#include "wayland/meta-wayland-region.h"
#include "wayland/meta-wayland-surface-private.h"
#include "ext-background-effect-v1-server-protocol.h"

#define BLUR_RADIUS 30
#define BLUR_EFFECT_NAME "meta-background-blur"

struct _MetaBackgroundEffect
{
  struct wl_global *global;
};

typedef struct
{
  MetaWaylandSurface *surface;
  struct wl_resource *resource;
  MtkRegion *region;           /* applied */
  MtkRegion *pending_region;
  MetaWaylandSurfaceState *pending_state;
  gulong applied_id;
  gulong destroy_id;
} SurfaceEffect;

static GQuark quark_effect;

static MetaPluginBlurEffect *
get_window_blur (MetaWindow *window,
                 gboolean    create)
{
  ClutterActor *actor =
    CLUTTER_ACTOR (meta_window_get_compositor_private (window));
  ClutterActorMeta *meta;

  if (!actor)
    return NULL;

  meta = CLUTTER_ACTOR_META (clutter_actor_get_effect (actor, BLUR_EFFECT_NAME));
  if (!meta && create)
    {
      clutter_actor_add_effect_with_name (actor, BLUR_EFFECT_NAME,
                                          meta_plugin_blur_effect_new (BLUR_RADIUS));
      meta = CLUTTER_ACTOR_META (clutter_actor_get_effect (actor, BLUR_EFFECT_NAME));
    }
  return meta ? META_PLUGIN_BLUR_EFFECT (meta) : NULL;
}

static void
clear_blur (SurfaceEffect *fx)
{
  MetaWindow *window;
  MetaPluginBlurEffect *blur;

  if (!fx->surface)
    return;

  window = meta_wayland_surface_get_window (fx->surface);
  blur = window ? get_window_blur (window, FALSE) : NULL;
  if (blur)
    meta_plugin_blur_effect_set_rectangles (blur, NULL, 0);
}

static void
sync_effect (SurfaceEffect *fx)
{
  g_autoptr (MtkRegion) clipped = NULL;
  g_autofree MtkRectangle *rects = NULL;
  MetaPluginBlurEffect *blur;
  MetaWindow *window;
  int width, height, i, n, n_rects = 0;

  if (!fx->surface)
    return;

  window = meta_wayland_surface_get_window (fx->surface);
  if (!window)
    return;   /* retried from meta_background_effect_window_mapped() */

  blur = get_window_blur (window, TRUE);
  if (!blur)
    return;

  if (!fx->region)
    {
      meta_plugin_blur_effect_set_rectangles (blur, NULL, 0);
      return;
    }

  width = meta_wayland_surface_get_width (fx->surface);
  height = meta_wayland_surface_get_height (fx->surface);
  clipped = mtk_region_copy (fx->region);
  mtk_region_intersect_rectangle (clipped,
                                  &MTK_RECTANGLE_INIT (0, 0, width, height));

  n = mtk_region_num_rectangles (clipped);
  rects = g_new (MtkRectangle, n);
  for (i = 0; i < n; i++)
    {
      MtkRectangle rect = mtk_region_get_rectangle (clipped, i);

      if (rect.width > 0 && rect.height > 0)
        rects[n_rects++] = rect;
    }

  meta_plugin_blur_effect_set_rectangles (blur, rects, n_rects);
}

static void
disconnect_pending (SurfaceEffect *fx)
{
  if (fx->pending_state)
    {
      g_clear_signal_handler (&fx->applied_id, fx->pending_state);
      g_object_remove_weak_pointer (G_OBJECT (fx->pending_state),
                                    (gpointer *) &fx->pending_state);
      fx->pending_state = NULL;
    }
}

static void
on_pending_applied (MetaWaylandSurfaceState *state,
                    SurfaceEffect           *fx)
{
  g_clear_pointer (&fx->region, mtk_region_unref);
  fx->region = g_steal_pointer (&fx->pending_region);
  disconnect_pending (fx);

  /* The region or the surface size may have changed. */
  sync_effect (fx);
}

static void
on_surface_destroyed (MetaWaylandSurface *surface,
                      SurfaceEffect      *fx)
{
  disconnect_pending (fx);
  clear_blur (fx);
  g_clear_signal_handler (&fx->destroy_id, surface);
  g_object_set_qdata (G_OBJECT (surface), quark_effect, NULL);
  fx->surface = NULL;
}

static void
surface_effect_destroyed (struct wl_resource *resource)
{
  SurfaceEffect *fx = wl_resource_get_user_data (resource);

  if (fx->surface)
    {
      disconnect_pending (fx);
      clear_blur (fx);
      g_clear_signal_handler (&fx->destroy_id, fx->surface);
      g_object_set_qdata (G_OBJECT (fx->surface), quark_effect, NULL);
    }
  g_clear_pointer (&fx->region, mtk_region_unref);
  g_clear_pointer (&fx->pending_region, mtk_region_unref);
  g_free (fx);
}

static void
effect_set_blur_region (struct wl_client   *client,
                        struct wl_resource *resource,
                        struct wl_resource *region_resource)
{
  SurfaceEffect *fx = wl_resource_get_user_data (resource);
  MetaWaylandSurfaceState *pending;

  if (!fx->surface)
    {
      wl_resource_post_error (resource,
                              EXT_BACKGROUND_EFFECT_SURFACE_V1_ERROR_SURFACE_DESTROYED,
                              "the surface was destroyed");
      return;
    }

  g_clear_pointer (&fx->pending_region, mtk_region_unref);
  if (region_resource)
    {
      MetaWaylandRegion *region = wl_resource_get_user_data (region_resource);

      fx->pending_region =
        mtk_region_copy (meta_wayland_region_peek_region (region));
    }

  pending = meta_wayland_surface_get_pending_state (fx->surface);
  if (fx->pending_state != pending)
    {
      disconnect_pending (fx);
      fx->pending_state = pending;
      g_object_add_weak_pointer (G_OBJECT (pending),
                                 (gpointer *) &fx->pending_state);
      fx->applied_id = g_signal_connect (pending, "applied",
                                         G_CALLBACK (on_pending_applied), fx);
    }
}

static void
effect_destroy (struct wl_client   *client,
                struct wl_resource *resource)
{
  /* Destroying the object removes the effect on the next commit per the
   * protocol; dropping it immediately is close enough. */
  wl_resource_destroy (resource);
}

static const struct ext_background_effect_surface_v1_interface effect_impl = {
  effect_destroy,
  effect_set_blur_region,
};

static void
manager_get_background_effect (struct wl_client   *client,
                               struct wl_resource *manager_resource,
                               uint32_t            id,
                               struct wl_resource *surface_resource)
{
  MetaWaylandSurface *surface = wl_resource_get_user_data (surface_resource);
  SurfaceEffect *fx;

  if (g_object_get_qdata (G_OBJECT (surface), quark_effect))
    {
      wl_resource_post_error (manager_resource,
                              EXT_BACKGROUND_EFFECT_MANAGER_V1_ERROR_BACKGROUND_EFFECT_EXISTS,
                              "the surface already has a background effect object");
      return;
    }

  fx = g_new0 (SurfaceEffect, 1);
  fx->surface = surface;
  fx->resource =
    wl_resource_create (client, &ext_background_effect_surface_v1_interface,
                        wl_resource_get_version (manager_resource), id);
  if (!fx->resource)
    {
      g_free (fx);
      wl_client_post_no_memory (client);
      return;
    }
  wl_resource_set_implementation (fx->resource, &effect_impl, fx,
                                  surface_effect_destroyed);

  g_object_set_qdata (G_OBJECT (surface), quark_effect, fx);
  fx->destroy_id = g_signal_connect (surface, "destroy",
                                     G_CALLBACK (on_surface_destroyed), fx);
}

static void
manager_destroy (struct wl_client   *client,
                 struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct ext_background_effect_manager_v1_interface manager_impl = {
  manager_destroy,
  manager_get_background_effect,
};

static void
bind_manager (struct wl_client *client,
              void             *data,
              uint32_t          version,
              uint32_t          id)
{
  struct wl_resource *resource;

  resource = wl_resource_create (client,
                                 &ext_background_effect_manager_v1_interface,
                                 1, id);
  if (!resource)
    {
      wl_client_post_no_memory (client);
      return;
    }
  wl_resource_set_implementation (resource, &manager_impl, data, NULL);
  ext_background_effect_manager_v1_send_capabilities (resource,
                                                      EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR);
}

void
meta_background_effect_window_mapped (MetaBackgroundEffect *self,
                                      MetaWindow           *window)
{
  MetaWaylandSurface *surface;
  SurfaceEffect *fx;

  if (!self)
    return;

  surface = meta_window_get_wayland_surface (window);
  if (!surface)
    return;

  /* Must be in place before the border effect is attached. */
  get_window_blur (window, TRUE);

  fx = g_object_get_qdata (G_OBJECT (surface), quark_effect);
  if (fx)
    sync_effect (fx);
}

MetaBackgroundEffect *
meta_background_effect_new (MetaPlugin *plugin)
{
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaContext *context = meta_display_get_context (display);
  MetaWaylandCompositor *compositor =
    meta_context_get_wayland_compositor (context);
  MetaBackgroundEffect *self;

  if (!compositor ||
      !meta_plugin_config_protocol_enabled ("background_effect", TRUE))
    return NULL;

  quark_effect = g_quark_from_static_string ("-meta-background-effect");

  self = g_new0 (MetaBackgroundEffect, 1);
  self->global =
    wl_global_create (meta_wayland_compositor_get_wayland_display (compositor),
                      &ext_background_effect_manager_v1_interface,
                      1, self, bind_manager);
  if (!self->global)
    {
      g_free (self);
      return NULL;
    }
  return self;
}

void
meta_background_effect_free (MetaBackgroundEffect *self)
{
  if (!self)
    return;

  wl_global_destroy (self->global);
  g_free (self);
}
