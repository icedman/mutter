/*
 * Copyright (C) 2026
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
 */

#include "config.h"

#include "wayland/meta-wayland-plugin-shell.h"

#include "core/display-private.h"
#include "core/window-private.h"
#include "wayland/meta-wayland-actor-surface.h"
#include "wayland/meta-wayland-surface-private.h"
#include "wayland/meta-wayland-xdg-shell.h"
#include "wayland/meta-wayland.h"
#include "wayland/meta-window-wayland.h"

static MetaDisplay *
display_from_surface (MetaWaylandSurface *surface)
{
  MetaContext *context =
    meta_wayland_compositor_get_context (surface->compositor);

  return meta_context_get_display (context);
}

GType
meta_wayland_plugin_shell_surface_get_type (void)
{
  return META_TYPE_WAYLAND_SHELL_SURFACE;
}

gboolean
meta_wayland_plugin_surface_assign_role (MetaWaylandSurface *surface,
                                         GType               role_type)
{
  return meta_wayland_surface_assign_role (surface, role_type, NULL);
}

MetaWaylandSurface *
meta_wayland_plugin_role_get_surface (gpointer role)
{
  return meta_wayland_surface_role_get_surface (META_WAYLAND_SURFACE_ROLE (role));
}

MetaWindow *
meta_wayland_plugin_shell_surface_create_window (gpointer shell_surface)
{
  MetaWaylandSurface *surface =
    meta_wayland_plugin_role_get_surface (shell_surface);
  MetaWindow *window;

  meta_wayland_plugin_shell_surface_destroy_window (shell_surface);
  meta_wayland_actor_surface_reset_actor (META_WAYLAND_ACTOR_SURFACE (shell_surface));

  window = meta_window_wayland_new (display_from_surface (surface), surface);
  meta_wayland_shell_surface_set_window (META_WAYLAND_SHELL_SURFACE (shell_surface),
                                         window);

  /* The shell positions these windows itself; don't let Mutter's default
   * placement move them on first map. */
  window->placed = TRUE;

  return window;
}

void
meta_wayland_plugin_shell_surface_destroy_window (gpointer shell_surface)
{
  meta_wayland_shell_surface_destroy_window (META_WAYLAND_SHELL_SURFACE (shell_surface));
}

void
meta_wayland_plugin_surface_notify_unmapped (MetaWaylandSurface *surface)
{
  meta_wayland_surface_notify_unmapped (surface);
}

/* Like xdg-shell does: complete the window's pending configurations from the
 * client's acks and let the new buffer size and position take effect. */
void
meta_wayland_plugin_surface_finish_configure (MetaWaylandSurface      *surface,
                                              MetaWaylandSurfaceState *pending)
{
  MetaWindow *window;
  int width, height;

  if (!meta_wayland_surface_get_buffer (surface) ||
      !pending->has_acked_configure_serial)
    return;

  window = meta_wayland_surface_get_toplevel_window (surface);
  width = meta_wayland_surface_get_width (surface);
  height = meta_wayland_surface_get_height (surface);

  if (window && width > 0 && height > 0)
    {
      meta_window_wayland_finish_move_resize (window,
                                              (MtkRectangle) {
                                                .width = width,
                                                .height = height,
                                              },
                                              pending);
    }
}

void
meta_wayland_plugin_surface_pong (MetaWaylandSurface *surface,
                                  uint32_t            serial)
{
  meta_display_pong_for_serial (display_from_surface (surface), serial);
}

MetaWaylandSurface *
meta_wayland_plugin_surface_get_toplevel (MetaWaylandSurface *surface)
{
  return meta_wayland_surface_get_toplevel (surface);
}

gboolean
meta_wayland_plugin_popup_set_parent_surface (struct wl_resource *popup_resource,
                                              MetaWaylandSurface *parent_surface)
{
  return meta_wayland_xdg_popup_set_parent_surface (popup_resource,
                                                    parent_surface);
}

gboolean
meta_wayland_plugin_ping_client (struct wl_client *client,
                                 uint32_t          serial)
{
  return meta_wayland_xdg_shell_ping_client (client, serial);
}
