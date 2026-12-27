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

/*
 * What a plugin needs to implement a shell protocol of its own, by deriving a
 * surface role from MetaWaylandShellSurface. The functions here are thin
 * exported wrappers, so that the private headers they cover stay unexported.
 */

#pragma once

#include "meta/common.h"
#include "wayland/meta-wayland-shell-surface.h"

/* The parent type of the plugin's role */
META_EXPORT
GType meta_wayland_plugin_shell_surface_get_type (void);

/* Returns FALSE if the surface already has a role of another type */
META_EXPORT
gboolean meta_wayland_plugin_surface_assign_role (MetaWaylandSurface *surface,
                                                  GType               role_type);

META_EXPORT
MetaWaylandSurface * meta_wayland_plugin_role_get_surface (gpointer role);

/* Replaces the role's window, if any, with a new one the shell places */
META_EXPORT
MetaWindow * meta_wayland_plugin_shell_surface_create_window (gpointer shell_surface);

META_EXPORT
void meta_wayland_plugin_shell_surface_destroy_window (gpointer shell_surface);

/* Tells dependents such as popups that the surface is gone */
META_EXPORT
void meta_wayland_plugin_surface_notify_unmapped (MetaWaylandSurface *surface);

/* Completes the window configurations acknowledged by a commit */
META_EXPORT
void meta_wayland_plugin_surface_finish_configure (MetaWaylandSurface      *surface,
                                                   MetaWaylandSurfaceState *pending);

META_EXPORT
void meta_wayland_plugin_surface_pong (MetaWaylandSurface *surface,
                                       uint32_t            serial);

/* The toplevel surface that a popup or subsurface belongs to */
META_EXPORT
MetaWaylandSurface * meta_wayland_plugin_surface_get_toplevel (MetaWaylandSurface *surface);

/* Gives an xdg_popup that was created without a parent one of the plugin's
 * surfaces as its parent */
META_EXPORT
gboolean meta_wayland_plugin_popup_set_parent_surface (struct wl_resource *popup_resource,
                                                       MetaWaylandSurface *parent_surface);

/* For protocols without a ping of their own; the pong needs no handling */
META_EXPORT
gboolean meta_wayland_plugin_ping_client (struct wl_client *client,
                                          uint32_t          serial);
