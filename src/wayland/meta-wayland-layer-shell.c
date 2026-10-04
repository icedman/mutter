/*
 * Copyright (C) 2026 The Mutter Authors
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://www.gnu.org/licenses/>.
 *
 */

/*
 * Implementation of wlr-layer-shell-unstable-v1.
 *
 * Every layer surface is backed by a MetaWindowWayland of type
 * META_WINDOW_DOCK (META_WINDOW_DESKTOP for the background layer), so that
 * stacking, input, workspaces and struts are handled by the regular window
 * machinery. See agents/LAYER_SHELL.md for the design.
 *
 * Geometry flow: the layer shell arranges all surfaces of a logical monitor
 * and applies the result with meta_window_move_resize(). MetaWindowWayland
 * then decides whether a configure is needed and sends it through the
 * MetaWaylandShellSurface::configure vfunc; the position travels inside the
 * MetaWaylandWindowConfiguration and is applied by
 * meta_window_wayland_finish_move_resize() once the client acked and
 * committed a buffer.
 */

#include "config.h"

#include "wayland/meta-wayland-layer-shell.h"

#include "backends/meta-logical-monitor-private.h"
#include "core/display-private.h"
#include "core/window-private.h"
#include "wayland/meta-wayland-actor-surface.h"
#include "wayland/meta-wayland-outputs.h"
#include "wayland/meta-wayland-private.h"
#include "wayland/meta-wayland-surface-private.h"
#include "wayland/meta-wayland-versions.h"
#include "wayland/meta-wayland-window-configuration.h"
#include "wayland/meta-wayland.h"
#include "wayland/meta-window-wayland.h"

#include "wlr-layer-shell-unstable-v1-server-protocol.h"

#define LAYER_SURFACE_ANCHOR_ALL (ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | \
                                  ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | \
                                  ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | \
                                  ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT)

#define LAYER_SURFACE_ANCHOR_HORIZONTAL (ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | \
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT)

#define LAYER_SURFACE_ANCHOR_VERTICAL (ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | \
                                       ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM)

#define META_WAYLAND_LAYER_SHELL_DATA_KEY "-meta-wayland-layer-shell"

typedef enum _MetaWaylandLayerSurfaceStateField
{
  META_WAYLAND_LAYER_SURFACE_STATE_SIZE = 1 << 0,
  META_WAYLAND_LAYER_SURFACE_STATE_ANCHOR = 1 << 1,
  META_WAYLAND_LAYER_SURFACE_STATE_EXCLUSIVE_ZONE = 1 << 2,
  META_WAYLAND_LAYER_SURFACE_STATE_MARGIN = 1 << 3,
  META_WAYLAND_LAYER_SURFACE_STATE_KEYBOARD_INTERACTIVITY = 1 << 4,
  META_WAYLAND_LAYER_SURFACE_STATE_LAYER = 1 << 5,
  META_WAYLAND_LAYER_SURFACE_STATE_EXCLUSIVE_EDGE = 1 << 6,
} MetaWaylandLayerSurfaceStateField;

typedef struct _MetaWaylandLayerSurfaceState
{
  /* Fields set since the last commit. */
  MetaWaylandLayerSurfaceStateField committed;

  uint32_t desired_width;
  uint32_t desired_height;
  uint32_t anchor;
  int32_t exclusive_zone;
  struct {
    int32_t top;
    int32_t right;
    int32_t bottom;
    int32_t left;
  } margin;
  enum zwlr_layer_surface_v1_keyboard_interactivity keyboard_interactivity;
  enum zwlr_layer_shell_v1_layer layer;
  uint32_t exclusive_edge;
} MetaWaylandLayerSurfaceState;

typedef struct _MetaWaylandLayerShell
{
  MetaWaylandCompositor *compositor;

  /* MetaWaylandLayerSurface, in creation order */
  GList *surfaces;
} MetaWaylandLayerShell;

struct _MetaWaylandLayerSurface
{
  MetaWaylandShellSurface parent;

  struct wl_resource *resource;

  char *namespace;
  MetaLogicalMonitor *logical_monitor;

  MetaWaylandLayerSurfaceState pending;
  MetaWaylandLayerSurfaceState current;

  /* The initial (buffer-less) commit happened; the surface takes part in
   * arranging from then on. */
  gboolean initial_commit_done;
  /* At least one configure event was acked. */
  gboolean configure_acked;
  /* The applied state has a buffer. */
  gboolean mapped;
  /* The committed state requires the monitor to be re-arranged. */
  gboolean needs_arrange;

  /* Result of the last arrangement, in stage coordinates. */
  gboolean has_arranged_rect;
  MtkRectangle arranged_rect;

  /* Set once 'closed' was sent; further commits are ignored. */
  gboolean closed;

  gboolean finalizing;
};

G_DEFINE_FINAL_TYPE (MetaWaylandLayerSurface,
                     meta_wayland_layer_surface,
                     META_TYPE_WAYLAND_SHELL_SURFACE)

static void meta_wayland_layer_shell_arrange (MetaWaylandLayerShell *layer_shell,
                                              MetaLogicalMonitor    *logical_monitor);

static MetaWaylandLayerShell *
meta_wayland_layer_shell_from_compositor (MetaWaylandCompositor *compositor)
{
  return g_object_get_data (G_OBJECT (compositor),
                            META_WAYLAND_LAYER_SHELL_DATA_KEY);
}

