/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/surface-state.h"
#include "compositor/mutterland/layer-shell.h"
#include "compositor/mutterland/external-shell-role.h"
#include "compositor/mutterland/plugin-config.h"
#include "compositor/mutterland/session-lock.h"

#include <json-glib/json-glib.h>
#include <wayland-server-core.h>

#include "backends/meta-monitor-private.h"
#include "core/window-private.h"
#include "meta/boxes.h"
#include "meta/compositor.h"
#include "meta/display.h"
#include "meta/meta-later.h"
#include "meta/meta-backend.h"
#include "meta/meta-context.h"
#include "meta/meta-logical-monitor.h"
#include "meta/meta-monitor-manager.h"
#include "meta/meta-monitor.h"
#include "meta/meta-wayland-compositor.h"
#include "meta/window.h"
#include "wayland/meta-wayland-plugin-shell.h"
#include "wayland/meta-wayland-client-private.h"
#include "wayland/meta-wayland-filter-manager.h"
#include "wayland/meta-wayland-idle-inhibit.h"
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

static const char * layer_shell_idle_inhibit_ignore (MetaWaylandSurface *surface,
                                                     gpointer            user_data);

struct _MetaLayerShell
{
  MetaPlugin *plugin;
  MetaDisplay *display;
  MetaWaylandCompositor *compositor;
  struct wl_display *wl_display;
  struct wl_global *global;
  GList *surfaces;
  uint64_t next_seq;
  unsigned int rearrange_later_id;
  gboolean arranging;
  MetaMonitorManager *monitor_manager;
  gulong monitors_changed_id;
  gulong focus_window_id;
  gulong in_fullscreen_id;
  int policy;
  gboolean ignore_idle_inhibit;
  gboolean updating_focus;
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

  /* Order of creation; surfaces in a layer are arranged in this order. */
  uint64_t seq;

  /* The pending state was applied by a commit since the last (re)map
   * cycle started, so a configure may be sent. */
  gboolean state_applied;
  gboolean mapped;

