/*
 * wlr-output-power-management-unstable-v1 for the default plugin.
 *
 * Mutter only has one global power-save mode (MetaPowerSave) for all
 * displays, so the per-output protocol is mapped onto it:
 *
 *  - Each output remembers whether a client asked for it to be off. That
 *    request outlives the control object, because one-shot clients such as
 *    `dms dpms off` destroy their control right after set_mode.
 *  - The global mode is OFF once every active output has been asked to be
 *    off, and ON as soon as any of them is asked to be on. Turning only one
 *    of several outputs off is therefore remembered but has no visible
 *    effect (the "mode" event still reports the real state).
 *  - The "mode" event of every control follows the global mode, so a wake
 *    by other means (user activity, D-Bus) is reported to clients.
 *  - Outputs that are not backed by a known monitor get "failed".
 */

#include "config.h"

#include "compositor/mutterland/output-power.h"

#include <wayland-server.h>

#include "backends/meta-backend-private.h"
#include "backends/meta-display-config-shared.h"
#include "backends/meta-monitor-manager-private.h"
#include "backends/meta-monitor-private.h"
#include "compositor/mutterland/plugin-config.h"
#include "meta/display.h"
#include "meta/meta-backend.h"
#include "meta/meta-context.h"
#include "meta/meta-wayland-compositor.h"
#include "wayland/meta-wayland-outputs.h"
#include "wlr-output-power-management-unstable-v1-server-protocol.h"

struct _MetaOutputPower
{
  MetaBackend *backend;
  struct wl_global *global;
  gulong power_save_id;
  GHashTable *off_connectors; /* char* connector, requested off */
  GList *controls;
};

typedef struct
{
  MetaOutputPower *self;
  struct wl_resource *resource;
  char *connector;
} Control;

static MetaMonitorManager *
get_manager (MetaOutputPower *self)
{
  return meta_backend_get_monitor_manager (self->backend);
}

static gboolean
global_is_off (MetaOutputPower *self)
{
  return meta_monitor_manager_get_power_save_mode (get_manager (self)) !=
         META_POWER_SAVE_ON;
}

static void
send_mode (Control *control)
{
  zwlr_output_power_v1_send_mode (control->resource,
                                  global_is_off (control->self)
                                  ? ZWLR_OUTPUT_POWER_V1_MODE_OFF
                                  : ZWLR_OUTPUT_POWER_V1_MODE_ON);
}

static void
send_all_modes (MetaOutputPower *self)
{
  GList *l;

  for (l = self->controls; l; l = l->next)
    send_mode (l->data);
}

/* Decide the global mode from the per-output requests. */
static void
apply_requests (MetaOutputPower *self)
{
  MetaMonitorManager *manager = get_manager (self);
  gboolean all_off = TRUE, any = FALSE;
  GList *l;

  for (l = meta_monitor_manager_get_monitors (manager); l; l = l->next)
    {
      MetaMonitor *monitor = l->data;

      if (!meta_monitor_is_active (monitor))
        continue;

      any = TRUE;
      if (!g_hash_table_contains (self->off_connectors,
                                  meta_monitor_get_connector (monitor)))
        all_off = FALSE;
    }

  if (any && all_off)
    {
      if (!global_is_off (self))
        meta_monitor_manager_set_power_save_mode (manager, META_POWER_SAVE_OFF);
    }
  else if (global_is_off (self))
    {
      meta_monitor_manager_set_power_save_mode (manager, META_POWER_SAVE_ON);
    }

  send_all_modes (self);
}

static void
control_destroyed (struct wl_resource *resource)
{
  Control *control = wl_resource_get_user_data (resource);

  if (control->self)
    control->self->controls = g_list_remove (control->self->controls, control);
  g_free (control->connector);
  g_free (control);
}

static void
control_set_mode (struct wl_client   *client,
                  struct wl_resource *resource,
                  uint32_t            mode)
{
  Control *control = wl_resource_get_user_data (resource);
  MetaOutputPower *self = control->self;

  if (!self || !control->connector)
    return;

  switch (mode)
    {
    case ZWLR_OUTPUT_POWER_V1_MODE_OFF:
      g_hash_table_add (self->off_connectors, g_strdup (control->connector));
      break;
    case ZWLR_OUTPUT_POWER_V1_MODE_ON:
      g_hash_table_remove (self->off_connectors, control->connector);
      break;
    default:
      wl_resource_post_error (resource,
                              ZWLR_OUTPUT_POWER_V1_ERROR_INVALID_MODE,
                              "invalid power mode %u", mode);
      return;
    }

  apply_requests (self);
}