static MetaDisplay *
display_from_surface (MetaWaylandSurface *surface)
{
  MetaContext *context =
    meta_wayland_compositor_get_context (surface->compositor);

  return meta_context_get_display (context);
}

static MetaWaylandSurface *
surface_from_layer_surface (MetaWaylandLayerSurface *layer_surface)
{
  return meta_wayland_surface_role_get_surface (
    META_WAYLAND_SURFACE_ROLE (layer_surface));
}

static MetaWaylandLayerShell *
layer_shell_from_layer_surface (MetaWaylandLayerSurface *layer_surface)
{
  MetaWaylandSurface *surface = surface_from_layer_surface (layer_surface);

  return meta_wayland_layer_shell_from_compositor (surface->compositor);
}

static MetaWindow *
window_from_layer_surface (MetaWaylandLayerSurface *layer_surface)
{
  return meta_wayland_surface_get_window (surface_from_layer_surface (layer_surface));
}

static MetaWindowType
window_type_for_layer (enum zwlr_layer_shell_v1_layer layer)
{
  if (layer == ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND)
    return META_WINDOW_DESKTOP;
  else
    return META_WINDOW_DOCK;
}

static void
meta_wayland_layer_surface_send_closed (MetaWaylandLayerSurface *layer_surface)
{
  if (layer_surface->closed)
    return;

  layer_surface->closed = TRUE;

  if (layer_surface->resource)
    zwlr_layer_surface_v1_send_closed (layer_surface->resource);
}

static void
meta_wayland_layer_surface_create_window (MetaWaylandLayerSurface *layer_surface)
{
  MetaWaylandShellSurface *shell_surface =
    META_WAYLAND_SHELL_SURFACE (layer_surface);
  MetaWaylandSurface *surface = surface_from_layer_surface (layer_surface);
  MetaWindow *window;

  meta_wayland_shell_surface_destroy_window (shell_surface);
  meta_wayland_actor_surface_reset_actor (META_WAYLAND_ACTOR_SURFACE (layer_surface));

  window = meta_window_wayland_new (display_from_surface (surface), surface);

  /* The window type is only known after construction, and whether a window
   * is placed on all workspaces is decided during construction based on
   * the type (see meta_window_constructed()), so stick it explicitly. */
  meta_window_set_type (window, window_type_for_layer (layer_surface->current.layer));
  meta_window_stick (window);

  if (layer_surface->namespace &&
      g_utf8_validate (layer_surface->namespace, -1, NULL))
    meta_window_set_title (window, layer_surface->namespace);

  meta_wayland_shell_surface_set_window (shell_surface, window);
}

static void
meta_wayland_layer_surface_update_stack_layer (MetaWaylandLayerSurface *layer_surface)
{
  MetaWindow *window = window_from_layer_surface (layer_surface);
  MetaWindowType window_type;

  if (!window)
    return;

  window_type = window_type_for_layer (layer_surface->current.layer);

  /* Changing the type also recalculates the stack layer. */
  if (window->type != window_type)
    meta_window_set_type (window, window_type);
  else
    meta_window_update_layer (window);
}

static gboolean
meta_wayland_layer_surface_is_arrangeable (MetaWaylandLayerSurface *layer_surface)
{
  return (layer_surface->resource &&
          !layer_surface->closed &&
          layer_surface->initial_commit_done &&
          window_from_layer_surface (layer_surface));
}

/* Returns the edge the exclusive zone applies to, or 0 if none. */
static uint32_t
get_exclusive_edge (const MetaWaylandLayerSurfaceState *state)
{
  if (state->exclusive_edge)
    return state->exclusive_edge;

  switch (state->anchor)
    {
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP:
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | LAYER_SURFACE_ANCHOR_HORIZONTAL:
      return ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM:
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | LAYER_SURFACE_ANCHOR_HORIZONTAL:
      return ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT:
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | LAYER_SURFACE_ANCHOR_VERTICAL:
      return ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT:
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT | LAYER_SURFACE_ANCHOR_VERTICAL:
      return ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    default:
      return 0;
    }
}

static void
apply_exclusive_zone (const MetaWaylandLayerSurfaceState *state,
                      MtkRectangle                       *usable)
{
  int amount;

  if (state->exclusive_zone <= 0)
    return;

  switch (get_exclusive_edge (state))
    {
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP:
      amount = state->exclusive_zone + state->margin.top;
      if (amount <= 0)
        return;
      usable->y += amount;
      usable->height -= amount;
      break;
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM:
      amount = state->exclusive_zone + state->margin.bottom;
      if (amount <= 0)
        return;
      usable->height -= amount;
      break;
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT:
      amount = state->exclusive_zone + state->margin.left;
      if (amount <= 0)
        return;
      usable->x += amount;
      usable->width -= amount;
      break;
    case ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT:
      amount = state->exclusive_zone + state->margin.right;
      if (amount <= 0)
        return;
      usable->width -= amount;
      break;
    default:
      break;
    }
}

/*
 * Computes the box of a layer surface within @bounds, following the
 * semantics of wlroots' wlr_scene_layer_surface_v1_configure().
 */