  /* Result of the last arrangement pass. */
  MtkRectangle arranged;
  uint32_t last_configure_width;
  uint32_t last_configure_height;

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
  layer_surface->state_applied = TRUE;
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

static void
reset_configure_state (LayerSurface *layer_surface)
{
  layer_surface->configured = FALSE;
  layer_surface->configure_sent = FALSE;
  layer_surface->state_applied = FALSE;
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
get_monitor_index (MetaMonitorManager *monitor_manager,
                   MetaMonitor        *monitor)
{
  MetaLogicalMonitor *logical_monitor;
  int number;

  logical_monitor = meta_monitor_get_logical_monitor (monitor);
  if (!logical_monitor)
    return -1;

  /* A monitor that was just removed can still be reachable here, with a
   * logical monitor that is no longer part of the layout. */
  number = meta_logical_monitor_get_number (logical_monitor);
  if (number < 0 ||
      number >= g_list_length (meta_monitor_manager_get_logical_monitors (monitor_manager)))
    return -1;

  return number;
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

      if (get_monitor_index (layer_surface->shell->monitor_manager, monitor) == index)
        return monitor;
    }

  for (l = meta_monitor_manager_get_monitors (layer_surface->shell->monitor_manager);
       l; l = l->next)
    {
      if (get_monitor_index (layer_surface->shell->monitor_manager, l->data) >= 0)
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

  return get_monitor_index (layer_surface->shell->monitor_manager, monitor);
}

static void
send_configure_with_serial (LayerSurface *layer_surface,
                            uint32_t      serial,
                            uint32_t      width,
                            uint32_t      height)
{
  if (!layer_surface->resource || layer_surface->closed)
    return;

  layer_surface->last_configure_serial = serial;
  layer_surface->last_configure_width = width;
  layer_surface->last_configure_height = height;
  layer_surface->configure_sent = TRUE;
  g_queue_push_tail (&layer_surface->configure_serials,
                     GUINT_TO_POINTER (layer_surface->last_configure_serial));

  zwlr_layer_surface_v1_send_configure (layer_surface->resource,
                                        layer_surface->last_configure_serial,
                                        width,
                                        height);
}

static void
send_configure (LayerSurface *layer_surface,
                uint32_t      width,
                uint32_t      height)
{
  if (!layer_surface->shell)
    return;

  send_configure_with_serial (layer_surface,
                              wl_display_next_serial (layer_surface->shell->wl_display),
                              width, height);
}

/* The part of the zone given by @bounds a surface with this state covers. */
static MtkRectangle
calculate_surface_box (const LayerSurfaceState *state,
                       const MtkRectangle      *bounds)
{
  MtkRectangle box = {
    .width = state->desired_width,
    .height = state->desired_height,
  };
  gboolean stretch_h =
    (state->anchor & ANCHOR_HORIZONTAL) == ANCHOR_HORIZONTAL;
  gboolean stretch_v =
    (state->anchor & ANCHOR_VERTICAL) == ANCHOR_VERTICAL;

  if (stretch_h && box.width == 0)
    {
      box.x = bounds->x;
      box.width = bounds->width;
    }
  else if (state->anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT)
    box.x = bounds->x;
  else if (state->anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT)
    box.x = bounds->x + bounds->width - box.width;
  else
    box.x = bounds->x + bounds->width / 2 - box.width / 2;

  if (stretch_v && box.height == 0)
    {
      box.y = bounds->y;
      box.height = bounds->height;
    }
  else if (state->anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP)
    box.y = bounds->y;
  else if (state->anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM)
    box.y = bounds->y + bounds->height - box.height;
  else
    box.y = bounds->y + bounds->height / 2 - box.height / 2;

  /* Margins only apply on anchored edges. */
  if (stretch_h)
    {
      box.x += state->margin_left;
      box.width -= state->margin_left + state->margin_right;
    }
  else if (state->anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT)
    box.x += state->margin_left;
  else if (state->anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT)
    box.x -= state->margin_right;

  if (stretch_v)
    {
      box.y += state->margin_top;
      box.height -= state->margin_top + state->margin_bottom;
    }
  else if (state->anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP)
    box.y += state->margin_top;
  else if (state->anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM)
    box.y -= state->margin_bottom;

  box.width = MAX (box.width, 0);
  box.height = MAX (box.height, 0);

  return box;
}

/* Remove the area reserved by an exclusive surface from the usable area. */
static void
apply_exclusive_zone (LayerSurface       *layer_surface,
                      const MtkRectangle *full,
                      MtkRectangle       *usable,
                      MetaStrut          *strut)
{
  const LayerSurfaceState *state = &layer_surface->current;
  int zone = state->exclusive_zone;

  if (zone <= 0)
    return;

  switch (layer_surface->effective_exclusive_edge)
    {
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP:
      zone += state->margin_top;
      usable->y += zone;
      usable->height -= zone;
      break;
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM:
      zone += state->margin_bottom;
      usable->height -= zone;
      break;
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT:
      zone += state->margin_left;
      usable->x += zone;
      usable->width -= zone;
      break;
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT:
      zone += state->margin_right;
      usable->width -= zone;
      break;
    default:
      return;
    }

  usable->width = MAX (usable->width, 0);
  usable->height = MAX (usable->height, 0);

  /* The strut covers the band between the monitor edge and the new edge of
   * the usable area, so it includes the margin and any earlier zones. */
  strut->rect = *full;
  switch (layer_surface->effective_exclusive_edge)
    {
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP:
      strut->side = META_SIDE_TOP;
      strut->rect.height = usable->y - full->y;
      break;
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM:
      strut->side = META_SIDE_BOTTOM;
      strut->rect.y = usable->y + usable->height;
      strut->rect.height = full->y + full->height - strut->rect.y;
      break;
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT:
      strut->side = META_SIDE_LEFT;
      strut->rect.width = usable->x - full->x;
      break;
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT:
      strut->side = META_SIDE_RIGHT;
      strut->rect.x = usable->x + usable->width;
      strut->rect.width = full->x + full->width - strut->rect.x;
      break;
    default:
      break;
    }
}

/* A fullscreen window covers the top layer of its monitor; only the overlay
 * layer stays above it. */
static gboolean
is_below_fullscreen (LayerSurface *layer_surface)
{
  int monitor;

  if (layer_surface->current.layer != ZWLR_LAYER_SHELL_V1_LAYER_TOP ||
      !layer_surface->shell)
    return FALSE;

  monitor = get_target_monitor (layer_surface);

  return monitor >= 0 &&
         meta_display_get_monitor_in_fullscreen (layer_surface->shell->display,
                                                 monitor);
}

/* Shell surfaces are not normal windows: they are not constrained to the
 * work area (which they shape themselves), nor shown as applications. */
static void
update_window_type (LayerSurface *layer_surface)
{
  if (!layer_surface->window)
    return;

  MetaStackLayer stack_layer;

  switch (layer_surface->current.layer)
    {
    case ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND:
      stack_layer = META_LAYER_DESKTOP;
      break;
    case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM:
      stack_layer = META_LAYER_BOTTOM;
      break;
    case ZWLR_LAYER_SHELL_V1_LAYER_TOP:
      stack_layer = is_below_fullscreen (layer_surface) ?
                    META_LAYER_BOTTOM : META_LAYER_TOP;
      break;
    case ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY:
    default:
      /* Above everything, including fullscreen windows */
      stack_layer = META_LAYER_TOP + 1;
      break;
    }

  meta_window_set_type (layer_surface->window,
                        layer_surface->current.layer ==
                        ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND ?
                        META_WINDOW_DESKTOP : META_WINDOW_DOCK);
  meta_window_set_stack_layer_override (layer_surface->window, TRUE,
                                        stack_layer);
}

/*
 * Keyboard interactivity: none surfaces never take focus, on-demand ones can
 * be focused by the user, and an exclusive surface on the top or overlay
 * layer holds the focus while it is mapped. Exclusive on the other layers is
 * treated as on-demand, as other compositors do.
 */
static gboolean
is_exclusive_focus_holder (LayerSurface *layer_surface)
{
  return layer_surface->mapped && !layer_surface->closed &&
         layer_surface->window &&
         !is_below_fullscreen (layer_surface) &&
         layer_surface->current.keyboard_interactivity ==
         ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE &&
         (layer_surface->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_TOP ||
          layer_surface->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY);
}

static void
update_focus_policy (LayerSurface *layer_surface)
{
  gboolean none;

  if (!layer_surface->window)
    return;

  none = layer_surface->current.keyboard_interactivity ==
         ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE;
  /* An unmapped or covered surface can't hold the focus either. */
  meta_window_set_shell_focus_policy (layer_surface->window,
                                      !none && layer_surface->mapped &&
                                      !is_below_fullscreen (layer_surface),
                                      !none);
}

/* The exclusive surface that should hold the focus: the highest layer, and
 * the most recently created one among equals. */
static LayerSurface *
find_exclusive_focus_holder (MetaLayerShell *shell)
{
  LayerSurface *best = NULL;
  GList *l;

  for (l = shell->surfaces; l; l = l->next)
    {
      LayerSurface *layer_surface = l->data;

      if (!is_exclusive_focus_holder (layer_surface))
        continue;

      if (!best ||
          layer_surface->current.layer > best->current.layer ||
          (layer_surface->current.layer == best->current.layer &&
           layer_surface->seq > best->seq))
        best = layer_surface;
    }

  return best;
}

static void
update_keyboard_focus (MetaLayerShell *shell)
{
  LayerSurface *holder;

  /* A locked session owns the keyboard focus. */
  if (!shell || shell->updating_focus || meta_session_lock_is_active ())
    return;

  holder = find_exclusive_focus_holder (shell);
  if (!holder || meta_window_has_focus (holder->window))
    return;

  shell->updating_focus = TRUE;
  meta_window_focus (holder->window,
                     meta_display_get_current_time_roundtrip (shell->display));
  shell->updating_focus = FALSE;
}

static void
on_focus_window_changed (MetaDisplay    *display,
                         GParamSpec     *pspec,
                         MetaLayerShell *shell)
{
  /* Nobody else may take the focus away from an exclusive surface. */
  update_keyboard_focus (shell);
}

/* Reserve (or release) the work area space for normal windows. */
static void
update_strut (LayerSurface *layer_surface,
              MetaStrut    *strut)
{
  GSList *struts = NULL;

  if (!layer_surface->window)
    return;

  if (strut && strut->side != 0 &&
      strut->rect.width > 0 && strut->rect.height > 0)
    struts = g_slist_prepend (NULL, g_memdup2 (strut, sizeof (MetaStrut)));

  meta_window_set_struts (layer_surface->window, struts);
}

static void
arrange_surface (LayerSurface       *layer_surface,
                 const MtkRectangle *full,
                 MtkRectangle       *usable,
                 gboolean            exclusive)
{
  const MtkRectangle *bounds;
  MtkRectangle box;
  MetaStrut strut = { 0 };

  /* A zone of -1 means "extend to the edges, ignoring other exclusive zones" */
  bounds = layer_surface->current.exclusive_zone == -1 ? full : usable;
  box = calculate_surface_box (&layer_surface->current, bounds);
  layer_surface->arranged = box;

  if (exclusive && layer_surface->mapped)
    apply_exclusive_zone (layer_surface, full, usable, &strut);
  update_window_type (layer_surface);
  update_focus_policy (layer_surface);
  update_strut (layer_surface, &strut);

  /* Initial configure, or the arranged size changed. Sizes the client asked
   * for explicitly are echoed back, so reacting to our own configure can't
   * start a loop: the same input yields the same configure, which isn't sent
   * twice. */
  if (layer_surface->mapped && layer_surface->configured &&
      layer_surface->window)
    {
      /* Resizing the window makes the window machinery request a configure
       * (see role_configure). */
      meta_window_move_resize_frame (layer_surface->window, FALSE,
                                     box.x, box.y, MAX (box.width, 1),
                                     MAX (box.height, 1));
    }
  else if (!layer_surface->configure_sent ||
           box.width != layer_surface->last_configure_width ||
           box.height != layer_surface->last_configure_height)
    {
      /* Initial configure, or the size changed before the surface mapped. */
      send_configure (layer_surface, box.width, box.height);
    }
}

static const uint32_t layers_top_down[] = {
  ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
  ZWLR_LAYER_SHELL_V1_LAYER_TOP,
  ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM,
  ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,
};

static void
arrange_monitor (MetaLayerShell *shell,
                 int             monitor,
                 GList          *surfaces)
{
  MtkRectangle full;
  MtkRectangle usable;
  int pass, i;
  GList *l;

  meta_display_get_monitor_geometry (shell->display, monitor, &full);
  usable = full;

  /* Exclusive surfaces first, so all other surfaces see the area they
   * leave; within a pass, higher layers first. */
  for (pass = 0; pass < 2; pass++)
    {
      gboolean exclusive = pass == 0;

      for (i = 0; i < G_N_ELEMENTS (layers_top_down); i++)
        {
          for (l = surfaces; l; l = l->next)
            {
              LayerSurface *layer_surface = l->data;

              if (layer_surface->current.layer != layers_top_down[i])
                continue;

              if ((layer_surface->current.exclusive_zone > 0) != exclusive)
                continue;

              arrange_surface (layer_surface, &full, &usable, exclusive);
            }
        }
    }
}

static void arrange_all (MetaLayerShell *shell);

static gboolean
rearrange_later_cb (gpointer user_data)
{
  MetaLayerShell *shell = user_data;

  shell->rearrange_later_id = 0;
  arrange_all (shell);

  return G_SOURCE_REMOVE;
}

/*
 * Moving a window that was only just mapped has no effect until Mutter has
 * shown it, so arrange once more before the next frame.
 */
static void
queue_rearrange (MetaLayerShell *shell)
{
  MetaCompositor *compositor;

  if (!shell || shell->rearrange_later_id)
    return;

  compositor = meta_display_get_compositor (shell->display);
  shell->rearrange_later_id =
    meta_laters_add (meta_compositor_get_laters (compositor),
                     META_LATER_BEFORE_REDRAW,
                     rearrange_later_cb, shell, NULL);
}

static int
compare_surface_seq (gconstpointer a,
                     gconstpointer b)
{
  const LayerSurface *surface_a = a;
  const LayerSurface *surface_b = b;

  if (surface_a->seq == surface_b->seq)
    return 0;

  return surface_a->seq < surface_b->seq ? -1 : 1;
}

/*
 * Arrange every output: work out the geometry of every layer surface that
 * has committed its state, send configures for new or changed sizes and move
 * the mapped windows. Called whenever something that affects the result
 * changes; it is cheap and idempotent.
 */
static void
arrange_all (MetaLayerShell *shell)
{
  g_autoptr (GList) eligible = NULL;
  GList *l;

  if (!shell || shell->arranging)
    return;

  shell->arranging = TRUE;

  for (l = shell->surfaces; l; l = l->next)
    {
      LayerSurface *layer_surface = l->data;

      if (layer_surface->resource && !layer_surface->closed &&
          layer_surface->state_applied)
        eligible = g_list_prepend (eligible, layer_surface);
    }
  eligible = g_list_sort (eligible, compare_surface_seq);

  while (eligible)
    {
      g_autoptr (GList) on_monitor = NULL;
      GList *rest = NULL;
      int monitor = -1;

      for (l = eligible; l; l = l->next)
        {
          LayerSurface *layer_surface = l->data;
          int surface_monitor = get_target_monitor (layer_surface);

          if (monitor < 0 && surface_monitor >= 0)
            monitor = surface_monitor;

          if (surface_monitor < 0)
            continue;

          if (surface_monitor == monitor)
            on_monitor = g_list_prepend (on_monitor, layer_surface);
          else
            rest = g_list_prepend (rest, layer_surface);
        }

      if (monitor < 0)
        {
          g_list_free (rest);
          break;
        }

      on_monitor = g_list_reverse (on_monitor);
      arrange_monitor (shell, monitor, on_monitor);

      g_list_free (eligible);
      eligible = g_list_reverse (rest);
    }

  shell->arranging = FALSE;

  update_keyboard_focus (shell);
}

static void
close_layer_surface (LayerSurface *layer_surface)
{
  if (layer_surface->closed)
    return;

  layer_surface->closed = TRUE;
  layer_surface->mapped = FALSE;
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

  /* Sizes and positions follow the new layout. */
  arrange_all (shell);
}

static void
on_in_fullscreen_changed (MetaDisplay    *display,
                          MetaLayerShell *shell)
{
  /* Restack the top layer and update who may hold the focus. */
  arrange_all (shell);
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
      if (surface_state_has_new_buffer (pending))
        {
          wl_resource_post_error (layer_surface->resource,
                                  ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE,
                                  "buffer committed before configure was acknowledged");
          return;
        }

      if (!apply_pending_state (layer_surface))
        return;

      /* Sends the initial configure. */
      arrange_all (layer_surface->shell);
      return;
    }

  if (!apply_pending_state (layer_surface))
    return;

  arrange_all (layer_surface->shell);
}

static void
role_map (MetaWaylandExternalShellRole *role)
{
  LayerSurface *layer_surface =
    meta_wayland_external_shell_role_get_user_data (role);

  layer_surface->mapped = TRUE;
  arrange_all (layer_surface->shell);
  queue_rearrange (layer_surface->shell);
}

static void
role_unmap (MetaWaylandExternalShellRole *role)
{
  LayerSurface *layer_surface =
    meta_wayland_external_shell_role_get_user_data (role);

  layer_surface->mapped = FALSE;
  reset_configure_state (layer_surface);
  update_strut (layer_surface, NULL);
  update_focus_policy (layer_surface);

  /* Whatever this surface reserved is available to the others again. */
  arrange_all (layer_surface->shell);
}

static void
role_configure (MetaWaylandExternalShellRole    *role,
                MetaWaylandWindowConfiguration *configuration)
{
  LayerSurface *layer_surface =
    meta_wayland_external_shell_role_get_user_data (role);

  /* The arrangement pass moves and resizes the window; the window machinery
   * then asks for the configure to be sent. Use its serial so the client's
   * ack completes the pending move/resize. */
  if (!configuration->has_size || !layer_surface->resource ||
      layer_surface->closed)
    return;

  send_configure_with_serial (layer_surface,
                              configuration->serial,
                              configuration->width / configuration->scale,
                              configuration->height / configuration->scale);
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

  if (!client || !meta_wayland_plugin_ping_client (client, serial))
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

  /* The wl_surface is gone: the layer surface is inert. */
  if (!layer_surface)
    return;

  layer_surface->pending.desired_width = width;
  layer_surface->pending.desired_height = height;
}

static void
layer_surface_set_anchor (struct wl_client   *client,
                          struct wl_resource *resource,
                          uint32_t            anchor)
{
  LayerSurface *layer_surface = wl_resource_get_user_data (resource);

  /* The wl_surface is gone: the layer surface is inert. */
  if (!layer_surface)
    return;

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

  /* The wl_surface is gone: the layer surface is inert. */
  if (!layer_surface)
    return;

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

  /* The wl_surface is gone: the layer surface is inert. */
  if (!layer_surface)
    return;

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

  /* The wl_surface is gone: the layer surface is inert. */
  if (!layer_surface)
    return;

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

  /* The wl_surface is gone: the layer surface is inert. */
  if (!layer_surface)
    return;
  MetaWaylandSurface *surface;

  surface = meta_wayland_external_shell_role_get_surface (layer_surface->role);
  if (!meta_wayland_plugin_popup_set_parent_surface (popup, surface))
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

  /* The wl_surface is gone: the layer surface is inert. */
  if (!layer_surface)
    return;

  if (!consume_configure_serial (layer_surface, serial))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE,
                              "unknown configure serial %u", serial);
      return;
    }

  layer_surface->configured = TRUE;
  meta_wayland_external_shell_role_ack_configure (layer_surface->role, serial);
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

  /* The wl_surface is gone: the layer surface is inert. */
  if (!layer_surface)
    return;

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

  /* The wl_surface is gone: the layer surface is inert. */
  if (!layer_surface)
    return;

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
  MetaLayerShell *shell;

  if (!layer_surface)
    return;

  shell = layer_surface->shell;
  layer_surface->resource = NULL;
  layer_surface->closed = TRUE;
  layer_surface->mapped = FALSE;
  if (layer_surface->shell)
    layer_surface->shell->surfaces =
      g_list_remove (layer_surface->shell->surfaces, layer_surface);

  /* Frees layer_surface. */
  if (layer_surface->role)
    meta_wayland_external_shell_role_release (layer_surface->role);

  /* Give back whatever the surface reserved. */
  arrange_all (shell);
}

