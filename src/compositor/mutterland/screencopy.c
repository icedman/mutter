/*
 * wlr-screencopy-unstable-v1 (version 3) for the default plugin.
 *
 * Only wl_shm buffers are supported. A frame is captured synchronously in
 * the "copy" request with clutter_stage_paint_to_buffer(), the same
 * primitive the screen cast monitor source uses.
 *
 *  - The global is off unless "protocols.screencopy" is true, because any
 *    client that binds it can read everything on screen.
 *  - Copies fail while the session is locked.
 *  - Frames are resolved to a monitor when created and re-checked at copy
 *    time; if the monitor went away or changed size the frame "failed".
 *  - No linux_dmabuf event is sent; dmabuf buffers are rejected with
 *    invalid_buffer.
 *  - copy_with_damage reports the whole frame as damaged and does not wait
 *    for the next frame.
 */

#include "config.h"

#include "compositor/mutterland/screencopy.h"

#include <math.h>
#include <time.h>
#include <wayland-server.h>

#include "backends/meta-backend-private.h"
#include "backends/meta-logical-monitor-private.h"
#include "backends/meta-monitor-private.h"
#include "clutter/clutter.h"
#include "cogl/cogl.h"
#include "compositor/mutterland/plugin-config.h"
#include "compositor/mutterland/session-lock.h"
#include "meta/display.h"
#include "meta/meta-backend.h"
#include "meta/meta-context.h"
#include "meta/meta-wayland-compositor.h"
#include "wayland/meta-wayland-outputs.h"
#include "wlr-screencopy-unstable-v1-server-protocol.h"

#define SCREENCOPY_VERSION 3

struct _MetaScreencopy
{
  MetaBackend *backend;
  struct wl_global *global;
};

typedef struct
{
  MetaBackend *backend;
  struct wl_resource *resource;
  MetaMonitor *monitor;
  gboolean overlay_cursor;
  gboolean has_region;
  /* Output-local logical coordinates, only valid if has_region. */
  MtkRectangle region;
  gboolean used;
  /* Buffer geometry advertised to the client. */
  int width;
  int height;
} Frame;

static gboolean
frame_get_capture (Frame        *frame,
                   MtkRectangle *out_rect,
                   float        *out_scale,
                   int          *out_width,
                   int          *out_height)
{
  MetaBackend *backend = frame->backend;
  MetaLogicalMonitor *logical_monitor;
  ClutterStage *stage;
  MtkRectangle layout, rect;
  float scale = 1.0f;

  if (!frame->monitor || !meta_monitor_is_active (frame->monitor))
    return FALSE;

  logical_monitor = meta_monitor_get_logical_monitor (frame->monitor);
  if (!logical_monitor)
    return FALSE;

  layout = meta_logical_monitor_get_layout (logical_monitor);
  if (frame->has_region)
    {
      rect = (MtkRectangle) {
        .x = layout.x + frame->region.x,
        .y = layout.y + frame->region.y,
        .width = frame->region.width,
        .height = frame->region.height,
      };
    }
  else
    {
      rect = layout;
    }

  /* Same size/scale the stage will use when painting @rect. */
  stage = CLUTTER_STAGE (meta_backend_get_stage (backend));
  if (!clutter_stage_get_capture_final_size (stage, &rect,
                                             out_width, out_height, &scale))
    return FALSE;

  *out_rect = rect;
  *out_scale = scale;
  return *out_width > 0 && *out_height > 0;
}

static void
frame_fail (Frame *frame)
{
  frame->used = TRUE;
  zwlr_screencopy_frame_v1_send_failed (frame->resource);
}

static void
frame_destroyed (struct wl_resource *resource)
{
  Frame *frame = wl_resource_get_user_data (resource);

  if (frame->monitor)
    g_object_remove_weak_pointer (G_OBJECT (frame->monitor),
                                  (gpointer *) &frame->monitor);
  g_free (frame);
}