static MtkRectangle
calculate_layer_surface_rect (const MetaWaylandLayerSurfaceState *state,
                              const MtkRectangle                 *bounds)
{
  MtkRectangle rect = {
    .width = state->desired_width,
    .height = state->desired_height,
  };
  uint32_t anchor = state->anchor;

  if (rect.width == 0 &&
      (anchor & LAYER_SURFACE_ANCHOR_HORIZONTAL) == LAYER_SURFACE_ANCHOR_HORIZONTAL)
    {
      rect.x = bounds->x + state->margin.left;
      rect.width = bounds->width - (state->margin.left + state->margin.right);
    }
  else if ((anchor & LAYER_SURFACE_ANCHOR_HORIZONTAL) == LAYER_SURFACE_ANCHOR_HORIZONTAL)
    {
      rect.x = bounds->x + (bounds->width / 2) - (rect.width / 2);
    }
  else if (anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT)
    {
      rect.x = bounds->x + state->margin.left;
    }
  else if (anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT)
    {
      rect.x = bounds->x + bounds->width - (rect.width + state->margin.right);
    }
  else
    {
      rect.x = bounds->x + (bounds->width / 2) - (rect.width / 2);
    }

  if (rect.height == 0 &&
      (anchor & LAYER_SURFACE_ANCHOR_VERTICAL) == LAYER_SURFACE_ANCHOR_VERTICAL)
    {
      rect.y = bounds->y + state->margin.top;
      rect.height = bounds->height - (state->margin.top + state->margin.bottom);
    }
  else if ((anchor & LAYER_SURFACE_ANCHOR_VERTICAL) == LAYER_SURFACE_ANCHOR_VERTICAL)
    {
      rect.y = bounds->y + (bounds->height / 2) - (rect.height / 2);
    }
  else if (anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP)
    {
      rect.y = bounds->y + state->margin.top;
    }
  else if (anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM)
    {
      rect.y = bounds->y + bounds->height - (rect.height + state->margin.bottom);
    }
  else
    {
      rect.y = bounds->y + (bounds->height / 2) - (rect.height / 2);
    }

  return rect;
}

/* Moves the window to the arranged position if something else (e.g. an
 * acked but outdated configuration) put it elsewhere. */
static void
meta_wayland_layer_surface_sync_position (MetaWaylandLayerSurface *layer_surface)
{
  MetaWindow *window = window_from_layer_surface (layer_surface);
  MtkRectangle frame_rect;

  if (!window || !layer_surface->has_arranged_rect || !layer_surface->mapped)
    return;

  meta_window_get_frame_rect (window, &frame_rect);
  if (frame_rect.x == layer_surface->arranged_rect.x &&
      frame_rect.y == layer_surface->arranged_rect.y)
    return;

  meta_window_move_resize (window,
                           META_MOVE_RESIZE_MOVE_ACTION,
                           layer_surface->arranged_rect);
}

static void
meta_wayland_layer_surface_apply_rect (MetaWaylandLayerSurface *layer_surface,
                                       const MtkRectangle      *rect)
{
  MetaWindow *window = window_from_layer_surface (layer_surface);
  gboolean size_changed;
  gboolean position_changed;

  size_changed = (!layer_surface->has_arranged_rect ||
                  layer_surface->arranged_rect.width != rect->width ||
                  layer_surface->arranged_rect.height != rect->height);
  position_changed = (!layer_surface->has_arranged_rect ||
                      layer_surface->arranged_rect.x != rect->x ||
                      layer_surface->arranged_rect.y != rect->y);

  layer_surface->arranged_rect = *rect;
  layer_surface->has_arranged_rect = TRUE;

  if (size_changed)
    {
      meta_topic (META_DEBUG_WAYLAND,
                  "Layer shell: configuring '%s' to %d,%d %dx%d",
                  layer_surface->namespace,
                  rect->x, rect->y, rect->width, rect->height);

      /* Results in a configure carrying the new size and position. */
      meta_window_move_resize (window,
                               (META_MOVE_RESIZE_MOVE_ACTION |
                                META_MOVE_RESIZE_RESIZE_ACTION),
                               *rect);
    }
  else if (position_changed)
    {
      meta_topic (META_DEBUG_WAYLAND,
                  "Layer shell: moving '%s' to %d,%d",
                  layer_surface->namespace, rect->x, rect->y);

      meta_window_move_resize (window, META_MOVE_RESIZE_MOVE_ACTION, *rect);
    }
}

static void
meta_wayland_layer_surface_arrange (MetaWaylandLayerSurface *layer_surface,
                                    const MtkRectangle      *full_area,
                                    MtkRectangle            *usable_area)
{
  const MetaWaylandLayerSurfaceState *state = &layer_surface->current;
  const MtkRectangle *bounds;
  MtkRectangle rect;

  if (state->exclusive_zone == -1)
    bounds = full_area;
  else
    bounds = usable_area;

  rect = calculate_layer_surface_rect (state, bounds);

  if (rect.width <= 0 || rect.height <= 0)
    {
      meta_topic (META_DEBUG_WAYLAND,
                  "Layer shell: '%s' has no room (%dx%d), closing",
                  layer_surface->namespace, rect.width, rect.height);
      meta_wayland_layer_surface_send_closed (layer_surface);
      meta_wayland_shell_surface_destroy_window (META_WAYLAND_SHELL_SURFACE (layer_surface));
      return;
    }

  meta_wayland_layer_surface_apply_rect (layer_surface, &rect);

  apply_exclusive_zone (state, usable_area);
}

