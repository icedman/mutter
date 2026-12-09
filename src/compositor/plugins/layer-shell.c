/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/plugins/layer-shell.h"

#include <wayland-server-core.h>

#include "backends/meta-monitor-private.h"
#include "meta/display.h"
#include "meta/meta-backend.h"
#include "meta/meta-context.h"
#include "meta/meta-logical-monitor.h"
#include "meta/meta-monitor-manager.h"
#include "meta/meta-monitor.h"
#include "meta/meta-wayland-compositor.h"
#include "meta/window.h"
#include "wayland/meta-wayland-external-shell-role.h"
#include "wayland/meta-wayland-outputs.h"
#include "wayland/meta-wayland-surface-private.h"
#include "wayland/meta-wayland-window-configuration.h"
#include "wayland/meta-wayland-xdg-shell.h"

#include "wlr-layer-shell-unstable-v1-server-protocol.h"

typedef struct _LayerSurface LayerSurface;

typedef struct _LayerSurfaceState
{
  uint32_t desired_width;
  uint32_t desired_height;
  uint32_t anchor;
  int32_t exclusive_zone;
  int32_t margin_top;
  int32_t margin_right;
  int32_t margin_bottom;
  int32_t margin_left;
  uint32_t keyboard_interactivity;
  uint32_t layer;
  uint32_t exclusive_edge;
} LayerSurfaceState;

#define ANCHOR_ALL (ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | \
                    ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | \
                    ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | \
                    ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT)
#define ANCHOR_HORIZONTAL (ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | \
                           ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT)
#define ANCHOR_VERTICAL (ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | \
                         ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM)

struct _MetaLayerShell
{
  MetaPlugin *plugin;
  MetaDisplay *display;
  MetaWaylandCompositor *compositor;
  struct wl_display *wl_display;
  struct wl_global *global;
  GList *surfaces;
  MetaMonitorManager *monitor_manager;
  gulong monitors_changed_id;
};

struct _LayerSurface
{
  MetaLayerShell *shell;
  struct wl_resource *resource;
  MetaWaylandExternalShellRole *role;
  MetaWindow *window;
  char *namespace;

  /* Connector of the monitor this surface lives on. Looked up again on
   * every use, as monitor objects are replaced on reconfiguration. */
  char *output_connector;
  /* The client picked the output; if it goes away the surface is closed
   * instead of moved elsewhere. */
  gboolean output_explicit;

  LayerSurfaceState pending;
  LayerSurfaceState current;

  /* Edge the exclusive zone applies to, explicit or deduced; 0 if none. */
  uint32_t effective_exclusive_edge;

  gboolean configure_sent;
  gboolean configured;
  gboolean closed;
  uint32_t last_configure_serial;
  GQueue configure_serials;
};

static void layer_surface_destroy (LayerSurface *layer_surface);

static gboolean
is_valid_layer (uint32_t layer)
{
  return layer <= ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
}

static gboolean
is_valid_anchor (uint32_t anchor)
{
  return (anchor & ~ANCHOR_ALL) == 0;
}

static gboolean
is_single_edge (uint32_t edge)
{
  return edge != 0 && (edge & (edge - 1)) == 0 && is_valid_anchor (edge);
}

static gboolean
is_valid_keyboard_interactivity (uint32_t keyboard_interactivity,
                                 uint32_t version)
{
  switch (keyboard_interactivity)
    {
    case ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE:
    case ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE:
      return TRUE;
    case ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND:
      return version >= ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND_SINCE_VERSION;
    default:
      return FALSE;
    }
}

/*
 * Deduce the edge the exclusive zone applies to from the anchors, as
 * described by zwlr_layer_surface_v1.set_exclusive_edge. Returns 0 if the
 * anchors are ambiguous (corners, opposite edges only, or no anchor) and no
 * explicit edge was given.
 */
static uint32_t
get_effective_exclusive_edge (const LayerSurfaceState *state)
{
  uint32_t anchor = state->anchor;

  if (state->exclusive_edge != 0)
    return state->exclusive_edge;

  if (is_single_edge (anchor))
    return anchor;

  /* Anchored to both edges of one axis plus exactly one of the other. */
  if ((anchor & ANCHOR_HORIZONTAL) == ANCHOR_HORIZONTAL &&
      is_single_edge (anchor & ANCHOR_VERTICAL))
    return anchor & ANCHOR_VERTICAL;

  if ((anchor & ANCHOR_VERTICAL) == ANCHOR_VERTICAL &&
      is_single_edge (anchor & ANCHOR_HORIZONTAL))
    return anchor & ANCHOR_HORIZONTAL;

  return 0;
}

