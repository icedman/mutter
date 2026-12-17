/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * wlr-output-management-unstable-v1, version 4.
 *
 * Reports every MetaMonitor as a head (with its modes and, when active, its
 * logical monitor state) and applies configurations through the same
 * MetaMonitorsConfig path that org.gnome.Mutter.DisplayConfig uses
 * (ApplyMonitorsConfig), so validation is identical.
 *
 * Notes on how the protocol maps onto Mutter:
 *  - The serial is ours and is bumped on every "monitors-changed". A
 *    configuration made against an older serial is answered with `cancelled`.
 *  - `test` is META_MONITORS_CONFIG_METHOD_VERIFY, `apply` is TEMPORARY: the
 *    layout takes effect without a confirmation dialog and is not written to
 *    monitors.xml. Hotplug may replace it, as with any temporary config.
 *  - Heads are resolved by connector and mode spec at apply time; no
 *    MetaMonitor or MetaMonitorMode pointers are kept across serials.
 *  - Mutter needs one primary monitor. The current primary is kept if it is
 *    still enabled, otherwise the first enabled head becomes primary.
 *  - set_custom_mode is accepted only if it names an existing mode (within
 *    0.5 Hz); adaptive sync can't be enabled.
 *  - Mutter only accepts the scales it lists as supported for a mode, so the
 *    requested wl_fixed scale is snapped to the nearest one (within 0.01).
 *  - Heads that share a position, scale and transform are merged into one
 *    logical monitor (mirroring).
 */

#include "config.h"

#include "compositor/mutterland/output-management.h"

#include <math.h>
#include <wayland-server.h>

#include "backends/meta-backend-private.h"
#include "backends/meta-logical-monitor-private.h"
#include "backends/meta-monitor-config-manager.h"
#include "backends/meta-monitor-manager-private.h"
#include "backends/meta-monitor-private.h"
#include "compositor/mutterland/plugin-config.h"
#include "meta/display.h"
#include "meta/meta-backend.h"
#include "meta/meta-context.h"
#include "meta/meta-monitor-manager.h"
#include "meta/meta-wayland-compositor.h"

#include "wlr-output-management-unstable-v1-server-protocol.h"

#define OUTPUT_MANAGER_VERSION 4
#define SCALE_TOLERANCE 0.01f
#define REFRESH_TOLERANCE_MHZ 500

typedef struct _ManagerRes ManagerRes;
typedef struct _HeadRes HeadRes;

struct _MetaOutputManagement
{
  MetaMonitorManager *monitor_manager;
  struct wl_global *global;
  gulong monitors_changed_id;
  uint32_t serial;
  GList *managers;
  GList *configs;
};

struct _ManagerRes
{
  MetaOutputManagement *self;
  struct wl_resource *resource;
  GList *heads;
  gboolean stopped;
};

typedef struct
{
  HeadRes *head;                 /* NULL once the head is gone */
  struct wl_resource *resource;
  char *connector;
  MetaMonitorModeSpec spec;
  gboolean finished;
} ModeRes;

struct _HeadRes
{
  ManagerRes *manager;           /* NULL once finished */
  struct wl_resource *resource;
  char *connector;
  GList *modes;
  gboolean finished;
};

typedef struct
{
  MetaOutputManagement *self;
  struct wl_resource *resource;
  uint32_t serial;
  gboolean used;
  GList *heads;                  /* ConfigHead */
} ConfigRes;

typedef struct
{
  ConfigRes *config;             /* NULL once the configuration is destroyed */
  struct wl_resource *resource;  /* NULL for disabled heads */
  char *connector;
  gboolean enabled;
  gboolean has_mode;
  MetaMonitorModeSpec mode;
  gboolean has_custom_mode;
  int custom_width, custom_height, custom_refresh_mhz;
  gboolean has_position;
  int x, y;
  gboolean has_transform;
  int32_t transform;
  gboolean has_scale;
  double scale;
  gboolean adaptive_sync;
} ConfigHead;

/* --- helpers ---------------------------------------------------------- */

static MetaMonitor *
find_monitor (MetaOutputManagement *self,
              const char           *connector)
{
  GList *l;

  for (l = meta_monitor_manager_get_monitors (self->monitor_manager); l; l = l->next)
    {
      MetaMonitor *monitor = l->data;

      if (g_strcmp0 (meta_monitor_get_connector (monitor), connector) == 0)
        return monitor;
    }

  return NULL;
}