static void
meta_wayland_layer_shell_arrange (MetaWaylandLayerShell *layer_shell,
                                  MetaLogicalMonitor    *logical_monitor)
{
  static const enum zwlr_layer_shell_v1_layer layers[] = {
    ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
    ZWLR_LAYER_SHELL_V1_LAYER_TOP,
    ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM,
    ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,
  };
  MtkRectangle full_area;
  MtkRectangle usable_area;
  int pass;
  size_t i;

  if (!layer_shell || !logical_monitor)
    return;

  full_area = meta_logical_monitor_get_layout (logical_monitor);
  usable_area = full_area;

  /* Surfaces with an exclusive zone go first, so that the result does not
   * depend on the order surfaces were created in. */
  for (pass = 0; pass < 2; pass++)
    {
      gboolean exclusive_pass = pass == 0;

      for (i = 0; i < G_N_ELEMENTS (layers); i++)
        {
          GList *l;

          for (l = layer_shell->surfaces; l; l = l->next)
            {
              MetaWaylandLayerSurface *layer_surface = l->data;
              gboolean is_exclusive;

              if (layer_surface->logical_monitor != logical_monitor)
                continue;

              if (layer_surface->current.layer != layers[i])
                continue;

              if (!meta_wayland_layer_surface_is_arrangeable (layer_surface))
                continue;

              is_exclusive = layer_surface->current.exclusive_zone > 0;
              if (is_exclusive != exclusive_pass)
                continue;

              meta_wayland_layer_surface_arrange (layer_surface,
                                                  &full_area,
                                                  &usable_area);
            }
        }
    }

  meta_topic (META_DEBUG_WAYLAND,
              "Layer shell: arranged monitor %d, usable area %d,%d %dx%d",
              logical_monitor->number,
              usable_area.x, usable_area.y,
              usable_area.width, usable_area.height);
}

static void
meta_wayland_layer_surface_queue_arrange (MetaWaylandLayerSurface *layer_surface)
{
  meta_wayland_layer_shell_arrange (layer_shell_from_layer_surface (layer_surface),
                                    layer_surface->logical_monitor);
}

/* zwlr_layer_surface_v1 */

static void
layer_surface_set_size (struct wl_client   *client,
                        struct wl_resource *resource,
                        uint32_t            width,
                        uint32_t            height)
{
  MetaWaylandLayerSurface *layer_surface = wl_resource_get_user_data (resource);

  layer_surface->pending.desired_width = width;
  layer_surface->pending.desired_height = height;
  layer_surface->pending.committed |= META_WAYLAND_LAYER_SURFACE_STATE_SIZE;
}

static void
layer_surface_set_anchor (struct wl_client   *client,
                          struct wl_resource *resource,
                          uint32_t            anchor)
{
  MetaWaylandLayerSurface *layer_surface = wl_resource_get_user_data (resource);

  if (anchor & ~LAYER_SURFACE_ANCHOR_ALL)
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_ANCHOR,
                              "Invalid anchor %u", anchor);
      return;
    }

  layer_surface->pending.anchor = anchor;
  layer_surface->pending.committed |= META_WAYLAND_LAYER_SURFACE_STATE_ANCHOR;
}

static void
layer_surface_set_exclusive_zone (struct wl_client   *client,
                                  struct wl_resource *resource,
                                  int32_t             zone)
{
  MetaWaylandLayerSurface *layer_surface = wl_resource_get_user_data (resource);

  layer_surface->pending.exclusive_zone = zone;
  layer_surface->pending.committed |=
    META_WAYLAND_LAYER_SURFACE_STATE_EXCLUSIVE_ZONE;
}

static void
layer_surface_set_margin (struct wl_client   *client,
                          struct wl_resource *resource,
                          int32_t             top,
                          int32_t             right,
                          int32_t             bottom,
                          int32_t             left)
{
  MetaWaylandLayerSurface *layer_surface = wl_resource_get_user_data (resource);

  layer_surface->pending.margin.top = top;
  layer_surface->pending.margin.right = right;
  layer_surface->pending.margin.bottom = bottom;
  layer_surface->pending.margin.left = left;
  layer_surface->pending.committed |= META_WAYLAND_LAYER_SURFACE_STATE_MARGIN;
}

static void
layer_surface_set_keyboard_interactivity (struct wl_client   *client,
                                          struct wl_resource *resource,
                                          uint32_t            keyboard_interactivity)
{
  MetaWaylandLayerSurface *layer_surface = wl_resource_get_user_data (resource);
  uint32_t max_value;

  /* Before version 4 this was a boolean. */
  if (wl_resource_get_version (resource) >=
      ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND_SINCE_VERSION)
    max_value = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND;
  else
    max_value = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;

  if (keyboard_interactivity > max_value)
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_KEYBOARD_INTERACTIVITY,
                              "Invalid keyboard interactivity %u",
                              keyboard_interactivity);
      return;
    }

  layer_surface->pending.keyboard_interactivity = keyboard_interactivity;
  layer_surface->pending.committed |=
    META_WAYLAND_LAYER_SURFACE_STATE_KEYBOARD_INTERACTIVITY;
}

static void
layer_surface_get_popup (struct wl_client   *client,
                         struct wl_resource *resource,
                         struct wl_resource *popup_resource)
{
  meta_topic (META_DEBUG_WAYLAND,
              "Layer shell: get_popup not implemented yet");
}