/*
 * Validate the pending state when it is about to be applied on commit.
 * Posts a protocol error and returns FALSE if it is invalid.
 */
static gboolean
validate_pending_state (LayerSurface *layer_surface)
{
  const LayerSurfaceState *state = &layer_surface->pending;

  if (state->desired_width == 0 &&
      (state->anchor & ANCHOR_HORIZONTAL) != ANCHOR_HORIZONTAL)
    {
      wl_resource_post_error (layer_surface->resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SIZE,
                              "width 0 requires anchoring to both the left "
                              "and right edges");
      return FALSE;
    }

  if (state->desired_height == 0 &&
      (state->anchor & ANCHOR_VERTICAL) != ANCHOR_VERTICAL)
    {
      wl_resource_post_error (layer_surface->resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SIZE,
                              "height 0 requires anchoring to both the top "
                              "and bottom edges");
      return FALSE;
    }

  if (state->exclusive_edge != 0 &&
      (state->anchor & state->exclusive_edge) != state->exclusive_edge)
    {
      wl_resource_post_error (layer_surface->resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_EXCLUSIVE_EDGE,
                              "exclusive edge 0x%x is not anchored (anchor 0x%x)",
                              state->exclusive_edge, state->anchor);
      return FALSE;
    }

  return TRUE;
}

static gboolean
apply_pending_state (LayerSurface *layer_surface)
{
  if (!validate_pending_state (layer_surface))
    return FALSE;

  layer_surface->current = layer_surface->pending;
  layer_surface->effective_exclusive_edge =
    get_effective_exclusive_edge (&layer_surface->current);

  return TRUE;
}

static void
layer_surface_state_init (LayerSurfaceState *state,
                          uint32_t           layer)
{
  *state = (LayerSurfaceState) {
    .layer = layer,
    .keyboard_interactivity = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE,
  };
}

static gboolean
has_anchor (LayerSurface *layer_surface,
            uint32_t      anchor)
{
  return (layer_surface->current.anchor & anchor) == anchor;
}

static void
reset_configure_state (LayerSurface *layer_surface)
{
  layer_surface->configured = FALSE;
  layer_surface->configure_sent = FALSE;
  layer_surface->last_configure_serial = 0;
  g_queue_clear (&layer_surface->configure_serials);
}

static gboolean
consume_configure_serial (LayerSurface *layer_surface,
                          uint32_t      serial)
{
  GList *link;

  link = g_queue_find (&layer_surface->configure_serials,
                       GUINT_TO_POINTER (serial));
  if (!link)
    return FALSE;

  while (!g_queue_is_empty (&layer_surface->configure_serials))
    {
      uint32_t queued_serial;

      queued_serial =
        GPOINTER_TO_UINT (g_queue_pop_head (&layer_surface->configure_serials));
      if (queued_serial == serial)
        break;
    }

  return TRUE;
}

static MetaMonitor *
find_monitor_by_connector (LayerSurface *layer_surface,
                           const char   *connector)
{
  GList *l;

  if (!connector)
    return NULL;

  for (l = meta_monitor_manager_get_monitors (layer_surface->shell->monitor_manager);
       l; l = l->next)
    {
      MetaMonitor *monitor = l->data;

      if (g_strcmp0 (meta_monitor_get_connector (monitor), connector) == 0)
        return monitor;
    }

  return NULL;
}

static int
get_monitor_index (MetaMonitor *monitor)
{
  MetaLogicalMonitor *logical_monitor;

  logical_monitor = meta_monitor_get_logical_monitor (monitor);
  if (!logical_monitor)
    return -1;

  return meta_logical_monitor_get_number (logical_monitor);
}

/* Default output when the client doesn't pick one: the monitor the pointer
 * is on, falling back to the primary. */