static int
refresh_mhz (const MetaMonitorModeSpec *spec)
{
  return (int) roundf (spec->refresh_rate * 1000.0f);
}

/* --- modes ------------------------------------------------------------ */

static void
mode_release (struct wl_client   *client,
              struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct zwlr_output_mode_v1_interface mode_interface = {
  .release = mode_release,
};

static void
mode_destroyed (struct wl_resource *resource)
{
  ModeRes *mode = wl_resource_get_user_data (resource);

  if (mode->head)
    mode->head->modes = g_list_remove (mode->head->modes, mode);
  g_free (mode->connector);
  g_free (mode);
}

/* --- heads ------------------------------------------------------------ */

static void
head_release (struct wl_client   *client,
              struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct zwlr_output_head_v1_interface head_interface = {
  .release = head_release,
};

static void
head_destroyed (struct wl_resource *resource)
{
  HeadRes *head = wl_resource_get_user_data (resource);
  GList *l;

  if (head->manager)
    head->manager->heads = g_list_remove (head->manager->heads, head);

  for (l = head->modes; l; l = l->next)
    ((ModeRes *) l->data)->head = NULL;
  g_list_free (head->modes);

  g_free (head->connector);
  g_free (head);
}

static void
head_finish (HeadRes *head)
{
  GList *l;

  if (head->finished)
    return;

  for (l = head->modes; l; l = l->next)
    {
      ModeRes *mode = l->data;

      if (!mode->finished)
        {
          zwlr_output_mode_v1_send_finished (mode->resource);
          mode->finished = TRUE;
        }
    }

  zwlr_output_head_v1_send_finished (head->resource);
  head->finished = TRUE;
  if (head->manager)
    head->manager->heads = g_list_remove (head->manager->heads, head);
  head->manager = NULL;
}

static void
send_mode (HeadRes         *head,
           MetaMonitor     *monitor,
           MetaMonitorMode *monitor_mode)
{
  struct wl_client *client = wl_resource_get_client (head->resource);
  MetaMonitorMode *preferred = meta_monitor_get_preferred_mode (monitor);
  int width, height;
  ModeRes *mode = g_new0 (ModeRes, 1);

  mode->head = head;
  mode->connector = g_strdup (head->connector);
  mode->spec = *meta_monitor_mode_get_spec (monitor_mode);
  mode->resource =
    wl_resource_create (client, &zwlr_output_mode_v1_interface,
                        wl_resource_get_version (head->resource), 0);
  wl_resource_set_implementation (mode->resource, &mode_interface, mode,
                                  mode_destroyed);
  head->modes = g_list_append (head->modes, mode);

  zwlr_output_head_v1_send_mode (head->resource, mode->resource);

  meta_monitor_mode_get_resolution (monitor_mode, &width, &height);
  zwlr_output_mode_v1_send_size (mode->resource, width, height);
  zwlr_output_mode_v1_send_refresh (mode->resource, refresh_mhz (&mode->spec));
  if (monitor_mode == preferred)
    zwlr_output_mode_v1_send_preferred (mode->resource);
}

static ModeRes *
find_mode_res (HeadRes                   *head,
               const MetaMonitorModeSpec *spec)
{
  GList *l;

  for (l = head->modes; l; l = l->next)
    {
      ModeRes *mode = l->data;

      if (mode->spec.width == spec->width &&
          mode->spec.height == spec->height &&
          refresh_mhz (&mode->spec) == refresh_mhz (spec) &&
          mode->spec.flags == spec->flags)
        return mode;
    }

  return NULL;
}

static void
send_head (ManagerRes  *manager,
           MetaMonitor *monitor)
{
  struct wl_client *client = wl_resource_get_client (manager->resource);
  int version = wl_resource_get_version (manager->resource);
  MetaLogicalMonitor *logical = meta_monitor_get_logical_monitor (monitor);
  gboolean active = meta_monitor_is_active (monitor) && logical;
  HeadRes *head = g_new0 (HeadRes, 1);
  int width_mm, height_mm;
  const char *text;
  GList *l;

  head->manager = manager;
  head->connector = g_strdup (meta_monitor_get_connector (monitor));
  head->resource = wl_resource_create (client, &zwlr_output_head_v1_interface,
                                       version, 0);
  wl_resource_set_implementation (head->resource, &head_interface, head,
                                  head_destroyed);
  manager->heads = g_list_append (manager->heads, head);

  zwlr_output_manager_v1_send_head (manager->resource, head->resource);

  zwlr_output_head_v1_send_name (head->resource, head->connector);
  zwlr_output_head_v1_send_description (head->resource,
                                        meta_monitor_get_display_name (monitor));

  meta_monitor_get_physical_dimensions (monitor, &width_mm, &height_mm);
  if (width_mm > 0 && height_mm > 0)
    zwlr_output_head_v1_send_physical_size (head->resource, width_mm, height_mm);

  for (l = meta_monitor_get_modes (monitor); l; l = l->next)
    send_mode (head, monitor, l->data);

  zwlr_output_head_v1_send_enabled (head->resource, active);
  if (active)
    {
      MetaMonitorMode *current = meta_monitor_get_current_mode (monitor);
      ModeRes *mode = current ?
        find_mode_res (head, meta_monitor_mode_get_spec (current)) : NULL;
      MtkRectangle layout = meta_logical_monitor_get_layout (logical);

      if (mode)
        zwlr_output_head_v1_send_current_mode (head->resource, mode->resource);
      zwlr_output_head_v1_send_position (head->resource, layout.x, layout.y);
      zwlr_output_head_v1_send_transform (head->resource,
                                          meta_logical_monitor_get_transform (logical));
      zwlr_output_head_v1_send_scale (head->resource,
                                      wl_fixed_from_double (meta_logical_monitor_get_scale (logical)));
    }

  if (version >= ZWLR_OUTPUT_HEAD_V1_MAKE_SINCE_VERSION)
    {
      if ((text = meta_monitor_get_vendor (monitor)))
        zwlr_output_head_v1_send_make (head->resource, text);
      if ((text = meta_monitor_get_product (monitor)))
        zwlr_output_head_v1_send_model (head->resource, text);
      if ((text = meta_monitor_get_serial (monitor)))
        zwlr_output_head_v1_send_serial_number (head->resource, text);
    }

  if (version >= ZWLR_OUTPUT_HEAD_V1_ADAPTIVE_SYNC_SINCE_VERSION)
    zwlr_output_head_v1_send_adaptive_sync (head->resource,
                                            ZWLR_OUTPUT_HEAD_V1_ADAPTIVE_SYNC_STATE_DISABLED);
}

static void
send_state (MetaOutputManagement *self,
            ManagerRes           *manager)
{
  GList *l;

  for (l = meta_monitor_manager_get_monitors (self->monitor_manager); l; l = l->next)
    send_head (manager, l->data);

  zwlr_output_manager_v1_send_done (manager->resource, self->serial);
}

static void
on_monitors_changed (MetaMonitorManager   *monitor_manager,
                     MetaOutputManagement *self)
{
  GList *l;

  self->serial++;

  for (l = self->managers; l; l = l->next)
    {
      ManagerRes *manager = l->data;

      while (manager->heads)
        head_finish (manager->heads->data);

      send_state (self, manager);
    }
}

/* --- configuration ---------------------------------------------------- */

static void
config_head_free (ConfigHead *ch)
{
  g_free (ch->connector);
  g_free (ch);
}

static void
config_head_destroyed (struct wl_resource *resource)
{
  ConfigHead *ch = wl_resource_get_user_data (resource);

  ch->resource = NULL;
  /* Kept in the configuration's list (the enable is still in effect); freed
   * with it. If the configuration is already gone we own it. */
  if (!ch->config)
    config_head_free (ch);
}

static void
config_head_set_mode (struct wl_client   *client,
                      struct wl_resource *resource,
                      struct wl_resource *mode_resource)
{
  ConfigHead *ch = wl_resource_get_user_data (resource);
  ModeRes *mode = wl_resource_get_user_data (mode_resource);

  if (ch->has_mode || ch->has_custom_mode)
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_HEAD_V1_ERROR_ALREADY_SET,
                              "mode already set");
      return;
    }

  if (g_strcmp0 (mode->connector, ch->connector) != 0)
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_HEAD_V1_ERROR_INVALID_MODE,
                              "mode belongs to a different head");
      return;
    }

  ch->has_mode = TRUE;
  ch->mode = mode->spec;
}