static void
layer_surface_ack_configure (struct wl_client   *client,
                             struct wl_resource *resource,
                             uint32_t            serial)
{
  MetaWaylandLayerSurface *layer_surface = wl_resource_get_user_data (resource);
  MetaWaylandSurface *surface = surface_from_layer_surface (layer_surface);
  MetaWaylandSurfaceState *pending;
  MetaWindow *window;

  if (layer_surface->closed)
    return;

  window = window_from_layer_surface (layer_surface);
  if (!window ||
      !meta_window_wayland_peek_configuration (META_WINDOW_WAYLAND (window),
                                              serial))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE,
                              "Wrong configure serial %u", serial);
      return;
    }

  pending = meta_wayland_surface_get_pending_state (surface);
  if (!pending)
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE,
                              "Underlying wl_surface already destroyed");
      return;
    }

  pending->has_acked_configure_serial = TRUE;
  pending->acked_configure_serial = serial;
  layer_surface->configure_acked = TRUE;
}

static void
layer_surface_destroy (struct wl_client   *client,
                       struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static void
layer_surface_set_layer (struct wl_client   *client,
                         struct wl_resource *resource,
                         uint32_t            layer)
{
  MetaWaylandLayerSurface *layer_surface = wl_resource_get_user_data (resource);

  if (layer > ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY)
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SHELL_V1_ERROR_INVALID_LAYER,
                              "Invalid layer %u", layer);
      return;
    }

  layer_surface->pending.layer = layer;
  layer_surface->pending.committed |= META_WAYLAND_LAYER_SURFACE_STATE_LAYER;
}

static void
layer_surface_set_exclusive_edge (struct wl_client   *client,
                                  struct wl_resource *resource,
                                  uint32_t            edge)
{
  MetaWaylandLayerSurface *layer_surface = wl_resource_get_user_data (resource);

  /* At most a single edge. Whether the surface is actually anchored to it
   * can only be checked on commit, as the anchor may change with it. */
  if ((edge & ~LAYER_SURFACE_ANCHOR_ALL) || (edge & (edge - 1)) != 0)
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_EXCLUSIVE_EDGE,
                              "Invalid exclusive edge %u", edge);
      return;
    }

  layer_surface->pending.exclusive_edge = edge;
  layer_surface->pending.committed |=
    META_WAYLAND_LAYER_SURFACE_STATE_EXCLUSIVE_EDGE;
}

static const struct zwlr_layer_surface_v1_interface meta_wayland_layer_surface_interface = {
  layer_surface_set_size,
  layer_surface_set_anchor,
  layer_surface_set_exclusive_zone,
  layer_surface_set_margin,
  layer_surface_set_keyboard_interactivity,
  layer_surface_get_popup,
  layer_surface_ack_configure,
  layer_surface_destroy,
  layer_surface_set_layer,
  layer_surface_set_exclusive_edge,
};

static void
layer_surface_destructor (struct wl_resource *resource)
{
  MetaWaylandLayerSurface *layer_surface = wl_resource_get_user_data (resource);
  gboolean was_arranged = meta_wayland_layer_surface_is_arrangeable (layer_surface);

  meta_wayland_shell_surface_destroy_window (META_WAYLAND_SHELL_SURFACE (layer_surface));
  layer_surface->resource = NULL;
  layer_surface->mapped = FALSE;

  /* Other surfaces may have been placed relative to this one. */
  if (was_arranged && !layer_surface->finalizing)
    meta_wayland_layer_surface_queue_arrange (layer_surface);
}

/* MetaWaylandLayerSurface */

static gboolean
validate_committed_state (MetaWaylandLayerSurface      *layer_surface,
                          MetaWaylandLayerSurfaceState *state,
                          MetaWaylandSurfaceState      *pending)
{
  if (state->desired_width == 0 &&
      (state->anchor & LAYER_SURFACE_ANCHOR_HORIZONTAL) != LAYER_SURFACE_ANCHOR_HORIZONTAL)
    {
      wl_resource_post_error (layer_surface->resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SIZE,
                              "Width 0 requires anchoring to left and right");
      return FALSE;
    }

  if (state->desired_height == 0 &&
      (state->anchor & LAYER_SURFACE_ANCHOR_VERTICAL) != LAYER_SURFACE_ANCHOR_VERTICAL)
    {
      wl_resource_post_error (layer_surface->resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SIZE,
                              "Height 0 requires anchoring to top and bottom");
      return FALSE;
    }

  if (state->exclusive_edge && !(state->exclusive_edge & state->anchor))
    {
      wl_resource_post_error (layer_surface->resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_EXCLUSIVE_EDGE,
                              "Exclusive edge %u is not anchored",
                              state->exclusive_edge);
      return FALSE;
    }

  if (pending->newly_attached && pending->buffer &&
      !layer_surface->configure_acked)
    {
      wl_resource_post_error (layer_surface->resource,
                              ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE,
                              "Buffer committed before acking a configure");
      return FALSE;
    }

  return TRUE;
}

