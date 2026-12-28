/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * xdg-decoration-unstable-v1 for the default plugin.
 *
 * The compositor decides the mode. With titlebars enabled an explicit request
 * for client-side decoration is honoured; otherwise preference is ignored:
 *  MUTTER_XDG_DECORATION=server (default) -> SERVER_SIDE
 *  (unset, with "ssd": false configured)  -> CLIENT_SIDE
 *  MUTTER_XDG_DECORATION=client           -> CLIENT_SIDE
 *  MUTTER_XDG_DECORATION=off              -> global not advertised
 *
 * The decoration object is attached as qdata to the toplevel's MetaWaylandSurface
 * (same idea as the xdg-dialog implementation).
 */

#include "config.h"

#include "compositor/mutterland/surface-state.h"
#include "compositor/mutterland/titlebar.h"
#include "compositor/mutterland/xdg-decoration.h"

#include <wayland-server-core.h>

#include "core/window-private.h"
#include "meta/meta-context.h"
#include "meta/meta-wayland-compositor.h"
#include "meta/meta-wayland-surface.h"
#include "wayland/meta-wayland-surface-private.h"
#include "wayland/meta-wayland-xdg-shell.h"
#include "wayland/meta-window-wayland.h"

#include "xdg-decoration-unstable-v1-server-protocol.h"

typedef enum
{
  DECORATION_POLICY_SERVER,
  DECORATION_POLICY_CLIENT,
  DECORATION_POLICY_OFF,
} DecorationPolicy;

struct _MetaXdgDecoration
{
  struct wl_global *global;
};

typedef struct _ToplevelDecoration
{
  struct wl_resource *resource;
  MetaWaylandSurface *surface;        /* NULL once the wl_surface is gone */
  uint32_t mode;                      /* last mode sent to the client */
  uint32_t client_mode;               /* requested, 0 for no preference */
} ToplevelDecoration;

static GQuark quark_toplevel_decoration = 0;
/* Resources outlive the plugin's MetaXdgDecoration, so don't point at it. */
static DecorationPolicy current_policy = DECORATION_POLICY_OFF;
/* All decoration objects, to tell them about a new "ssd". */
static GList *decorations;

static DecorationPolicy
get_policy (void)
{
  const char *value = g_getenv ("MUTTER_XDG_DECORATION");

  if (!value || g_str_equal (value, "server"))
    return DECORATION_POLICY_SERVER;
  if (g_str_equal (value, "client"))
    return DECORATION_POLICY_CLIENT;
  if (g_str_equal (value, "off"))
    return DECORATION_POLICY_OFF;

  g_warning ("Unknown MUTTER_XDG_DECORATION value '%s', "
             "expected server, client or off; disabling xdg-decoration",
             value);
  return DECORATION_POLICY_OFF;
}

static uint32_t
policy_mode (DecorationPolicy policy)
{
  return policy == DECORATION_POLICY_CLIENT
    ? ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE
    : ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
}

static uint32_t
decide_mode (ToplevelDecoration *decoration)
{
  uint32_t mode = policy_mode (current_policy);

  /* "ssd": false in the config, unless the environment says otherwise. */
  if (meta_titlebar_ssd_disabled () && !g_getenv ("MUTTER_XDG_DECORATION"))
    mode = ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
  /* A client asking for this usually draws its own bar: don't add one. */
  if (meta_titlebar_enabled () &&
      decoration->client_mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE)
    mode = ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;

  return mode;
}

static void
send_mode (ToplevelDecoration *decoration)
{
  decoration->mode = decide_mode (decoration);
  zxdg_toplevel_decoration_v1_send_configure (decoration->resource,
                                              decoration->mode);
}

/*
 * A decoration configure takes effect with an xdg_surface.configure. For the
 * initial negotiation the first one follows the first commit anyway; later
 * changes need one even if the window stays as it is.
 */
static void
queue_toplevel_configure (ToplevelDecoration *decoration)
{
  MetaWindow *window;

  if (!decoration->surface)
    return;

  window = meta_wayland_surface_get_window (decoration->surface);
  if (window)
    meta_window_wayland_reconfigure (window);
}

static void
update_titlebar (MetaWaylandSurface *surface)
{
  MetaWindow *window;

  if (!surface)
    return;

  window = meta_wayland_surface_get_window (surface);
  if (window)
    meta_titlebar_update (window);
}

static void
toplevel_decoration_destructor (struct wl_resource *resource)
{
  ToplevelDecoration *decoration = wl_resource_get_user_data (resource);

  if (decoration->surface)
    {
      g_object_steal_qdata (G_OBJECT (decoration->surface),
                            quark_toplevel_decoration);
    }

  decorations = g_list_remove (decorations, decoration);
  g_free (decoration);
}

/* qdata destroy-notify: the xdg toplevel went away first. */
static void
toplevel_decoration_toplevel_gone (ToplevelDecoration *decoration)
{
  decoration->surface = NULL;
}

static void
toplevel_decoration_destroy (struct wl_client   *client,
                             struct wl_resource *resource)
{
  ToplevelDecoration *decoration = wl_resource_get_user_data (resource);
  MetaWaylandSurface *surface = decoration->surface;

  wl_resource_destroy (resource);
  /* Back to no server-side decoration. Only for this request: on disconnect
   * the toplevel may be half destroyed already. */
  update_titlebar (surface);
}