static void
config_head_set_custom_mode (struct wl_client   *client,
                             struct wl_resource *resource,
                             int32_t             width,
                             int32_t             height,
                             int32_t             refresh)
{
  ConfigHead *ch = wl_resource_get_user_data (resource);

  if (ch->has_mode || ch->has_custom_mode)
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_HEAD_V1_ERROR_ALREADY_SET,
                              "mode already set");
      return;
    }

  if (width <= 0 || height <= 0 || refresh < 0)
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_HEAD_V1_ERROR_INVALID_CUSTOM_MODE,
                              "invalid custom mode");
      return;
    }

  ch->has_custom_mode = TRUE;
  ch->custom_width = width;
  ch->custom_height = height;
  ch->custom_refresh_mhz = refresh;
}

static void
config_head_set_position (struct wl_client   *client,
                          struct wl_resource *resource,
                          int32_t             x,
                          int32_t             y)
{
  ConfigHead *ch = wl_resource_get_user_data (resource);

  if (ch->has_position)
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_HEAD_V1_ERROR_ALREADY_SET,
                              "position already set");
      return;
    }

  ch->has_position = TRUE;
  ch->x = x;
  ch->y = y;
}

static void
config_head_set_transform (struct wl_client   *client,
                           struct wl_resource *resource,
                           int32_t             transform)
{
  ConfigHead *ch = wl_resource_get_user_data (resource);

  if (ch->has_transform)
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_HEAD_V1_ERROR_ALREADY_SET,
                              "transform already set");
      return;
    }

  if (transform < WL_OUTPUT_TRANSFORM_NORMAL ||
      transform > WL_OUTPUT_TRANSFORM_FLIPPED_270)
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_HEAD_V1_ERROR_INVALID_TRANSFORM,
                              "invalid transform %d", transform);
      return;
    }

  ch->has_transform = TRUE;
  ch->transform = transform;
}