static void
meta_wayland_layer_surface_commit_state (MetaWaylandSurfaceRole  *surface_role,
                                         MetaWaylandTransaction  *transaction,
                                         MetaWaylandSurfaceState *pending)
{
  MetaWaylandLayerSurface *layer_surface =
    META_WAYLAND_LAYER_SURFACE (surface_role);
  MetaWaylandSurfaceRoleClass *surface_role_class =
    META_WAYLAND_SURFACE_ROLE_CLASS (meta_wayland_layer_surface_parent_class);
  enum zwlr_layer_shell_v1_layer old_layer;

  if (surface_role_class->commit_state)
    surface_role_class->commit_state (surface_role, transaction, pending);

  if (!layer_surface->resource || layer_surface->closed)
    return;

  if (!validate_committed_state (layer_surface, &layer_surface->pending, pending))
    return;

  if (!layer_surface->initial_commit_done ||
      layer_surface->pending.committed != 0)
    layer_surface->needs_arrange = TRUE;

  old_layer = layer_surface->current.layer;

  layer_surface->current = layer_surface->pending;
  layer_surface->pending.committed = 0;
  layer_surface->initial_commit_done = TRUE;

  if (layer_surface->current.layer != old_layer)
    meta_wayland_layer_surface_update_stack_layer (layer_surface);
}

static void
meta_wayland_layer_surface_assigned (MetaWaylandSurfaceRole *surface_role)
{
  MetaWaylandLayerSurface *layer_surface =
    META_WAYLAND_LAYER_SURFACE (surface_role);
  MetaWaylandSurfaceRoleClass *surface_role_class =
    META_WAYLAND_SURFACE_ROLE_CLASS (meta_wayland_layer_surface_parent_class);

  /* A role object is reused when a wl_surface gets a new layer surface
   * after the previous one was destroyed, so start from scratch. */
  layer_surface->pending = (MetaWaylandLayerSurfaceState) { 0 };
  layer_surface->current = (MetaWaylandLayerSurfaceState) { 0 };
  layer_surface->initial_commit_done = FALSE;
  layer_surface->configure_acked = FALSE;
  layer_surface->mapped = FALSE;
  layer_surface->needs_arrange = FALSE;
  layer_surface->has_arranged_rect = FALSE;
  layer_surface->closed = FALSE;
  g_clear_pointer (&layer_surface->namespace, g_free);
  g_clear_weak_pointer (&layer_surface->logical_monitor);

  surface_role_class->assigned (surface_role);
}

static void
meta_wayland_layer_surface_apply_state (MetaWaylandSurfaceRole  *surface_role,
                                        MetaWaylandSurfaceState *pending)
{
  MetaWaylandSurfaceRoleClass *surface_role_class =
    META_WAYLAND_SURFACE_ROLE_CLASS (meta_wayland_layer_surface_parent_class);
  MetaWaylandSurface *surface =
    meta_wayland_surface_role_get_surface (surface_role);

  if (!meta_wayland_surface_get_window (surface))
    {
      meta_wayland_actor_surface_queue_frame_callbacks (
        META_WAYLAND_ACTOR_SURFACE (surface_role), pending);
      return;
    }

  surface_role_class->apply_state (surface_role, pending);
}

static void
meta_wayland_layer_surface_post_apply_state (MetaWaylandSurfaceRole  *surface_role,
                                             MetaWaylandSurfaceState *pending)
{
  MetaWaylandLayerSurface *layer_surface =
    META_WAYLAND_LAYER_SURFACE (surface_role);
  MetaWaylandShellSurface *shell_surface =
    META_WAYLAND_SHELL_SURFACE (surface_role);
  MetaWaylandSurfaceRoleClass *surface_role_class =
    META_WAYLAND_SURFACE_ROLE_CLASS (meta_wayland_layer_surface_parent_class);
  MetaWaylandSurface *surface =
    meta_wayland_surface_role_get_surface (surface_role);
  MetaWindow *window;
  gboolean was_mapped;

  if (surface_role_class->post_apply_state)
    surface_role_class->post_apply_state (surface_role, pending);

  window = meta_wayland_surface_get_window (surface);
  if (!window || !layer_surface->resource || layer_surface->closed)
    return;

  was_mapped = layer_surface->mapped;

  if (meta_wayland_surface_get_buffer (surface))
    {
      if (!was_mapped ||
          pending->derived.surface_size_changed ||
          pending->has_acked_configure_serial)
        {
          MtkRectangle geometry;

          meta_wayland_shell_surface_calculate_geometry (shell_surface,
                                                         &geometry);
          meta_window_wayland_finish_move_resize (window, geometry, pending);
        }

      layer_surface->mapped = TRUE;
    }
  else
    {
      /* TODO (phase 7): a NULL buffer resets the surface to its initial
       * state, requiring a new initial commit. */
      layer_surface->mapped = FALSE;
    }

  if (layer_surface->needs_arrange || was_mapped != layer_surface->mapped)
    {
      layer_surface->needs_arrange = FALSE;
      meta_wayland_layer_surface_queue_arrange (layer_surface);
    }

  meta_wayland_layer_surface_sync_position (layer_surface);
}

static MetaWaylandSurface *
meta_wayland_layer_surface_get_toplevel (MetaWaylandSurfaceRole *surface_role)
{
  return meta_wayland_surface_role_get_surface (surface_role);
}

