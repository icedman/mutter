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

#pragma once

#include "meta/common.h"
#include "wayland/meta-wayland-shell-surface.h"

G_BEGIN_DECLS

#define META_TYPE_WAYLAND_EXTERNAL_SHELL_ROLE (meta_wayland_external_shell_role_get_type ())
G_DECLARE_FINAL_TYPE (MetaWaylandExternalShellRole,
                      meta_wayland_external_shell_role,
                      META, WAYLAND_EXTERNAL_SHELL_ROLE,
                      MetaWaylandShellSurface)

typedef struct _MetaWaylandExternalShellRoleVTable
{
  void (*commit) (MetaWaylandExternalShellRole *role,
                  MetaWaylandSurfaceState      *pending);
  void (*map) (MetaWaylandExternalShellRole *role);
  void (*unmap) (MetaWaylandExternalShellRole *role);
  void (*destroy) (MetaWaylandExternalShellRole *role);
  void (*configure) (MetaWaylandExternalShellRole       *role,
                     MetaWaylandWindowConfiguration    *configuration);
  void (*managed) (MetaWaylandExternalShellRole *role,
                   MetaWindow                   *window);
  void (*ping) (MetaWaylandExternalShellRole *role,
                uint32_t                      serial);
  void (*close) (MetaWaylandExternalShellRole *role);
} MetaWaylandExternalShellRoleVTable;

META_EXPORT
MetaWaylandExternalShellRole *
meta_wayland_external_shell_role_assign (MetaWaylandSurface                         *surface,
                                         const MetaWaylandExternalShellRoleVTable   *vtable,
                                         gpointer                                    user_data,
                                         GDestroyNotify                              user_data_destroy);

META_EXPORT
gboolean
meta_wayland_external_shell_role_can_assign (MetaWaylandSurface                         *surface,
                                             const MetaWaylandExternalShellRoleVTable   *vtable);

META_EXPORT
void
meta_wayland_external_shell_role_release (MetaWaylandExternalShellRole *role);

META_EXPORT
MetaWindow *
meta_wayland_external_shell_role_create_window (MetaWaylandExternalShellRole *role);

META_EXPORT
void
meta_wayland_external_shell_role_destroy_window (MetaWaylandExternalShellRole *role);

META_EXPORT
MetaWaylandSurface *
meta_wayland_external_shell_role_get_surface (MetaWaylandExternalShellRole *role);

META_EXPORT
gpointer
meta_wayland_external_shell_role_get_user_data (MetaWaylandExternalShellRole *role);

META_EXPORT
void
meta_wayland_external_shell_role_ack_configure (MetaWaylandExternalShellRole *role,
                                                uint32_t                      serial);

META_EXPORT
void
meta_wayland_external_shell_role_pong (MetaWaylandExternalShellRole *role,
                                       uint32_t                      serial);

G_END_DECLS