static void
config_head_set_scale (struct wl_client   *client,
                       struct wl_resource *resource,
                       wl_fixed_t          scale)
{
  ConfigHead *ch = wl_resource_get_user_data (resource);

  if (ch->has_scale)
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_HEAD_V1_ERROR_ALREADY_SET,
                              "scale already set");
      return;
    }

  if (wl_fixed_to_double (scale) <= 0.0)
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_HEAD_V1_ERROR_INVALID_SCALE,
                              "invalid scale");
      return;
    }

  ch->has_scale = TRUE;
  ch->scale = wl_fixed_to_double (scale);
}

static void
config_head_set_adaptive_sync (struct wl_client   *client,
                               struct wl_resource *resource,
                               uint32_t            state)
{
  ConfigHead *ch = wl_resource_get_user_data (resource);

  if (state > ZWLR_OUTPUT_HEAD_V1_ADAPTIVE_SYNC_STATE_ENABLED)
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_HEAD_V1_ERROR_INVALID_ADAPTIVE_SYNC_STATE,
                              "invalid adaptive sync state");
      return;
    }

  ch->adaptive_sync = state == ZWLR_OUTPUT_HEAD_V1_ADAPTIVE_SYNC_STATE_ENABLED;
}

static const struct zwlr_output_configuration_head_v1_interface config_head_interface = {
  .set_mode = config_head_set_mode,
  .set_custom_mode = config_head_set_custom_mode,
  .set_position = config_head_set_position,
  .set_transform = config_head_set_transform,
  .set_scale = config_head_set_scale,
  .set_adaptive_sync = config_head_set_adaptive_sync,
};

static ConfigHead *
config_find_head (ConfigRes  *config,
                  const char *connector)
{
  GList *l;

  for (l = config->heads; l; l = l->next)
    {
      ConfigHead *ch = l->data;

      if (g_strcmp0 (ch->connector, connector) == 0)
        return ch;
    }

  return NULL;
}

static void
config_enable_head (struct wl_client   *client,
                    struct wl_resource *resource,
                    uint32_t            id,
                    struct wl_resource *head_resource)
{
  ConfigRes *config = wl_resource_get_user_data (resource);
  HeadRes *head = wl_resource_get_user_data (head_resource);
  ConfigHead *ch;