static void
meta_wayland_layer_surface_configure (MetaWaylandShellSurface        *shell_surface,
                                      MetaWaylandWindowConfiguration *configuration)
{
  MetaWaylandLayerSurface *layer_surface =
    META_WAYLAND_LAYER_SURFACE (shell_surface);
  int scale = MAX (configuration->scale, 1);
  uint32_t width = 0;
  uint32_t height = 0;

  if (!layer_surface->resource || layer_surface->closed)
    return;

  if (configuration->has_size)
    {
      width = configuration->width / scale;
      height = configuration->height / scale;
    }

  zwlr_layer_surface_v1_send_configure (layer_surface->resource,
                                        configuration->serial,
                                        width, height);
}

static void
meta_wayland_layer_surface_managed (MetaWaylandShellSurface *shell_surface,
                                    MetaWindow              *window)
{
}

static gboolean
meta_wayland_layer_surface_get_stack_layer (MetaWaylandShellSurface *shell_surface,
                                            MetaStackLayer          *out_layer)
{
  MetaWaylandLayerSurface *layer_surface =
    META_WAYLAND_LAYER_SURFACE (shell_surface);

  switch (layer_surface->current.layer)
    {
    case ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND:
      *out_layer = META_LAYER_DESKTOP;
      break;
    case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM:
      *out_layer = META_LAYER_BOTTOM;
      break;
    case ZWLR_LAYER_SHELL_V1_LAYER_TOP:
      /* Like regular docks: stay out of the way of fullscreen windows.
       * Re-evaluated whenever a monitor's fullscreen state changes. */
      if (layer_surface->logical_monitor &&
          layer_surface->logical_monitor->in_fullscreen)
        *out_layer = META_LAYER_BOTTOM;
      else
        *out_layer = META_LAYER_DOCK;
      break;
    case ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY:
      /* Above everything, including fullscreen windows. */
      *out_layer = META_LAYER_OVERRIDE_REDIRECT;
      break;
    default:
      return FALSE;
    }

  return TRUE;
}

static void
meta_wayland_layer_surface_ping (MetaWaylandShellSurface *shell_surface,
                                 uint32_t                 serial)
{
  MetaWaylandSurface *surface =
    surface_from_layer_surface (META_WAYLAND_LAYER_SURFACE (shell_surface));

  /* layer-shell has no ping/pong; never consider these clients unresponsive.
   * The ping is registered before this is called, so pong right away. */
  meta_display_pong_for_serial (display_from_surface (surface), serial);
}

static void
meta_wayland_layer_surface_close (MetaWaylandShellSurface *shell_surface)
{
  meta_wayland_layer_surface_send_closed (META_WAYLAND_LAYER_SURFACE (shell_surface));
}

static void
meta_wayland_layer_surface_finalize (GObject *object)
{
  MetaWaylandLayerSurface *layer_surface = META_WAYLAND_LAYER_SURFACE (object);
  MetaWaylandLayerShell *layer_shell =
    layer_shell_from_layer_surface (layer_surface);

  layer_surface->finalizing = TRUE;

  if (layer_shell)
    layer_shell->surfaces = g_list_remove (layer_shell->surfaces, layer_surface);

  g_clear_pointer (&layer_surface->resource, wl_resource_destroy);
  g_clear_pointer (&layer_surface->namespace, g_free);
  g_clear_weak_pointer (&layer_surface->logical_monitor);

  G_OBJECT_CLASS (meta_wayland_layer_surface_parent_class)->finalize (object);
}

static void
meta_wayland_layer_surface_init (MetaWaylandLayerSurface *layer_surface)
{
}

static void
meta_wayland_layer_surface_class_init (MetaWaylandLayerSurfaceClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  MetaWaylandSurfaceRoleClass *surface_role_class =
    META_WAYLAND_SURFACE_ROLE_CLASS (klass);
  MetaWaylandShellSurfaceClass *shell_surface_class =
    META_WAYLAND_SHELL_SURFACE_CLASS (klass);

  object_class->finalize = meta_wayland_layer_surface_finalize;

  surface_role_class->assigned = meta_wayland_layer_surface_assigned;
  surface_role_class->commit_state = meta_wayland_layer_surface_commit_state;
  surface_role_class->apply_state = meta_wayland_layer_surface_apply_state;
  surface_role_class->post_apply_state = meta_wayland_layer_surface_post_apply_state;
  surface_role_class->get_toplevel = meta_wayland_layer_surface_get_toplevel;

  shell_surface_class->configure = meta_wayland_layer_surface_configure;
  shell_surface_class->managed = meta_wayland_layer_surface_managed;
  shell_surface_class->ping = meta_wayland_layer_surface_ping;
  shell_surface_class->close = meta_wayland_layer_surface_close;
  shell_surface_class->get_stack_layer =
    meta_wayland_layer_surface_get_stack_layer;
}

/* zwlr_layer_shell_v1 */

static MetaLogicalMonitor *
find_logical_monitor (MetaWaylandCompositor *compositor,
                      struct wl_resource    *output_resource)
{
  MetaContext *context = meta_wayland_compositor_get_context (compositor);
  MetaBackend *backend = meta_context_get_backend (context);
  MetaMonitorManager *monitor_manager =
    meta_backend_get_monitor_manager (backend);
  MetaLogicalMonitor *logical_monitor;

  if (output_resource)
    {
      MetaWaylandOutput *wayland_output;
      MetaMonitor *monitor;

      /* NULL if the output went away. */
      wayland_output = wl_resource_get_user_data (output_resource);
      if (!wayland_output)
        return NULL;

      monitor = meta_wayland_output_get_monitor (wayland_output);
      if (!monitor)
        return NULL;

      return meta_monitor_get_logical_monitor (monitor);
    }