static void
layer_surface_destroy (LayerSurface *layer_surface)
{
  /* Keep the resource alive but inert; the client destroys it when it
   * wants to and requests on it must not be a protocol error. */
  if (layer_surface->resource)
    wl_resource_set_user_data (layer_surface->resource, NULL);

  if (layer_surface->shell)
    {
      MetaLayerShell *shell = layer_surface->shell;

      shell->surfaces = g_list_remove (shell->surfaces, layer_surface);
      layer_surface->shell = NULL;
      /* The wl_surface is being disposed; don't touch focus right now. */
      queue_rearrange (shell);
    }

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

  /* A surface whose layer surface was destroyed may get another one. */
  if (!meta_wayland_external_shell_role_can_assign (surface, &role_vtable))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SHELL_V1_ERROR_ROLE,
                              "wl_surface@%d already has a role assigned",
                              wl_resource_get_id (surface_resource));
      return;
    }

  /* A reused surface has been committed before, but must be unmapped. */
  if ((surface->role ?
       surface_has_buffer (surface) :
       surface_has_ever_committed (surface)) ||
      surface_has_pending_buffer_attached (surface))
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

  layer_surface->seq = shell->next_seq++;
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

/*
 * Exposure policy, selected with the MUTTER_LAYER_SHELL environment variable:
 *  - unset or "1": every client sees zwlr_layer_shell_v1 (development default)
 *  - "restricted": only clients that were granted the layer-shell capability
 *    (compositor-launched clients) see it
 *  - "0": the global is not advertised at all
 */