static void
toplevel_decoration_set_mode (struct wl_client   *client,
                              struct wl_resource *resource,
                              uint32_t            mode)
{
  ToplevelDecoration *decoration = wl_resource_get_user_data (resource);

  switch (mode)
    {
    case ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE:
    case ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE:
      break;
    default:
      wl_resource_post_error (resource,
                              ZXDG_TOPLEVEL_DECORATION_V1_ERROR_INVALID_MODE,
                              "invalid decoration mode %u", mode);
      return;
    }

  decoration->client_mode = mode;
  send_mode (decoration);
  /* The height first, so that no configure carries the old one. */
  update_titlebar (decoration->surface);
  queue_toplevel_configure (decoration);
}

static void
toplevel_decoration_unset_mode (struct wl_client   *client,
                                struct wl_resource *resource)
{
  ToplevelDecoration *decoration = wl_resource_get_user_data (resource);

  decoration->client_mode = 0;
  send_mode (decoration);
  update_titlebar (decoration->surface);
  queue_toplevel_configure (decoration);
}

static const struct zxdg_toplevel_decoration_v1_interface
  toplevel_decoration_interface =
{
  toplevel_decoration_destroy,
  toplevel_decoration_set_mode,
  toplevel_decoration_unset_mode,
};

static void
manager_destroy (struct wl_client   *client,
                 struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static void
manager_get_toplevel_decoration (struct wl_client   *client,
                                 struct wl_resource *resource,
                                 uint32_t            id,
                                 struct wl_resource *toplevel_resource)
{
  MetaWaylandSurface *surface =
    meta_wayland_xdg_toplevel_resource_get_surface (toplevel_resource);
  ToplevelDecoration *decoration;

  /* The protocol errors live on zxdg_toplevel_decoration_v1, so create the
   * object first and post errors on it. */
  decoration = g_new0 (ToplevelDecoration, 1);
  decoration->resource =
    wl_resource_create (client, &zxdg_toplevel_decoration_v1_interface,
                        wl_resource_get_version (resource), id);
  if (!decoration->resource)
    {
      wl_client_post_no_memory (client);
      g_free (decoration);
      return;
    }

  wl_resource_set_implementation (decoration->resource,
                                  &toplevel_decoration_interface,
                                  decoration,
                                  toplevel_decoration_destructor);
  decorations = g_list_prepend (decorations, decoration);

  /* Toplevel already destroyed: leave an inert object behind. */
  if (!surface)
    return;

  if (g_object_get_qdata (G_OBJECT (surface), quark_toplevel_decoration))
    {
      wl_resource_post_error (decoration->resource,
                              ZXDG_TOPLEVEL_DECORATION_V1_ERROR_ALREADY_CONSTRUCTED,
                              "xdg_toplevel already has a decoration object");
      return;
    }

  if (surface_has_buffer (surface) ||
      surface_has_pending_buffer_attached (surface))
    {
      wl_resource_post_error (decoration->resource,
                              ZXDG_TOPLEVEL_DECORATION_V1_ERROR_UNCONFIGURED_BUFFER,
                              "xdg_toplevel already has a buffer attached");
      return;
    }

  decoration->surface = surface;
  g_object_set_qdata_full (G_OBJECT (surface),
                           quark_toplevel_decoration,
                           decoration,
                           (GDestroyNotify) toplevel_decoration_toplevel_gone);

  /* Followed by the toplevel's first xdg_surface.configure. */
  send_mode (decoration);
  update_titlebar (surface);
}

static const struct zxdg_decoration_manager_v1_interface manager_interface =
{
  manager_destroy,
  manager_get_toplevel_decoration,
};

static void
bind_manager (struct wl_client *client,
              void             *data,
              uint32_t          version,
              uint32_t          id)
{
  struct wl_resource *resource;

  resource = wl_resource_create (client, &zxdg_decoration_manager_v1_interface,
                                 version, id);
  if (!resource)
    {
      wl_client_post_no_memory (client);
      return;
    }

  wl_resource_set_implementation (resource, &manager_interface, data, NULL);
}

MetaXdgDecoration *
meta_xdg_decoration_new (MetaPlugin *plugin)
{
  MetaXdgDecoration *decoration;
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaContext *context = meta_display_get_context (display);
  MetaWaylandCompositor *compositor =
    meta_context_get_wayland_compositor (context);
  DecorationPolicy policy = get_policy ();

  if (policy == DECORATION_POLICY_OFF || !compositor)
    return NULL;

  if (!quark_toplevel_decoration)
    quark_toplevel_decoration =
      g_quark_from_static_string ("-meta-wayland-xdg-toplevel-decoration");

  decoration = g_new0 (MetaXdgDecoration, 1);
  current_policy = policy;
  decoration->global =
    wl_global_create (meta_wayland_compositor_get_wayland_display (compositor),
                      &zxdg_decoration_manager_v1_interface,
                      1, decoration, bind_manager);
  if (!decoration->global)
    {
      g_free (decoration);
      return NULL;
    }

  return decoration;
}

void
meta_xdg_decoration_free (MetaXdgDecoration *decoration)
{
  if (!decoration)
    return;

  g_clear_pointer (&decoration->global, wl_global_destroy);
  g_free (decoration);
}

void
meta_xdg_decoration_reload (void)
{
  GList *l;

  for (l = decorations; l; l = l->next)
    {
      ToplevelDecoration *decoration = l->data;

      if (!decoration->surface || decide_mode (decoration) == decoration->mode)
        continue;

      send_mode (decoration);
      update_titlebar (decoration->surface);
      queue_toplevel_configure (decoration);
    }
}

gboolean
meta_xdg_decoration_window_is_ssd (MetaWindow *window)
{
  MetaWaylandSurface *surface = meta_window_get_wayland_surface (window);
  ToplevelDecoration *decoration;

  if (!surface || !quark_toplevel_decoration)
    return FALSE;

  decoration = g_object_get_qdata (G_OBJECT (surface),
                                   quark_toplevel_decoration);
  return decoration &&
         decoration->mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
}
