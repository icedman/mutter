/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * ext-idle-notify-v1 for the default plugin, on top of Mutter's core
 * MetaIdleMonitor (the same one behind org.gnome.Mutter.IdleMonitor).
 *
 *  - get_idle_notification: idle watch that honours idle inhibitors
 *    (idle-inhibit protocol, session inhibitors).
 *  - get_input_idle_notification (v2): same, but ignores inhibitors.
 *
 * `idled` is sent when the monitor reports the timeout reached; a one-shot
 * user-active watch then sends `resumed` on the next input. There is a single
 * seat, so the seat argument is not used.
 *
 *  MUTTER_IDLE_NOTIFY=off -> global not advertised
 */

#include "config.h"

#include "compositor/mutterland/idle-notify.h"

#include <string.h>
#include <wayland-server-core.h>

#include "meta/meta-backend.h"
#include "meta/display.h"
#include "meta/meta-context.h"
#include "meta/meta-idle-monitor.h"
#include "meta/meta-wayland-compositor.h"

#include "ext-idle-notify-v1-server-protocol.h"

struct _MetaIdleNotify
{
  struct wl_global *global;
  MetaIdleMonitor *monitor;   /* NULL once the plugin is gone */
  GList *notifications;       /* Notification* */
};

typedef struct
{
  struct wl_resource *resource;
  MetaIdleNotify *owner;      /* NULL once the plugin is gone */
  guint idle_watch;
  guint active_watch;
  gboolean idled;
} Notification;

static void
notification_remove_watches (Notification *n)
{
  if (!n->owner || !n->owner->monitor)
    {
      n->idle_watch = n->active_watch = 0;
      return;
    }

  if (n->idle_watch)
    meta_idle_monitor_remove_watch (n->owner->monitor, n->idle_watch);
  if (n->active_watch)
    meta_idle_monitor_remove_watch (n->owner->monitor, n->active_watch);
  n->idle_watch = n->active_watch = 0;
}

static void
on_user_active (MetaIdleMonitor *monitor,
                guint            watch_id,
                gpointer         user_data)
{
  Notification *n = user_data;

  n->active_watch = 0;   /* one-shot, already gone */
  if (!n->idled)
    return;

  n->idled = FALSE;
  ext_idle_notification_v1_send_resumed (n->resource);
}

static void
on_idle (MetaIdleMonitor *monitor,
         guint            watch_id,
         gpointer         user_data)
{
  Notification *n = user_data;

  if (n->idled)
    return;

  n->idled = TRUE;
  ext_idle_notification_v1_send_idled (n->resource);

  if (!n->active_watch)
    n->active_watch = meta_idle_monitor_add_user_active_watch (monitor,
                                                               on_user_active,
                                                               n, NULL);
}

static void
notification_destroy_request (struct wl_client   *client,
                              struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct ext_idle_notification_v1_interface notification_interface =
{
  notification_destroy_request,
};

static void
notification_resource_destroyed (struct wl_resource *resource)
{
  Notification *n = wl_resource_get_user_data (resource);

  notification_remove_watches (n);
  if (n->owner)
    n->owner->notifications = g_list_remove (n->owner->notifications, n);
  g_free (n);
}

static void
create_notification (struct wl_client   *client,
                     struct wl_resource *manager,
                     uint32_t            id,
                     uint32_t            timeout,
                     gboolean            inhibitable)
{
  MetaIdleNotify *self = wl_resource_get_user_data (manager);
  Notification *n;

  n = g_new0 (Notification, 1);
  n->resource = wl_resource_create (client, &ext_idle_notification_v1_interface,
                                    wl_resource_get_version (manager), id);
  if (!n->resource)
    {
      g_free (n);
      wl_client_post_no_memory (client);
      return;
    }

  n->owner = self;
  wl_resource_set_implementation (n->resource, &notification_interface, n,
                                  notification_resource_destroyed);

  if (!self->monitor)
    return;   /* inert: plugin is shutting down */

  self->notifications = g_list_prepend (self->notifications, n);
  n->idle_watch =
    meta_idle_monitor_add_idle_watch_full (self->monitor,
                                           MAX (timeout, 1),
                                           on_idle, n, NULL,
                                           inhibitable
                                             ? META_IDLE_MONITOR_WATCH_FLAGS_NONE
                                             : META_IDLE_MONITOR_WATCH_FLAGS_UNINHIBITABLE);
}

static void
manager_destroy (struct wl_client   *client,
                 struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static void
manager_get_idle_notification (struct wl_client   *client,
                               struct wl_resource *resource,
                               uint32_t            id,
                               uint32_t            timeout,
                               struct wl_resource *seat)
{
  create_notification (client, resource, id, timeout, TRUE);
}

static void
manager_get_input_idle_notification (struct wl_client   *client,
                                     struct wl_resource *resource,
                                     uint32_t            id,
                                     uint32_t            timeout,
                                     struct wl_resource *seat)
{
  create_notification (client, resource, id, timeout, FALSE);
}

static const struct ext_idle_notifier_v1_interface manager_interface =
{
  manager_destroy,
  manager_get_idle_notification,
  manager_get_input_idle_notification,
};

static void
bind_manager (struct wl_client *client,
              void             *data,
              uint32_t          version,
              uint32_t          id)
{
  struct wl_resource *resource;

  resource = wl_resource_create (client, &ext_idle_notifier_v1_interface,
                                 version, id);
  if (!resource)
    {
      wl_client_post_no_memory (client);
      return;
    }

  wl_resource_set_implementation (resource, &manager_interface, data, NULL);
}

MetaIdleNotify *
meta_idle_notify_new (MetaPlugin *plugin)
{
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaContext *context = meta_display_get_context (display);
  MetaWaylandCompositor *compositor =
    meta_context_get_wayland_compositor (context);
  const char *env = g_getenv ("MUTTER_IDLE_NOTIFY");
  MetaIdleNotify *self;

  if (!compositor || (env && g_str_equal (env, "off")))
    return NULL;

  self = g_new0 (MetaIdleNotify, 1);
  self->monitor = meta_backend_get_core_idle_monitor (meta_context_get_backend (context));
  self->global =
    wl_global_create (meta_wayland_compositor_get_wayland_display (compositor),
                      &ext_idle_notifier_v1_interface, 2, self, bind_manager);
  if (!self->global)
    {
      g_free (self);
      return NULL;
    }

  return self;
}

void
meta_idle_notify_free (MetaIdleNotify *self)
{
  GList *l;

  if (!self)
    return;

  g_clear_pointer (&self->global, wl_global_destroy);

  /* Notification resources outlive us; make them inert. */
  for (l = self->notifications; l; l = l->next)
    {
      Notification *n = l->data;

      notification_remove_watches (n);
      n->owner = NULL;
    }
  g_clear_pointer (&self->notifications, g_list_free);
  self->monitor = NULL;
  /* Not freed: bound manager resources still point at it (as other plugin
   * globals, this lives until process exit). */
}