  if (config->used)
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_V1_ERROR_ALREADY_USED,
                              "configuration already applied or tested");
      return;
    }

  if (config_find_head (config, head->connector))
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_V1_ERROR_ALREADY_CONFIGURED_HEAD,
                              "head already configured");
      return;
    }

  ch = g_new0 (ConfigHead, 1);
  ch->config = config;
  ch->connector = g_strdup (head->connector);
  ch->enabled = TRUE;
  ch->resource =
    wl_resource_create (client, &zwlr_output_configuration_head_v1_interface,
                        wl_resource_get_version (resource), id);
  if (!ch->resource)
    {
      config_head_free (ch);
      wl_resource_post_no_memory (resource);
      return;
    }

  wl_resource_set_implementation (ch->resource, &config_head_interface, ch,
                                  config_head_destroyed);
  config->heads = g_list_append (config->heads, ch);
}

static void
config_disable_head (struct wl_client   *client,
                     struct wl_resource *resource,
                     struct wl_resource *head_resource)
{
  ConfigRes *config = wl_resource_get_user_data (resource);
  HeadRes *head = wl_resource_get_user_data (head_resource);
  ConfigHead *ch;

  if (config->used)
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_V1_ERROR_ALREADY_USED,
                              "configuration already applied or tested");
      return;
    }

  if (config_find_head (config, head->connector))
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_V1_ERROR_ALREADY_CONFIGURED_HEAD,
                              "head already configured");
      return;
    }

  ch = g_new0 (ConfigHead, 1);
  ch->config = config;
  ch->connector = g_strdup (head->connector);
  config->heads = g_list_append (config->heads, ch);
}

static MetaMonitorMode *
resolve_mode (MetaMonitor  *monitor,
              ConfigHead   *ch,
              GError      **error)
{
  MetaMonitorMode *mode = NULL;

  if (ch->has_mode)
    {
      mode = meta_monitor_get_mode_from_spec (monitor, &ch->mode);
    }
  else if (ch->has_custom_mode)
    {
      GList *l;

      for (l = meta_monitor_get_modes (monitor); l; l = l->next)
        {
          MetaMonitorMode *candidate = l->data;
          const MetaMonitorModeSpec *spec = meta_monitor_mode_get_spec (candidate);

          if (spec->width != ch->custom_width ||
              spec->height != ch->custom_height)
            continue;

          if (ch->custom_refresh_mhz != 0 &&
              abs (refresh_mhz (spec) - ch->custom_refresh_mhz) > REFRESH_TOLERANCE_MHZ)
            continue;

          if (!mode ||
              refresh_mhz (spec) > refresh_mhz (meta_monitor_mode_get_spec (mode)))
            mode = candidate;
        }

      if (!mode)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                       "Custom mode %dx%d@%d is not supported",
                       ch->custom_width, ch->custom_height,
                       ch->custom_refresh_mhz);
          return NULL;
        }
    }
  else
    {
      mode = meta_monitor_get_current_mode (monitor);
      if (!mode)
        mode = meta_monitor_get_preferred_mode (monitor);
    }

  if (!mode)
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                 "Mode not found for %s", meta_monitor_get_connector (monitor));

  return mode;
}

static gboolean
snap_scale (MetaOutputManagement   *self,
            MetaMonitor            *monitor,
            MetaMonitorMode        *mode,
            double                  requested,
            float                  *out_scale,
            GError                **error)
{
  MetaLogicalMonitorLayoutMode layout_mode =
    meta_monitor_manager_get_layout_mode (self->monitor_manager);
  g_autofree float *scales = NULL;
  int n_scales, i;
  float best = 0.0f, best_delta = G_MAXFLOAT;

  scales = meta_monitor_manager_calculate_supported_scales (self->monitor_manager,
                                                            layout_mode,
                                                            monitor, mode,
                                                            &n_scales);
  for (i = 0; i < n_scales; i++)
    {
      float delta = fabsf (scales[i] - (float) requested);

      if (delta < best_delta)
        {
          best_delta = delta;
          best = scales[i];
        }
    }

  if (best_delta > SCALE_TOLERANCE)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Scale %g is not supported for %s", requested,
                   meta_monitor_get_connector (monitor));
      return FALSE;
    }

  *out_scale = best;
  return TRUE;
}