static MetaMonitor *
choose_default_monitor (LayerSurface *layer_surface)
{
  MetaDisplay *display = layer_surface->shell->display;
  int index;
  GList *l;

  index = meta_display_get_current_monitor (display);
  if (index < 0)
    index = meta_display_get_primary_monitor (display);

  for (l = meta_monitor_manager_get_monitors (layer_surface->shell->monitor_manager);
       l; l = l->next)
    {
      MetaMonitor *monitor = l->data;

      if (get_monitor_index (monitor) == index)
        return monitor;
    }

  for (l = meta_monitor_manager_get_monitors (layer_surface->shell->monitor_manager);
       l; l = l->next)
    {
      if (get_monitor_index (l->data) >= 0)
        return l->data;
    }

  return NULL;
}

static void
set_output_monitor (LayerSurface *layer_surface,
                    MetaMonitor  *monitor)
{
  g_free (layer_surface->output_connector);
  layer_surface->output_connector =
    monitor ? g_strdup (meta_monitor_get_connector (monitor)) : NULL;
}

/*
 * Index of the logical monitor the surface should be placed on, or -1 if
 * its monitor is gone or inactive.
 */
static int
get_target_monitor (LayerSurface *layer_surface)
{
  MetaMonitor *monitor;

  monitor = find_monitor_by_connector (layer_surface,
                                       layer_surface->output_connector);
  if (!monitor)
    return -1;

  return get_monitor_index (monitor);
}

static void
calculate_configure_size (LayerSurface *layer_surface,
                          uint32_t     *width,
                          uint32_t     *height)
{
  LayerSurfaceState *state = &layer_surface->pending;
  MtkRectangle monitor_rect;

  int monitor = get_target_monitor (layer_surface);

  if (monitor < 0)
    {
      *width = state->desired_width;
      *height = state->desired_height;
      return;
    }

  meta_display_get_monitor_geometry (layer_surface->shell->display,
                                     monitor,
                                     &monitor_rect);

  if (state->desired_width > 0)
    *width = state->desired_width;
  else if ((state->anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT) &&
           (state->anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT))
    *width = MAX (0, monitor_rect.width - state->margin_left - state->margin_right);
  else
    *width = 0;

  if (state->desired_height > 0)
    *height = state->desired_height;
  else if ((state->anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP) &&
           (state->anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM))
    *height = MAX (0, monitor_rect.height - state->margin_top - state->margin_bottom);
  else
    *height = 0;
}

static void
send_configure (LayerSurface *layer_surface)
{
  uint32_t width, height;

  if (!layer_surface->resource || layer_surface->closed)
    return;

  calculate_configure_size (layer_surface, &width, &height);

  layer_surface->last_configure_serial =
    wl_display_next_serial (layer_surface->shell->wl_display);
  layer_surface->configure_sent = TRUE;
  g_queue_push_tail (&layer_surface->configure_serials,
                     GUINT_TO_POINTER (layer_surface->last_configure_serial));

  zwlr_layer_surface_v1_send_configure (layer_surface->resource,
                                        layer_surface->last_configure_serial,
                                        width,
                                        height);
}

static void
arrange_layer_surface (LayerSurface *layer_surface)
{
  MetaWaylandSurface *surface;
  MtkRectangle monitor_rect;
  int surface_width;
  int surface_height;
  int width;
  int height;
  int x;
  int y;
  int monitor;

  if (!layer_surface->window || !layer_surface->configured ||
      layer_surface->closed)
    return;

  monitor = get_target_monitor (layer_surface);
  if (monitor < 0)
    return;

  surface = meta_wayland_external_shell_role_get_surface (layer_surface->role);

  meta_display_get_monitor_geometry (layer_surface->shell->display,
                                     monitor,
                                     &monitor_rect);

  surface_width = meta_wayland_surface_get_width (surface);
  surface_height = meta_wayland_surface_get_height (surface);

  if (layer_surface->current.desired_width > 0)
    width = layer_surface->current.desired_width;
  else if (has_anchor (layer_surface, ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT) &&
           has_anchor (layer_surface, ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT))
    width = MAX (1, monitor_rect.width -
                    layer_surface->current.margin_left -
                    layer_surface->current.margin_right);
  else
    width = MAX (1, surface_width);

  if (layer_surface->current.desired_height > 0)
    height = layer_surface->current.desired_height;
  else if (has_anchor (layer_surface, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP) &&
           has_anchor (layer_surface, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM))
    height = MAX (1, monitor_rect.height -
                     layer_surface->current.margin_top -
                     layer_surface->current.margin_bottom);
  else
    height = MAX (1, surface_height);

  if (has_anchor (layer_surface, ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT))
    x = monitor_rect.x + layer_surface->current.margin_left;
  else if (has_anchor (layer_surface, ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT))
    x = monitor_rect.x + monitor_rect.width - width -
        layer_surface->current.margin_right;
  else
    x = monitor_rect.x + (monitor_rect.width - width) / 2;

  if (has_anchor (layer_surface, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP))
    y = monitor_rect.y + layer_surface->current.margin_top;
  else if (has_anchor (layer_surface, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM))
    y = monitor_rect.y + monitor_rect.height - height -
        layer_surface->current.margin_bottom;
  else
    y = monitor_rect.y + (monitor_rect.height - height) / 2;

  meta_window_move_resize_frame (layer_surface->window,
                                 FALSE,
                                 x,
                                 y,
                                 width,
                                 height);
}