static void
control_destroy (struct wl_client   *client,
                 struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct zwlr_output_power_v1_interface control_impl = {
  control_set_mode,
  control_destroy,
};

static void
manager_get_output_power (struct wl_client   *client,
                          struct wl_resource *manager_resource,
                          uint32_t            id,
                          struct wl_resource *output_resource)
{
  MetaOutputPower *self = wl_resource_get_user_data (manager_resource);
  MetaWaylandOutput *wayland_output;
  MetaMonitor *monitor = NULL;
  Control *control;

  control = g_new0 (Control, 1);
  control->self = self;
  control->resource =
    wl_resource_create (client, &zwlr_output_power_v1_interface,
                        wl_resource_get_version (manager_resource), id);
  if (!control->resource)
    {
      g_free (control);
      wl_client_post_no_memory (client);
      return;
    }
  wl_resource_set_implementation (control->resource, &control_impl, control,
                                  control_destroyed);

  wayland_output = output_resource ?
    meta_wayland_output_from_resource (output_resource) : NULL;
  if (wayland_output)
    monitor = meta_wayland_output_get_monitor (wayland_output);

  if (!monitor || !meta_monitor_get_connector (monitor))
    {
      zwlr_output_power_v1_send_failed (control->resource);
      return;
    }

  control->connector = g_strdup (meta_monitor_get_connector (monitor));
  self->controls = g_list_prepend (self->controls, control);
  send_mode (control);
}

static void
manager_destroy (struct wl_client   *client,
                 struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct zwlr_output_power_manager_v1_interface manager_impl = {
  manager_get_output_power,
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
                                 &zwlr_output_power_manager_v1_interface,
                                 1, id);
  if (!resource)
    {
      wl_client_post_no_memory (client);
      return;
    }
  wl_resource_set_implementation (resource, &manager_impl, data, NULL);
}

static void
on_power_save_mode_changed (MetaMonitorManager *manager,
                            MetaPowerSaveChangeReason reason,
                            MetaOutputPower    *self)
{
  /* Woken (or blanked) by something else: forget the per-output requests
   * so the next request starts from the real state. */
  if (!global_is_off (self))
    g_hash_table_remove_all (self->off_connectors);

  send_all_modes (self);
}

MetaOutputPower *
meta_output_power_new (MetaPlugin *plugin)
{
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaContext *context = meta_display_get_context (display);
  MetaWaylandCompositor *compositor =
    meta_context_get_wayland_compositor (context);
  MetaBackend *backend = meta_context_get_backend (context);
  MetaOutputPower *self;

  if (!compositor ||
      !meta_plugin_config_protocol_enabled ("output_power", TRUE))
    return NULL;

  self = g_new0 (MetaOutputPower, 1);
  self->backend = backend;
  self->off_connectors = g_hash_table_new_full (g_str_hash, g_str_equal,
                                                g_free, NULL);
  self->global =
    wl_global_create (meta_wayland_compositor_get_wayland_display (compositor),
                      &zwlr_output_power_manager_v1_interface,
                      1, self, bind_manager);
  if (!self->global)
    {
      g_hash_table_unref (self->off_connectors);
      g_free (self);
      return NULL;
    }

  self->power_save_id =
    g_signal_connect (get_manager (self), "power-save-mode-changed",
                      G_CALLBACK (on_power_save_mode_changed), self);
  return self;
}

void
meta_output_power_free (MetaOutputPower *self)
{
  GList *l;

  if (!self)
    return;

  g_clear_signal_handler (&self->power_save_id, get_manager (self));

  for (l = self->controls; l; l = l->next)
    ((Control *) l->data)->self = NULL;
  g_clear_pointer (&self->controls, g_list_free);

  wl_global_destroy (self->global);
  g_hash_table_unref (self->off_connectors);
  g_free (self);
}