static MetaMonitorsConfig *
build_monitors_config (ConfigRes  *config,
                       GError    **error)
{
  MetaOutputManagement *self = config->self;
  MetaMonitorManager *manager = self->monitor_manager;
  MetaLogicalMonitorLayoutMode layout_mode =
    meta_monitor_manager_get_layout_mode (manager);
  MetaLogicalMonitor *primary_logical =
    meta_monitor_manager_get_primary_logical_monitor (manager);
  GList *logical_configs = NULL;
  GList *disabled_specs = NULL;
  MetaMonitorsConfig *monitors_config;
  GList *l;

  for (l = config->heads; l; l = l->next)
    {
      ConfigHead *ch = l->data;
      MetaMonitor *monitor = find_monitor (self, ch->connector);
      MetaLogicalMonitor *current_logical;
      MetaMonitorMode *mode;
      MetaMonitorConfig *monitor_config;
      MetaLogicalMonitorConfig *logical_config = NULL;
      MtkMonitorTransform transform;
      MtkRectangle layout = { 0 };
      float scale;
      int width, height;
      GList *m;

      if (!monitor)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                       "Output %s is gone", ch->connector);
          goto fail;
        }

      if (!ch->enabled)
        {
          disabled_specs =
            g_list_append (disabled_specs,
                           meta_monitor_spec_clone (meta_monitor_get_spec (monitor)));
          continue;
        }

      if (ch->adaptive_sync)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                       "Adaptive sync is not supported");
          goto fail;
        }

      mode = resolve_mode (monitor, ch, error);
      if (!mode)
        goto fail;

      current_logical = meta_monitor_is_active (monitor) ?
        meta_monitor_get_logical_monitor (monitor) : NULL;

      if (ch->has_position)
        {
          layout.x = ch->x;
          layout.y = ch->y;
        }
      else if (current_logical)
        {
          MtkRectangle current = meta_logical_monitor_get_layout (current_logical);

          layout.x = current.x;
          layout.y = current.y;
        }

      if (ch->has_transform)
        transform = (MtkMonitorTransform) ch->transform;
      else if (current_logical)
        transform = meta_logical_monitor_get_transform (current_logical);
      else
        transform = MTK_MONITOR_TRANSFORM_NORMAL;

      if (ch->has_scale)
        {
          if (!snap_scale (self, monitor, mode, ch->scale, &scale, error))
            goto fail;
        }
      else if (current_logical)
        scale = meta_logical_monitor_get_scale (current_logical);
      else
        scale = meta_monitor_manager_calculate_monitor_mode_scale (manager,
                                                                   layout_mode,
                                                                   monitor,
                                                                   mode);

      meta_monitor_mode_get_resolution (mode, &width, &height);
      if (mtk_monitor_transform_is_rotated (transform))
        {
          int tmp = width;

          width = height;
          height = tmp;
        }
      if (layout_mode == META_LOGICAL_MONITOR_LAYOUT_MODE_LOGICAL)
        {
          width = (int) roundf (width / scale);
          height = (int) roundf (height / scale);
        }
      layout.width = width;
      layout.height = height;

      monitor_config = g_new0 (MetaMonitorConfig, 1);
      *monitor_config = (MetaMonitorConfig) {
        .monitor_spec = meta_monitor_spec_clone (meta_monitor_get_spec (monitor)),
        .mode_spec = g_memdup2 (meta_monitor_mode_get_spec (mode),
                                sizeof (MetaMonitorModeSpec)),
        .color_mode = META_COLOR_MODE_DEFAULT,
        .rgb_range = META_OUTPUT_RGB_RANGE_UNKNOWN,
      };

      if (!meta_verify_monitor_config (monitor_config, error))
        {
          meta_monitor_config_free (monitor_config);
          goto fail;
        }

      /* Heads at the same place with the same scale/transform are mirrors. */
      for (m = logical_configs; m; m = m->next)
        {
          MetaLogicalMonitorConfig *other = m->data;

          if (mtk_rectangle_equal (&other->layout, &layout) &&
              other->scale == scale && other->transform == transform)
            {
              logical_config = other;
              break;
            }
        }

      if (logical_config)
        {
          logical_config->monitor_configs =
            g_list_append (logical_config->monitor_configs, monitor_config);
        }
      else
        {
          logical_config = g_new0 (MetaLogicalMonitorConfig, 1);
          *logical_config = (MetaLogicalMonitorConfig) {
            .layout = layout,
            .transform = transform,
            .scale = scale,
            .monitor_configs = g_list_append (NULL, monitor_config),
          };
          logical_configs = g_list_append (logical_configs, logical_config);
        }

      if (current_logical && current_logical == primary_logical)
        logical_config->is_primary = TRUE;
    }

  if (!logical_configs)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "At least one output must stay enabled");
      goto fail;
    }

  /* Mutter requires exactly one primary monitor. */
  {
    gboolean have_primary = FALSE;

    for (l = logical_configs; l; l = l->next)
      {
        MetaLogicalMonitorConfig *logical_config = l->data;

        if (logical_config->is_primary)
          {
            if (have_primary)
              logical_config->is_primary = FALSE;
            have_primary = TRUE;
          }
      }

    if (!have_primary)
      ((MetaLogicalMonitorConfig *) logical_configs->data)->is_primary = TRUE;
  }

  for (l = logical_configs; l; l = l->next)
    {
      if (!meta_verify_logical_monitor_config (l->data, layout_mode, manager,
                                               error))
        goto fail;
    }

  monitors_config = meta_monitors_config_new_full (logical_configs,
                                                   disabled_specs, NULL,
                                                   layout_mode,
                                                   META_MONITORS_CONFIG_FLAG_NONE);
  if (!meta_verify_monitors_config (monitors_config, manager, error))
    {
      g_object_unref (monitors_config);
      return NULL;
    }

  return monitors_config;