typedef enum
{
  LAYER_SHELL_POLICY_ALL,
  LAYER_SHELL_POLICY_RESTRICTED,
  LAYER_SHELL_POLICY_OFF,
} LayerShellPolicy;

static LayerShellPolicy
get_policy (void)
{
  const char *value = g_getenv ("MUTTER_LAYER_SHELL");

  if (!value || g_str_equal (value, "1"))
    return LAYER_SHELL_POLICY_ALL;
  if (g_str_equal (value, "restricted"))
    return LAYER_SHELL_POLICY_RESTRICTED;
  if (g_str_equal (value, "0"))
    return LAYER_SHELL_POLICY_OFF;

  g_warning ("Unknown MUTTER_LAYER_SHELL value '%s', "
             "expected 0, 1 or restricted; disabling layer-shell", value);
  return LAYER_SHELL_POLICY_OFF;
}

static MetaWaylandAccess
layer_shell_filter (const struct wl_client *wl_client,
                    const struct wl_global *global,
                    gpointer                user_data)
{
  MetaWaylandClient *client = meta_get_wayland_client (wl_client);

  if (!client ||
      !meta_wayland_client_has_caps (client,
                                     META_WAYLAND_CLIENT_CAPS_LAYER_SHELL))
    return META_WAYLAND_ACCESS_DENIED;

  return META_WAYLAND_ACCESS_ALLOWED;
}