static void
close_layer_surface (LayerSurface *layer_surface)
{
  if (layer_surface->closed)
    return;

  layer_surface->closed = TRUE;
  g_queue_clear (&layer_surface->configure_serials);

  if (layer_surface->resource)
    zwlr_layer_surface_v1_send_closed (layer_surface->resource);

  if (layer_surface->role && layer_surface->window)
    {
      layer_surface->window = NULL;
      meta_wayland_external_shell_role_destroy_window (layer_surface->role);
    }
}

/*
 * Re-evaluate the monitor of a surface after the monitor layout changed.
 * Surfaces whose explicitly requested output is gone are closed; the others
 * are moved to a default output if needed and arranged again.
 */
static void
update_layer_surface_output (LayerSurface *layer_surface)
{
  if (layer_surface->closed)
    return;

  if (get_target_monitor (layer_surface) < 0)
    {
      if (layer_surface->output_explicit)
        {
          close_layer_surface (layer_surface);
          return;
        }

      set_output_monitor (layer_surface,
                          choose_default_monitor (layer_surface));
      if (get_target_monitor (layer_surface) < 0)
        return;
    }

  if (layer_surface->configured)
    {
      /* The usable size may have changed with the monitor layout. */
      send_configure (layer_surface);
      arrange_layer_surface (layer_surface);
    }
}

static void
on_monitors_changed (MetaMonitorManager *monitor_manager,
                     MetaLayerShell     *shell)
{
  GList *l, *surfaces;

  /* Closing may remove a surface from the list. */
  surfaces = g_list_copy (shell->surfaces);
  for (l = surfaces; l; l = l->next)
    {
      if (g_list_find (shell->surfaces, l->data))
        update_layer_surface_output (l->data);
    }
  g_list_free (surfaces);
}

static void
role_commit (MetaWaylandExternalShellRole *role,
             MetaWaylandSurfaceState      *pending)
{
  LayerSurface *layer_surface =
    meta_wayland_external_shell_role_get_user_data (role);

  if (!layer_surface->resource || layer_surface->closed)
    return;

  if (!layer_surface->configured)
    {
      if (meta_wayland_surface_state_has_new_buffer (pending))
        {
          wl_resource_post_error (layer_surface->resource,
                                  ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE,
                                  "buffer committed before configure was acknowledged");
          return;
        }

      if (!apply_pending_state (layer_surface))
        return;

      if (!layer_surface->configure_sent)
        send_configure (layer_surface);
      return;
    }

  if (!apply_pending_state (layer_surface))
    return;

  arrange_layer_surface (layer_surface);
}

static void
role_map (MetaWaylandExternalShellRole *role)
{
  LayerSurface *layer_surface =
    meta_wayland_external_shell_role_get_user_data (role);

  arrange_layer_surface (layer_surface);
}

static void
role_unmap (MetaWaylandExternalShellRole *role)
{
  LayerSurface *layer_surface =
    meta_wayland_external_shell_role_get_user_data (role);

  reset_configure_state (layer_surface);
}

static void
role_configure (MetaWaylandExternalShellRole    *role,
                MetaWaylandWindowConfiguration *configuration)
{
  LayerSurface *layer_surface =
    meta_wayland_external_shell_role_get_user_data (role);

  if (!configuration->has_size)
    return;

  layer_surface->pending.desired_width = configuration->width;
  layer_surface->pending.desired_height = configuration->height;
  send_configure (layer_surface);
}

