/*
 * wlr-gamma-control-unstable-v1 for the default plugin.
 *
 * This is a thin bridge onto the color manager's existing "calibration"
 * mode: while a control is active the color device stops applying its
 * own LUT (profile and night light) and the client's ramps are loaded
 * instead. When the control goes away a neutral LUT is loaded, then the color
 * device regenerates its own if it has a profile.
 *
 *  - One control per monitor. A second request gets "failed".
 *  - Outputs with no gamma LUT (e.g. virtual monitors) get "failed".
 *  - The controls are invalidated ("failed") when the monitor
 *    configuration changes, because the CRTC assignment may change.
 */

#include "config.h"

#include "compositor/mutterland/gamma-control.h"

#include <errno.h>
#include <unistd.h>
#include <wayland-server.h>

#include "backends/meta-backend-private.h"
#include "backends/meta-color-device.h"
#include "backends/meta-color-manager.h"
#include "backends/meta-crtc.h"
#include "backends/meta-monitor-manager-private.h"
#include "backends/meta-monitor-private.h"
#include "compositor/mutterland/plugin-config.h"
#include "meta/display.h"
#include "meta/meta-backend.h"
#include "meta/meta-context.h"
#include "meta/meta-wayland-compositor.h"
#include "wayland/meta-wayland-outputs.h"
#include "wlr-gamma-control-unstable-v1-server-protocol.h"

struct _MetaGammaControl
{
  MetaBackend *backend;
  struct wl_global *global;
  gulong monitors_changed_id;
  GList *controls;
};

typedef struct
{
  MetaGammaControl *self;
  struct wl_resource *resource;
  MetaMonitor *monitor;
  MetaColorDevice *device;
  size_t size;
  gboolean calibrating;
  char *connector;
  MetaGammaLut *last_lut;
} Control;

/* The color device only rewrites the LUT on stop if it has a profile, so drop
 * the client's ramps first or they would stay on screen. */
static void
control_reset_lut (Control *control)
{
  g_autofree uint16_t *ramp = NULL;
  g_autoptr (MetaGammaLut) lut = NULL;
  size_t i;

  if (!control->monitor || !meta_monitor_is_active (control->monitor) ||
      control->size < 2)
    return;

  ramp = g_new (uint16_t, control->size);
  for (i = 0; i < control->size; i++)
    ramp[i] = i * UINT16_MAX / (control->size - 1);

  lut = meta_gamma_lut_new (control->size, ramp, ramp, ramp);
  meta_color_device_set_calibration_lut (control->device, lut);
}

static void
control_stop (Control *control)
{
  if (control->calibrating && control->device)
    {
      control_reset_lut (control);
      meta_color_device_stop_calibration (control->device);
    }
  control->calibrating = FALSE;
}

static void
control_unref_objects (Control *control)
{
  if (control->monitor)
    g_object_remove_weak_pointer (G_OBJECT (control->monitor),
                                  (gpointer *) &control->monitor);
  if (control->device)
    g_object_remove_weak_pointer (G_OBJECT (control->device),
                                  (gpointer *) &control->device);
  control->monitor = NULL;
  control->device = NULL;
}

static void
control_fail (Control *control)
{
  control_stop (control);
  control_unref_objects (control);
  if (control->self)
    control->self->controls = g_list_remove (control->self->controls, control);
  zwlr_gamma_control_v1_send_failed (control->resource);
}

static void
control_destroyed (struct wl_resource *resource)
{
  Control *control = wl_resource_get_user_data (resource);

  control_stop (control);
  control_unref_objects (control);
  if (control->self)
    control->self->controls = g_list_remove (control->self->controls, control);
  g_clear_pointer (&control->last_lut, meta_gamma_lut_free);
  g_free (control->connector);
  g_free (control);
}

static gboolean
read_full (int     fd,
           void   *buf,
           size_t  len)
{
  uint8_t *p = buf;

  if (lseek (fd, 0, SEEK_SET) < 0)
    return FALSE;

  while (len > 0)
    {
      ssize_t n = read (fd, p, len);

      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        return FALSE;
      p += n;
      len -= n;
    }
  return TRUE;
}