/* "idle_inhibit": { "ignore_layer_shell": false } turns this off. Layer
 * surfaces (e.g. a shell's bar) usually only inhibit to mirror state that is
 * already tracked elsewhere, and can latch idle inhibition on forever. */
static gboolean
load_ignore_idle_inhibit (void)
{
  g_autoptr (JsonParser) parser = meta_plugin_config_load ();
  JsonObject *root, *section;
  JsonNode *node;

  if (!parser)
    return TRUE;

  root = json_node_get_object (json_parser_get_root (parser));
  if (!root ||
      !json_object_has_member (root, "idle_inhibit") ||
      !JSON_NODE_HOLDS_OBJECT (json_object_get_member (root, "idle_inhibit")))
    return TRUE;

  section = json_object_get_object_member (root, "idle_inhibit");
  node = json_object_get_member (section, "ignore_layer_shell");
  if (!node)
    return TRUE;

  /* json-glib reads a string such as "true" as FALSE, so check the type. */
  if (!JSON_NODE_HOLDS_VALUE (node) ||
      json_node_get_value_type (node) != G_TYPE_BOOLEAN)
    {
      g_warning ("idle_inhibit.ignore_layer_shell must be a boolean");
      return TRUE;
    }

  return json_node_get_boolean (node);
}

static const char *
layer_shell_idle_inhibit_ignore (MetaWaylandSurface *surface,
                                 gpointer            user_data)
{
  MetaLayerShell *shell = user_data;
  GList *l;

  for (l = shell->surfaces; l; l = l->next)
    {
      LayerSurface *layer_surface = l->data;

      if (layer_surface->role &&
          (gpointer) surface->role == (gpointer) layer_surface->role)
        return layer_surface->namespace ? layer_surface->namespace
                                        : "layer-shell surface";
    }

  return NULL;
}