static void
role_managed (MetaWaylandExternalShellRole *role,
              MetaWindow                   *window)
{
  LayerSurface *layer_surface =
    meta_wayland_external_shell_role_get_user_data (role);

  layer_surface->window = window;
}

static void
role_ping (MetaWaylandExternalShellRole *role,
           uint32_t                      serial)
{
  LayerSurface *layer_surface =
    meta_wayland_external_shell_role_get_user_data (role);
  struct wl_client *client = NULL;

  /* zwlr_layer_shell_v1 has no ping request; use the client's xdg_wm_base
   * like wlroots-based compositors do. Without a reply, Mutter's is-alive
   * check marks the window dead after check-alive-timeout and then refuses
   * pointer focus to it. */
  if (layer_surface->resource)
    client = wl_resource_get_client (layer_surface->resource);

  if (!client || !meta_wayland_xdg_shell_ping_client (client, serial))
    meta_wayland_external_shell_role_pong (role, serial);
}

static void
role_close (MetaWaylandExternalShellRole *role)
{
  LayerSurface *layer_surface =
    meta_wayland_external_shell_role_get_user_data (role);

  if (layer_surface->resource)
    zwlr_layer_surface_v1_send_closed (layer_surface->resource);
}

static const MetaWaylandExternalShellRoleVTable role_vtable = {
  .commit = role_commit,
  .map = role_map,
  .unmap = role_unmap,
  .configure = role_configure,
  .managed = role_managed,
  .ping = role_ping,
  .close = role_close,
};

static void
layer_surface_set_size (struct wl_client   *client,
                        struct wl_resource *resource,
                        uint32_t            width,
                        uint32_t            height)
{
  LayerSurface *layer_surface = wl_resource_get_user_data (resource);

  layer_surface->pending.desired_width = width;
  layer_surface->pending.desired_height = height;
}

static void
layer_surface_set_anchor (struct wl_client   *client,
                          struct wl_resource *resource,
                          uint32_t            anchor)
{
  LayerSurface *layer_surface = wl_resource_get_user_data (resource);

  if (!is_valid_anchor (anchor))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_ANCHOR,
                              "invalid anchor 0x%x", anchor);
      return;
    }

  layer_surface->pending.anchor = anchor;
}

static void
layer_surface_set_exclusive_zone (struct wl_client   *client,
                                  struct wl_resource *resource,
                                  int32_t             zone)
{
  LayerSurface *layer_surface = wl_resource_get_user_data (resource);

  layer_surface->pending.exclusive_zone = zone;
}

static void
layer_surface_set_margin (struct wl_client   *client,
                          struct wl_resource *resource,
                          int32_t             top,
                          int32_t             right,
                          int32_t             bottom,
                          int32_t             left)
{
  LayerSurface *layer_surface = wl_resource_get_user_data (resource);

  layer_surface->pending.margin_top = top;
  layer_surface->pending.margin_right = right;
  layer_surface->pending.margin_bottom = bottom;
  layer_surface->pending.margin_left = left;
}

static void
layer_surface_set_keyboard_interactivity (struct wl_client   *client,
                                          struct wl_resource *resource,
                                          uint32_t            keyboard_interactivity)
{
  LayerSurface *layer_surface = wl_resource_get_user_data (resource);

  if (!is_valid_keyboard_interactivity (keyboard_interactivity,
                                        wl_resource_get_version (resource)))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_KEYBOARD_INTERACTIVITY,
                              "invalid keyboard interactivity %u",
                              keyboard_interactivity);
      return;
    }

  layer_surface->pending.keyboard_interactivity = keyboard_interactivity;
}

static void
layer_surface_get_popup (struct wl_client   *client,
                         struct wl_resource *resource,
                         struct wl_resource *popup)
{
  LayerSurface *layer_surface = wl_resource_get_user_data (resource);
  MetaWaylandSurface *surface;

  surface = meta_wayland_external_shell_role_get_surface (layer_surface->role);
  if (!meta_wayland_xdg_popup_set_parent_surface (popup, surface))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE,
                              "invalid xdg_popup for layer surface");
      return;
    }
}