  logical_monitor = meta_backend_get_current_logical_monitor (backend);
  if (!logical_monitor)
    logical_monitor =
      meta_monitor_manager_get_primary_logical_monitor (monitor_manager);

  return logical_monitor;
}

static gboolean
surface_has_buffer (MetaWaylandSurface *surface)
{
  MetaWaylandSurfaceState *pending = surface->pending_state;

  return (surface->buffer ||
          surface->unassigned.buffer ||
          (pending && pending->newly_attached && pending->buffer));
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
  MetaWaylandCompositor *compositor = wl_resource_get_user_data (resource);
  MetaWaylandLayerShell *layer_shell =
    meta_wayland_layer_shell_from_compositor (compositor);
  MetaWaylandSurface *surface = wl_resource_get_user_data (surface_resource);
  MetaWaylandLayerSurface *layer_surface;
  MetaLogicalMonitor *logical_monitor;

  if (layer > ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY)
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SHELL_V1_ERROR_INVALID_LAYER,
                              "Invalid layer %u", layer);
      return;
    }

  if (surface->role &&
      (!META_IS_WAYLAND_LAYER_SURFACE (surface->role) ||
       META_WAYLAND_LAYER_SURFACE (surface->role)->resource))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SHELL_V1_ERROR_ROLE,
                              "wl_surface@%d already has a role",
                              wl_resource_get_id (surface_resource));
      return;
    }

  if (surface_has_buffer (surface))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SHELL_V1_ERROR_ALREADY_CONSTRUCTED,
                              "wl_surface@%d has a buffer attached or committed",
                              wl_resource_get_id (surface_resource));
      return;
    }

  if (!meta_wayland_surface_assign_role (surface,
                                         META_TYPE_WAYLAND_LAYER_SURFACE,
                                         NULL))
    {
      wl_resource_post_error (resource,
                              ZWLR_LAYER_SHELL_V1_ERROR_ROLE,
                              "wl_surface@%d already has a different role",
                              wl_resource_get_id (surface_resource));
      return;
    }

  layer_surface = META_WAYLAND_LAYER_SURFACE (surface->role);
  layer_surface->resource =
    wl_resource_create (client,
                        &zwlr_layer_surface_v1_interface,
                        wl_resource_get_version (resource),
                        id);
  wl_resource_set_implementation (layer_surface->resource,
                                  &meta_wayland_layer_surface_interface,
                                  layer_surface,
                                  layer_surface_destructor);

  if (!g_list_find (layer_shell->surfaces, layer_surface))
    layer_shell->surfaces = g_list_append (layer_shell->surfaces, layer_surface);

  layer_surface->namespace = g_strdup (namespace);
  /* The initial layer is not double-buffered. */
  layer_surface->pending.layer = layer;
  layer_surface->current.layer = layer;

  logical_monitor = find_logical_monitor (compositor, output_resource);
  if (!logical_monitor)
    {
      meta_topic (META_DEBUG_WAYLAND,
                  "Layer shell: no monitor for layer surface '%s', closing",
                  namespace);
      meta_wayland_layer_surface_send_closed (layer_surface);
      return;
    }

  g_set_weak_pointer (&layer_surface->logical_monitor, logical_monitor);

  meta_wayland_layer_surface_create_window (layer_surface);

  meta_topic (META_DEBUG_WAYLAND,
              "Layer shell: new layer surface '%s' on layer %u, monitor %d",
              namespace, layer, logical_monitor->number);
}

static void
layer_shell_destroy (struct wl_client   *client,
                     struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct zwlr_layer_shell_v1_interface meta_wayland_layer_shell_interface = {
  layer_shell_get_layer_surface,
  layer_shell_destroy,
};

static void
layer_shell_bind (struct wl_client *client,
                  void             *user_data,
                  uint32_t          version,
                  uint32_t          id)
{
  MetaWaylandCompositor *compositor = user_data;
  struct wl_resource *resource;

  resource = wl_resource_create (client,
                                 &zwlr_layer_shell_v1_interface,
                                 version, id);
  wl_resource_set_implementation (resource,
                                  &meta_wayland_layer_shell_interface,
                                  compositor, NULL);
}

static void
meta_wayland_layer_shell_free (MetaWaylandLayerShell *layer_shell)
{
  g_list_free (layer_shell->surfaces);
  g_free (layer_shell);
}

void
meta_wayland_layer_shell_init (MetaWaylandCompositor *compositor)
{
  struct wl_display *wl_display =
    meta_wayland_compositor_get_wayland_display (compositor);
  MetaWaylandLayerShell *layer_shell;

  layer_shell = g_new0 (MetaWaylandLayerShell, 1);
  layer_shell->compositor = compositor;
  g_object_set_data_full (G_OBJECT (compositor),
                          META_WAYLAND_LAYER_SHELL_DATA_KEY,
                          layer_shell,
                          (GDestroyNotify) meta_wayland_layer_shell_free);

  if (!wl_global_create (wl_display,
                         &zwlr_layer_shell_v1_interface,
                         META_ZWLR_LAYER_SHELL_V1_VERSION,
                         compositor,
                         layer_shell_bind))
    g_error ("Failed to create zwlr_layer_shell_v1 global");
}