fail:
  g_list_free_full (logical_configs,
                    (GDestroyNotify) meta_logical_monitor_config_free);
  g_list_free_full (disabled_specs, (GDestroyNotify) meta_monitor_spec_free);
  return NULL;
}

static void
config_run (struct wl_resource *resource,
            gboolean            test)
{
  ConfigRes *config = wl_resource_get_user_data (resource);
  MetaOutputManagement *self = config->self;
  g_autoptr (MetaMonitorsConfig) monitors_config = NULL;
  g_autoptr (GError) error = NULL;
  GList *l;

  if (config->used)
    {
      wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_V1_ERROR_ALREADY_USED,
                              "configuration already applied or tested");
      return;
    }
  config->used = TRUE;

  if (config->serial != self->serial)
    {
      zwlr_output_configuration_v1_send_cancelled (resource);
      return;
    }

  for (l = meta_monitor_manager_get_monitors (self->monitor_manager); l; l = l->next)
    {
      if (!config_find_head (config, meta_monitor_get_connector (l->data)))
        {
          wl_resource_post_error (resource, ZWLR_OUTPUT_CONFIGURATION_V1_ERROR_UNCONFIGURED_HEAD,
                                  "head %s was not configured",
                                  meta_monitor_get_connector (l->data));
          return;
        }
    }

  monitors_config = build_monitors_config (config, &error);
  if (!monitors_config ||
      !meta_monitor_manager_is_config_applicable (self->monitor_manager,
                                                  monitors_config, &error) ||
      !meta_monitor_manager_apply_monitors_config (self->monitor_manager,
                                                   monitors_config,
                                                   test ?
                                                   META_MONITORS_CONFIG_METHOD_VERIFY :
                                                   META_MONITORS_CONFIG_METHOD_TEMPORARY,
                                                   &error))
    {
      g_message ("Output management: %s failed: %s", test ? "test" : "apply",
                 error ? error->message : "unknown error");
      zwlr_output_configuration_v1_send_failed (resource);
      return;
    }

  zwlr_output_configuration_v1_send_succeeded (resource);
}

static void
config_apply (struct wl_client   *client,
              struct wl_resource *resource)
{
  config_run (resource, FALSE);
}

static void
config_test (struct wl_client   *client,
             struct wl_resource *resource)
{
  config_run (resource, TRUE);
}