static void
layer_surface_ack_configure (struct wl_client   *client,
                             struct wl_resource *resource,
                             uint32_t            serial)
{
  LayerSurface *layer_surface = wl_resource_get_user_data (resource);

  if (!consume_configure_serial (layer_surface, serial))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE,
                              "unknown configure serial %u", serial);
      return;
    }

  layer_surface->configured = TRUE;
}

static void
layer_surface_destroy_request (struct wl_client   *client,
                               struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static void
layer_surface_set_layer (struct wl_client   *client,
                         struct wl_resource *resource,
                         uint32_t            layer)
{
  LayerSurface *layer_surface = wl_resource_get_user_data (resource);

  if (!is_valid_layer (layer))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SHELL_V1_ERROR_INVALID_LAYER,
                              "invalid layer %u", layer);
      return;
    }

  layer_surface->pending.layer = layer;
}

static void
layer_surface_set_exclusive_edge (struct wl_client   *client,
                                  struct wl_resource *resource,
                                  uint32_t            edge)
{
  LayerSurface *layer_surface = wl_resource_get_user_data (resource);

  /* 0 clears the explicit edge; otherwise exactly one edge bit. */
  if (edge != 0 && !is_single_edge (edge))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_EXCLUSIVE_EDGE,
                              "invalid exclusive edge 0x%x", edge);
      return;
    }

  layer_surface->pending.exclusive_edge = edge;
}

static const struct zwlr_layer_surface_v1_interface layer_surface_interface = {
  layer_surface_set_size,
  layer_surface_set_anchor,
  layer_surface_set_exclusive_zone,
  layer_surface_set_margin,
  layer_surface_set_keyboard_interactivity,
  layer_surface_get_popup,
  layer_surface_ack_configure,
  layer_surface_destroy_request,
  layer_surface_set_layer,
  layer_surface_set_exclusive_edge,
};

static void
layer_surface_resource_destroy (struct wl_resource *resource)
{
  LayerSurface *layer_surface = wl_resource_get_user_data (resource);

  if (!layer_surface)
    return;

  layer_surface->resource = NULL;
  layer_surface->closed = TRUE;
  if (layer_surface->shell)
    layer_surface->shell->surfaces =
      g_list_remove (layer_surface->shell->surfaces, layer_surface);

  if (layer_surface->role)
    meta_wayland_external_shell_role_destroy_window (layer_surface->role);
}

static void
layer_surface_destroy (LayerSurface *layer_surface)
{
  if (layer_surface->resource)
    {
      wl_resource_set_user_data (layer_surface->resource, NULL);
      wl_resource_destroy (layer_surface->resource);
    }

  if (layer_surface->shell)
    layer_surface->shell->surfaces =
      g_list_remove (layer_surface->shell->surfaces, layer_surface);

  g_queue_clear (&layer_surface->configure_serials);
  g_clear_pointer (&layer_surface->namespace, g_free);
  g_clear_pointer (&layer_surface->output_connector, g_free);
  g_free (layer_surface);
}