MetaLayerShell *
meta_layer_shell_new (MetaPlugin *plugin)
{
  MetaLayerShell *shell;
  MetaContext *context;

  if (get_policy () == LAYER_SHELL_POLICY_OFF)
    return NULL;

  shell = g_new0 (MetaLayerShell, 1);
  shell->policy = get_policy ();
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

  shell->ignore_idle_inhibit = load_ignore_idle_inhibit ();
  if (shell->ignore_idle_inhibit)
    meta_wayland_idle_inhibit_set_ignore_func (layer_shell_idle_inhibit_ignore,
                                               shell);

  if (shell->policy == LAYER_SHELL_POLICY_RESTRICTED)
    meta_wayland_filter_manager_add_global (
      meta_wayland_compositor_get_filter_manager (shell->compositor),
      shell->global, layer_shell_filter, shell);

  shell->monitors_changed_id =
    g_signal_connect (shell->monitor_manager, "monitors-changed",
                      G_CALLBACK (on_monitors_changed), shell);
  shell->focus_window_id =
    g_signal_connect (shell->display, "notify::focus-window",
                      G_CALLBACK (on_focus_window_changed), shell);
  shell->in_fullscreen_id =
    g_signal_connect (shell->display, "in-fullscreen-changed",
                      G_CALLBACK (on_in_fullscreen_changed), shell);

  return shell;
}

void
meta_layer_shell_free (MetaLayerShell *shell)
{
  GList *l;

  if (!shell)
    return;

  g_clear_signal_handler (&shell->monitors_changed_id, shell->monitor_manager);
  g_clear_signal_handler (&shell->focus_window_id, shell->display);
  g_clear_signal_handler (&shell->in_fullscreen_id, shell->display);
  if (shell->ignore_idle_inhibit)
    meta_wayland_idle_inhibit_set_ignore_func (NULL, NULL);
  if (shell->rearrange_later_id)
    {
      MetaCompositor *compositor = meta_display_get_compositor (shell->display);

      meta_laters_remove (meta_compositor_get_laters (compositor),
                          shell->rearrange_later_id);
      shell->rearrange_later_id = 0;
    }
  if (shell->policy == LAYER_SHELL_POLICY_RESTRICTED && shell->global)
    meta_wayland_filter_manager_remove_global (
      meta_wayland_compositor_get_filter_manager (shell->compositor),
      shell->global);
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