static void
frame_copy_common (struct wl_client   *client,
                   struct wl_resource *resource,
                   struct wl_resource *buffer_resource,
                   gboolean            with_damage)
{
  Frame *frame = wl_resource_get_user_data (resource);
  MetaBackend *backend = frame->backend;
  struct wl_shm_buffer *shm;
  g_autoptr (GError) error = NULL;
  ClutterStage *stage;
  MtkRectangle rect;
  float scale;
  int width, height;
  uint32_t format;
  gboolean ok;
  struct timespec ts;

  if (frame->used)
    {
      wl_resource_post_error (resource,
                              ZWLR_SCREENCOPY_FRAME_V1_ERROR_ALREADY_USED,
                              "frame was already copied");
      return;
    }

  shm = wl_shm_buffer_get (buffer_resource);
  if (!shm)
    {
      wl_resource_post_error (resource,
                              ZWLR_SCREENCOPY_FRAME_V1_ERROR_INVALID_BUFFER,
                              "only wl_shm buffers are supported");
      return;
    }

  format = wl_shm_buffer_get_format (shm);
  if ((format != WL_SHM_FORMAT_ARGB8888 &&
       format != WL_SHM_FORMAT_XRGB8888) ||
      wl_shm_buffer_get_width (shm) != frame->width ||
      wl_shm_buffer_get_height (shm) != frame->height ||
      wl_shm_buffer_get_stride (shm) < frame->width * 4)
    {
      wl_resource_post_error (resource,
                              ZWLR_SCREENCOPY_FRAME_V1_ERROR_INVALID_BUFFER,
                              "buffer does not match the advertised "
                              "%dx%d ARGB8888/XRGB8888 format",
                              frame->width, frame->height);
      return;
    }

  frame->used = TRUE;

  if (meta_session_lock_is_active ())
    {
      zwlr_screencopy_frame_v1_send_failed (resource);
      return;
    }

  if (!frame_get_capture (frame, &rect, &scale, &width, &height) ||
      width != frame->width || height != frame->height)
    {
      zwlr_screencopy_frame_v1_send_failed (resource);
      return;
    }

  stage = CLUTTER_STAGE (meta_backend_get_stage (backend));

  wl_shm_buffer_begin_access (shm);
  ok = clutter_stage_paint_to_buffer (stage, &rect, scale,
                                      wl_shm_buffer_get_data (shm),
                                      wl_shm_buffer_get_stride (shm),
                                      COGL_PIXEL_FORMAT_CAIRO_ARGB32_COMPAT,
                                      NULL,
                                      CLUTTER_PAINT_FLAG_CLEAR |
                                      (frame->overlay_cursor ?
                                       CLUTTER_PAINT_FLAG_FORCE_CURSORS :
                                       CLUTTER_PAINT_FLAG_NO_CURSORS),
                                      &error);
  wl_shm_buffer_end_access (shm);

  if (!ok)
    {
      g_warning ("screencopy: capture failed: %s", error->message);
      zwlr_screencopy_frame_v1_send_failed (resource);
      return;
    }

  zwlr_screencopy_frame_v1_send_flags (resource, 0);
  if (with_damage)
    zwlr_screencopy_frame_v1_send_damage (resource, 0, 0, width, height);

  clock_gettime (CLOCK_MONOTONIC, &ts);
  zwlr_screencopy_frame_v1_send_ready (resource,
                                       (uint32_t) ((uint64_t) ts.tv_sec >> 32),
                                       (uint32_t) (ts.tv_sec & 0xffffffff),
                                       (uint32_t) ts.tv_nsec);
}

static void
frame_copy (struct wl_client   *client,
            struct wl_resource *resource,
            struct wl_resource *buffer)
{
  frame_copy_common (client, resource, buffer, FALSE);
}

static void
frame_copy_with_damage (struct wl_client   *client,
                        struct wl_resource *resource,
                        struct wl_resource *buffer)
{
  frame_copy_common (client, resource, buffer, TRUE);
}