static void
layer_shell_get_layer_surface (struct wl_client   *client,
                               struct wl_resource *resource,
                               uint32_t            id,
                               struct wl_resource *surface_resource,
                               struct wl_resource *output_resource,
                               uint32_t            layer,
                               const char         *namespace)
{
  MetaLayerShell *shell = wl_resource_get_user_data (resource);
  MetaWaylandSurface *surface = wl_resource_get_user_data (surface_resource);
  LayerSurface *layer_surface;

  if (!is_valid_layer (layer))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SHELL_V1_ERROR_INVALID_LAYER,
                              "invalid layer %u", layer);
      return;
    }

  if (surface->role)
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SHELL_V1_ERROR_ROLE,
                              "wl_surface@%d already has a role assigned",
                              wl_resource_get_id (surface_resource));
      return;
    }

  if (meta_wayland_surface_has_ever_committed (surface) ||
      meta_wayland_surface_has_pending_buffer_attached (surface))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SHELL_V1_ERROR_ALREADY_CONSTRUCTED,
                              "wl_surface@%d was already committed or "
                              "has a buffer attached",
                              wl_resource_get_id (surface_resource));
      return;
    }

  layer_surface = g_new0 (LayerSurface, 1);
  layer_surface->shell = shell;
  layer_surface->namespace = g_strdup (namespace);

  if (output_resource)
    {
      MetaWaylandOutput *wayland_output;
      MetaMonitor *monitor = NULL;

      wayland_output = meta_wayland_output_from_resource (output_resource);
      if (wayland_output)
        monitor = meta_wayland_output_get_monitor (wayland_output);

      layer_surface->output_explicit = TRUE;
      set_output_monitor (layer_surface, monitor);
    }
  else
    {
      set_output_monitor (layer_surface, choose_default_monitor (layer_surface));
    }

  g_queue_init (&layer_surface->configure_serials);
  layer_surface_state_init (&layer_surface->pending, layer);
  layer_surface_state_init (&layer_surface->current, layer);

  layer_surface->role =
    meta_wayland_external_shell_role_assign (surface,
                                             &role_vtable,
                                             layer_surface,
                                             (GDestroyNotify) layer_surface_destroy);
  if (!layer_surface->role)
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SHELL_V1_ERROR_ROLE,
                              "wl_surface@%d already has another role",
                              wl_resource_get_id (surface_resource));
      g_free (layer_surface->namespace);
      g_free (layer_surface->output_connector);
      g_free (layer_surface);
      return;
    }

  layer_surface->resource =
    wl_resource_create (client,
                        &zwlr_layer_surface_v1_interface,
                        wl_resource_get_version (resource),
                        id);
  wl_resource_set_implementation (layer_surface->resource,
                                  &layer_surface_interface,
                                  layer_surface,
                                  layer_surface_resource_destroy);

  layer_surface->window =
    meta_wayland_external_shell_role_create_window (layer_surface->role);

  shell->surfaces = g_list_prepend (shell->surfaces, layer_surface);

  /* The requested wl_output is already gone or inactive. */
  if (layer_surface->output_explicit && get_target_monitor (layer_surface) < 0)
    close_layer_surface (layer_surface);
}

static void
layer_shell_destroy_request (struct wl_client   *client,
                             struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct zwlr_layer_shell_v1_interface layer_shell_interface = {
  layer_shell_get_layer_surface,
  layer_shell_destroy_request,
};

static void
bind_layer_shell (struct wl_client *client,
                  void             *data,
                  uint32_t          version,
                  uint32_t          id)
{
  MetaLayerShell *shell = data;
  struct wl_resource *resource;

  resource = wl_resource_create (client,
                                 &zwlr_layer_shell_v1_interface,
                                 version,
                                 id);
  wl_resource_set_implementation (resource,
                                  &layer_shell_interface,
                                  shell,
                                  NULL);
}

MetaLayerShell *
meta_layer_shell_new (MetaPlugin *plugin)
{
  MetaLayerShell *shell;
  MetaContext *context;

  shell = g_new0 (MetaLayerShell, 1);
  shell->plugin = plugin;
  shell->display = meta_plugin_get_display (plugin);
  context = meta_display_get_context (shell->display);
  shell->compositor = meta_context_get_wayland_compositor (context);

  if (!shell->compositor)
    {
      g_free (shell);
      return NULL;
    }

  shell->monitor_manager =
    meta_backend_get_monitor_manager (meta_context_get_backend (context));
  shell->wl_display =
    meta_wayland_compositor_get_wayland_display (shell->compositor);
  shell->global = wl_global_create (shell->wl_display,
                                    &zwlr_layer_shell_v1_interface,
                                    5,
                                    shell,
                                    bind_layer_shell);

  if (!shell->global)
    {
      g_free (shell);
      return NULL;
    }

  shell->monitors_changed_id =
    g_signal_connect (shell->monitor_manager, "monitors-changed",
                      G_CALLBACK (on_monitors_changed), shell);

  return shell;
}

void
meta_layer_shell_free (MetaLayerShell *shell)
{
  GList *l;

  if (!shell)
    return;

  g_clear_signal_handler (&shell->monitors_changed_id, shell->monitor_manager);
  g_clear_pointer (&shell->global, wl_global_destroy);

  for (l = shell->surfaces; l; l = l->next)
    {
      LayerSurface *layer_surface = l->data;

      layer_surface->shell = NULL;
      if (layer_surface->resource)
        zwlr_layer_surface_v1_send_closed (layer_surface->resource);
      if (layer_surface->role)
        meta_wayland_external_shell_role_destroy_window (layer_surface->role);
    }
  g_clear_pointer (&shell->surfaces, g_list_free);

  g_free (shell);
}