static void
gamma_set_gamma (struct wl_client   *client,
                 struct wl_resource *resource,
                 int32_t             fd)
{
  Control *control = wl_resource_get_user_data (resource);
  g_autofree uint16_t *ramps = NULL;
  g_autoptr (MetaGammaLut) lut = NULL;
  size_t n;

  if (!control->monitor || !control->device)
    {
      close (fd);
      return;
    }

  n = control->size;
  ramps = g_new0 (uint16_t, n * 3);
  if (!read_full (fd, ramps, n * 3 * sizeof (uint16_t)))
    {
      close (fd);
      wl_resource_post_error (resource,
                              ZWLR_GAMMA_CONTROL_V1_ERROR_INVALID_GAMMA,
                              "gamma ramps have the wrong size");
      return;
    }
  close (fd);

  if (!control->calibrating)
    {
      g_autoptr (GError) error = NULL;

      if (!meta_color_device_start_calibration (control->device, &error))
        {
          g_message ("gamma-control: cannot take over %s: %s",
                     meta_monitor_get_connector (control->monitor),
                     error->message);
          control_fail (control);
          return;
        }
      control->calibrating = TRUE;
    }

  lut = meta_gamma_lut_new (n, ramps, ramps + n, ramps + 2 * n);
  meta_color_device_set_calibration_lut (control->device, lut);
  g_clear_pointer (&control->last_lut, meta_gamma_lut_free);
  control->last_lut = g_steal_pointer (&lut);
}