static void
frame_destroy (struct wl_client   *client,
               struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct zwlr_screencopy_frame_v1_interface frame_impl = {
  frame_copy,
  frame_destroy,
  frame_copy_with_damage,
};

static void
create_frame (struct wl_client   *client,
              struct wl_resource *manager_resource,
              uint32_t            id,
              int32_t             overlay_cursor,
              struct wl_resource *output_resource,
              gboolean            has_region,
              int32_t             x,
              int32_t             y,
              int32_t             width,
              int32_t             height)
{
  MetaScreencopy *self = wl_resource_get_user_data (manager_resource);
  MetaWaylandOutput *wayland_output;
  MetaMonitor *monitor = NULL;
  MetaLogicalMonitor *logical_monitor;
  Frame *frame;
  MtkRectangle rect;
  float scale;
  int buf_width, buf_height;
  gboolean failed = FALSE;

  frame = g_new0 (Frame, 1);
  frame->backend = self->backend;
  frame->overlay_cursor = overlay_cursor != 0;
  frame->has_region = has_region;
  frame->resource =
    wl_resource_create (client, &zwlr_screencopy_frame_v1_interface,
                        wl_resource_get_version (manager_resource), id);
  if (!frame->resource)
    {
      g_free (frame);
      wl_client_post_no_memory (client);
      return;
    }
  wl_resource_set_implementation (frame->resource, &frame_impl, frame,
                                  frame_destroyed);

  wayland_output = output_resource ?
    meta_wayland_output_from_resource (output_resource) : NULL;
  if (wayland_output)
    monitor = meta_wayland_output_get_monitor (wayland_output);

  if (monitor)
    {
      frame->monitor = monitor;
      g_object_add_weak_pointer (G_OBJECT (monitor),
                                 (gpointer *) &frame->monitor);
    }

  if (has_region)
    {
      MtkRectangle layout, wanted, clipped;

      logical_monitor = monitor ? meta_monitor_get_logical_monitor (monitor)
                                : NULL;
      if (!logical_monitor || width <= 0 || height <= 0)
        {
          failed = TRUE;
        }
      else
        {
          layout = meta_logical_monitor_get_layout (logical_monitor);
          wanted = (MtkRectangle) { x, y, width, height };
          layout.x = 0;
          layout.y = 0;
          if (!mtk_rectangle_intersect (&layout, &wanted, &clipped))
            failed = TRUE;
          else
            frame->region = clipped;
        }
    }

  if (!failed &&
      !frame_get_capture (frame, &rect, &scale, &buf_width, &buf_height))
    failed = TRUE;

  if (failed)
    {
      frame_fail (frame);
      return;
    }

  frame->width = buf_width;
  frame->height = buf_height;

  zwlr_screencopy_frame_v1_send_buffer (frame->resource,
                                        WL_SHM_FORMAT_ARGB8888,
                                        buf_width, buf_height,
                                        buf_width * 4);
  if (wl_resource_get_version (frame->resource) >= 3)
    zwlr_screencopy_frame_v1_send_buffer_done (frame->resource);
}

static void
manager_capture_output (struct wl_client   *client,
                        struct wl_resource *resource,
                        uint32_t            frame,
                        int32_t             overlay_cursor,
                        struct wl_resource *output)
{
  create_frame (client, resource, frame, overlay_cursor, output,
                FALSE, 0, 0, 0, 0);
}

static void
manager_capture_output_region (struct wl_client   *client,
                               struct wl_resource *resource,
                               uint32_t            frame,
                               int32_t             overlay_cursor,
                               struct wl_resource *output,
                               int32_t             x,
                               int32_t             y,
                               int32_t             width,
                               int32_t             height)
{
  create_frame (client, resource, frame, overlay_cursor, output,
                TRUE, x, y, width, height);
}

static void
manager_destroy (struct wl_client   *client,
                 struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct zwlr_screencopy_manager_v1_interface manager_impl = {
  manager_capture_output,
  manager_capture_output_region,
  manager_destroy,
};

static void
bind_manager (struct wl_client *client,
              void             *data,
              uint32_t          version,
              uint32_t          id)
{
  struct wl_resource *resource;

  resource = wl_resource_create (client,
                                 &zwlr_screencopy_manager_v1_interface,
                                 MIN (version, SCREENCOPY_VERSION), id);
  if (!resource)
    {
      wl_client_post_no_memory (client);
      return;
    }
  wl_resource_set_implementation (resource, &manager_impl, data, NULL);
}

MetaScreencopy *
meta_screencopy_new (MetaPlugin *plugin)
{
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaContext *context = meta_display_get_context (display);
  MetaWaylandCompositor *compositor =
    meta_context_get_wayland_compositor (context);
  MetaScreencopy *self;

  if (!compositor ||
      !meta_plugin_config_protocol_enabled ("screencopy", FALSE))
    return NULL;

  self = g_new0 (MetaScreencopy, 1);
  self->backend = meta_context_get_backend (context);
  self->global =
    wl_global_create (meta_wayland_compositor_get_wayland_display (compositor),
                      &zwlr_screencopy_manager_v1_interface,
                      SCREENCOPY_VERSION, self, bind_manager);
  if (!self->global)
    {
      g_free (self);
      return NULL;
    }
  return self;
}

void
meta_screencopy_free (MetaScreencopy *self)
{
  if (!self)
    return;

  /* Frames only reference the backend, which outlives the plugin. */
  wl_global_destroy (self->global);
  g_free (self);
}