static void
config_destroy_request (struct wl_client   *client,
                        struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct zwlr_output_configuration_v1_interface config_interface = {
  .enable_head = config_enable_head,
  .disable_head = config_disable_head,
  .apply = config_apply,
  .test = config_test,
  .destroy = config_destroy_request,
};

static void
config_destroyed (struct wl_resource *resource)
{
  ConfigRes *config = wl_resource_get_user_data (resource);
  GList *l;

  config->self->configs = g_list_remove (config->self->configs, config);

  for (l = config->heads; l; l = l->next)
    {
      ConfigHead *ch = l->data;

      ch->config = NULL;
      /* No wl_resource left for it (disabled head or already released). */
      if (!ch->resource)
        config_head_free (ch);
    }
  g_list_free (config->heads);
  g_free (config);
}

/* --- manager ---------------------------------------------------------- */

static void
manager_create_configuration (struct wl_client   *client,
                              struct wl_resource *resource,
                              uint32_t            id,
                              uint32_t            serial)
{
  ManagerRes *manager = wl_resource_get_user_data (resource);
  ConfigRes *config = g_new0 (ConfigRes, 1);

  config->self = manager->self;
  config->serial = serial;
  config->resource =
    wl_resource_create (client, &zwlr_output_configuration_v1_interface,
                        wl_resource_get_version (resource), id);
  if (!config->resource)
    {
      g_free (config);
      wl_resource_post_no_memory (resource);
      return;
    }

  wl_resource_set_implementation (config->resource, &config_interface, config,
                                  config_destroyed);
  manager->self->configs = g_list_append (manager->self->configs, config);
}

static void
manager_stop (struct wl_client   *client,
              struct wl_resource *resource)
{
  ManagerRes *manager = wl_resource_get_user_data (resource);

  if (manager->stopped)
    return;

  manager->stopped = TRUE;
  manager->self->managers = g_list_remove (manager->self->managers, manager);
  zwlr_output_manager_v1_send_finished (resource);
}

static const struct zwlr_output_manager_v1_interface manager_interface = {
  .create_configuration = manager_create_configuration,
  .stop = manager_stop,
};

static void
manager_destroyed (struct wl_resource *resource)
{
  ManagerRes *manager = wl_resource_get_user_data (resource);
  GList *l;

  if (manager->self)
    manager->self->managers = g_list_remove (manager->self->managers, manager);

  for (l = manager->heads; l; l = l->next)
    ((HeadRes *) l->data)->manager = NULL;
  g_list_free (manager->heads);
  g_free (manager);
}

static void
bind_manager (struct wl_client *client,
              void             *data,
              uint32_t          version,
              uint32_t          id)
{
  MetaOutputManagement *self = data;
  ManagerRes *manager = g_new0 (ManagerRes, 1);

  manager->self = self;
  manager->resource =
    wl_resource_create (client, &zwlr_output_manager_v1_interface,
                        MIN (version, OUTPUT_MANAGER_VERSION), id);
  if (!manager->resource)
    {
      g_free (manager);
      wl_client_post_no_memory (client);
      return;
    }

  wl_resource_set_implementation (manager->resource, &manager_interface,
                                  manager, manager_destroyed);
  self->managers = g_list_append (self->managers, manager);
  send_state (self, manager);
}

MetaOutputManagement *
meta_output_management_new (MetaPlugin *plugin)
{
  MetaOutputManagement *self;
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaContext *context = meta_display_get_context (display);
  MetaWaylandCompositor *compositor =
    meta_context_get_wayland_compositor (context);

  if (!compositor ||
      !meta_plugin_config_protocol_enabled ("output_management", TRUE))
    return NULL;

  self = g_new0 (MetaOutputManagement, 1);
  self->monitor_manager =
    meta_backend_get_monitor_manager (meta_context_get_backend (context));
  self->serial = 1;
  self->global =
    wl_global_create (meta_wayland_compositor_get_wayland_display (compositor),
                      &zwlr_output_manager_v1_interface,
                      OUTPUT_MANAGER_VERSION, self, bind_manager);
  if (!self->global)
    {
      g_free (self);
      return NULL;
    }

  self->monitors_changed_id =
    g_signal_connect (self->monitor_manager, "monitors-changed",
                      G_CALLBACK (on_monitors_changed), self);

  return self;
}

void
meta_output_management_free (MetaOutputManagement *self)
{
  if (!self)
    return;

  g_clear_signal_handler (&self->monitors_changed_id, self->monitor_manager);
  g_clear_pointer (&self->global, wl_global_destroy);

  /* Destroying a resource unlinks it from these lists. */
  while (self->managers)
    {
      ManagerRes *manager = self->managers->data;

      manager->self = NULL;
      self->managers = g_list_remove (self->managers, manager);
    }
  while (self->configs)
    {
      ConfigRes *config = self->configs->data;

      wl_resource_destroy (config->resource);
    }

  g_free (self);
}