static void
gamma_destroy (struct wl_client   *client,
               struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct zwlr_gamma_control_v1_interface gamma_impl = {
  gamma_set_gamma,
  gamma_destroy,
};

static void
manager_get_gamma_control (struct wl_client   *client,
                           struct wl_resource *manager_resource,
                           uint32_t            id,
                           struct wl_resource *output_resource)
{
  MetaGammaControl *self = wl_resource_get_user_data (manager_resource);
  MetaWaylandOutput *wayland_output;
  MetaMonitor *monitor = NULL;
  MetaColorManager *color_manager;
  MetaColorDevice *device = NULL;
  Control *control;
  gboolean failed = FALSE;
  GList *l;

  control = g_new0 (Control, 1);
  control->self = self;
  control->resource =
    wl_resource_create (client, &zwlr_gamma_control_v1_interface,
                        wl_resource_get_version (manager_resource), id);
  if (!control->resource)
    {
      g_free (control);
      wl_client_post_no_memory (client);
      return;
    }
  wl_resource_set_implementation (control->resource, &gamma_impl, control,
                                  control_destroyed);

  wayland_output = output_resource ?
    meta_wayland_output_from_resource (output_resource) : NULL;
  if (wayland_output)
    monitor = meta_wayland_output_get_monitor (wayland_output);

  color_manager = meta_backend_get_color_manager (self->backend);
  if (monitor && color_manager)
    device = meta_color_manager_get_color_device (color_manager, monitor);

  if (!monitor || !device ||
      meta_monitor_get_gamma_lut_size (monitor) == 0)
    failed = TRUE;

  for (l = self->controls; l && !failed; l = l->next)
    {
      Control *other = l->data;

      if (other->monitor == monitor)
        failed = TRUE;
    }

  if (failed)
    {
      zwlr_gamma_control_v1_send_failed (control->resource);
      return;
    }

  control->monitor = monitor;
  control->device = device;
  g_object_add_weak_pointer (G_OBJECT (monitor),
                             (gpointer *) &control->monitor);
  g_object_add_weak_pointer (G_OBJECT (device),
                             (gpointer *) &control->device);
  control->size = meta_monitor_get_gamma_lut_size (monitor);
  control->connector = g_strdup (meta_monitor_get_connector (monitor));
  self->controls = g_list_prepend (self->controls, control);

  zwlr_gamma_control_v1_send_gamma_size (control->resource,
                                         (uint32_t) control->size);
}

static void
manager_destroy (struct wl_client   *client,
                 struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct zwlr_gamma_control_manager_v1_interface manager_impl = {
  manager_get_gamma_control,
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
                                 &zwlr_gamma_control_manager_v1_interface,
                                 1, id);
  if (!resource)
    {
      wl_client_post_no_memory (client);
      return;
    }
  wl_resource_set_implementation (resource, &manager_impl, data, NULL);
}

static MetaMonitor *
find_monitor (MetaMonitorManager *manager,
              const char         *connector)
{
  GList *l;

  for (l = meta_monitor_manager_get_monitors (manager); l; l = l->next)
    {
      MetaMonitor *monitor = l->data;

      if (g_strcmp0 (meta_monitor_get_connector (monitor), connector) == 0)
        return monitor;
    }
  return NULL;
}

static gboolean
control_rebind (Control            *control,
                MetaMonitorManager *manager)
{
  MetaColorManager *color_manager;
  MetaMonitor *monitor;
  MetaColorDevice *device = NULL;
  g_autoptr (GError) error = NULL;

  monitor = find_monitor (manager, control->connector);
  if (!monitor || !meta_monitor_is_active (monitor) ||
      meta_monitor_get_gamma_lut_size (monitor) != control->size)
    return FALSE;

  color_manager = meta_backend_get_color_manager (control->self->backend);
  if (color_manager)
    device = meta_color_manager_get_color_device (color_manager, monitor);
  if (!device)
    return FALSE;

  if (monitor == control->monitor && device == control->device)
    return TRUE;

  /* The old device, if it still exists, goes back to its own LUT. */
  control_stop (control);
  control_unref_objects (control);

  control->monitor = monitor;
  control->device = device;
  g_object_add_weak_pointer (G_OBJECT (monitor), (gpointer *) &control->monitor);
  g_object_add_weak_pointer (G_OBJECT (device), (gpointer *) &control->device);

  if (control->last_lut)
    {
      if (!meta_color_device_start_calibration (device, &error))
        return FALSE;
      control->calibrating = TRUE;
      meta_color_device_set_calibration_lut (device, control->last_lut);
    }
  return TRUE;
}

static void
on_monitors_changed (MetaMonitorManager *manager,
                     MetaGammaControl   *self)
{
  g_autoptr (GList) controls = g_list_copy (self->controls);
  GList *l;

  /* Monitor objects are recreated on reconfiguration; keep controls
   * alive by re-resolving the connector, fail only if it is gone or
   * no longer has the same ramp size. */
  for (l = controls; l; l = l->next)
    {
      if (!control_rebind (l->data, manager))
        control_fail (l->data);
    }
}

MetaGammaControl *
meta_gamma_control_new (MetaPlugin *plugin)
{
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaContext *context = meta_display_get_context (display);
  MetaWaylandCompositor *compositor =
    meta_context_get_wayland_compositor (context);
  MetaBackend *backend = meta_context_get_backend (context);
  MetaMonitorManager *monitor_manager;
  MetaGammaControl *self;

  if (!compositor ||
      !meta_plugin_config_protocol_enabled ("gamma", TRUE))
    return NULL;

  self = g_new0 (MetaGammaControl, 1);
  self->backend = backend;
  self->global =
    wl_global_create (meta_wayland_compositor_get_wayland_display (compositor),
                      &zwlr_gamma_control_manager_v1_interface,
                      1, self, bind_manager);
  if (!self->global)
    {
      g_free (self);
      return NULL;
    }

  /* DMS only picks up outputs announced after the gamma manager. */
  meta_wayland_outputs_readvertise (compositor);

  monitor_manager = meta_backend_get_monitor_manager (backend);
  self->monitors_changed_id =
    g_signal_connect (monitor_manager, "monitors-changed",
                      G_CALLBACK (on_monitors_changed), self);
  return self;
}

void
meta_gamma_control_free (MetaGammaControl *self)
{
  MetaMonitorManager *monitor_manager;
  GList *l;

  if (!self)
    return;

  monitor_manager = meta_backend_get_monitor_manager (self->backend);
  g_clear_signal_handler (&self->monitors_changed_id, monitor_manager);

  for (l = self->controls; l; l = l->next)
    {
      Control *control = l->data;

      control_stop (control);
      control->self = NULL;
    }
  g_clear_pointer (&self->controls, g_list_free);

  wl_global_destroy (self->global);
  g_free (self);
}
