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

#include "wayland/meta-wayland-external-shell-role.h"

#include "core/display-private.h"
#include "core/window-private.h"
#include "wayland/meta-wayland-actor-surface.h"
#include "wayland/meta-wayland-surface-private.h"
#include "wayland/meta-wayland.h"
#include "wayland/meta-window-wayland.h"

struct _MetaWaylandExternalShellRole
{
  MetaWaylandShellSurface parent;

  const MetaWaylandExternalShellRoleVTable *vtable;
  gpointer user_data;
  GDestroyNotify user_data_destroy;

  gboolean mapped;
  gboolean released;
};

G_DEFINE_TYPE (MetaWaylandExternalShellRole,
               meta_wayland_external_shell_role,
               META_TYPE_WAYLAND_SHELL_SURFACE)

enum
{
  PROP_0,

  PROP_VTABLE,
  PROP_USER_DATA,
  PROP_USER_DATA_DESTROY,

  N_PROPS
};

static GParamSpec *obj_props[N_PROPS];

static MetaDisplay *
display_from_surface (MetaWaylandSurface *surface)
{
  MetaContext *context =
    meta_wayland_compositor_get_context (surface->compositor);

  return meta_context_get_display (context);
}

static void
meta_wayland_external_shell_role_set_property (GObject      *object,
                                               unsigned int  prop_id,
                                               const GValue *value,
                                               GParamSpec   *pspec)
{
  MetaWaylandExternalShellRole *role =
    META_WAYLAND_EXTERNAL_SHELL_ROLE (object);

  switch (prop_id)
    {
    case PROP_VTABLE:
      role->vtable = g_value_get_pointer (value);
      break;
    case PROP_USER_DATA:
      role->user_data = g_value_get_pointer (value);
      break;
    case PROP_USER_DATA_DESTROY:
      role->user_data_destroy = g_value_get_pointer (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
meta_wayland_external_shell_role_get_property (GObject    *object,
                                               unsigned int prop_id,
                                               GValue     *value,
                                               GParamSpec *pspec)
{
  MetaWaylandExternalShellRole *role =
    META_WAYLAND_EXTERNAL_SHELL_ROLE (object);

  switch (prop_id)
    {
    case PROP_VTABLE:
      g_value_set_pointer (value, (gpointer) role->vtable);
      break;
    case PROP_USER_DATA:
      g_value_set_pointer (value, role->user_data);
      break;
    case PROP_USER_DATA_DESTROY:
      g_value_set_pointer (value, role->user_data_destroy);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
meta_wayland_external_shell_role_dispose (GObject *object)
{
  MetaWaylandExternalShellRole *role =
    META_WAYLAND_EXTERNAL_SHELL_ROLE (object);

  if (role->vtable)
    {
      const MetaWaylandExternalShellRoleVTable *vtable = role->vtable;

      role->vtable = NULL;

      if (!role->released && vtable->destroy)
        vtable->destroy (role);
    }

  g_clear_pointer (&role->user_data, role->user_data_destroy);

  G_OBJECT_CLASS (meta_wayland_external_shell_role_parent_class)->dispose (object);
}

static void
meta_wayland_external_shell_role_apply_state (MetaWaylandSurfaceRole  *surface_role,
                                              MetaWaylandSurfaceState *pending)
{
  MetaWaylandExternalShellRole *role =
    META_WAYLAND_EXTERNAL_SHELL_ROLE (surface_role);
  MetaWaylandSurfaceRoleClass *surface_role_class =
    META_WAYLAND_SURFACE_ROLE_CLASS (meta_wayland_external_shell_role_parent_class);
  MetaWaylandSurface *surface =
    meta_wayland_surface_role_get_surface (surface_role);
  gboolean mapped;

  surface_role_class->apply_state (surface_role, pending);

  /* No shell object left to tell. */
  if (role->released)
    return;

  /* Like xdg-shell does: complete the window's pending configurations from
   * the client's acks and let the new buffer size and position take effect. */
  if (meta_wayland_surface_get_buffer (surface) &&
      pending->has_acked_configure_serial)
    {
      MetaWindow *window = meta_wayland_surface_get_toplevel_window (surface);
      int width = meta_wayland_surface_get_width (surface);
      int height = meta_wayland_surface_get_height (surface);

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

  if (role->vtable && role->vtable->commit)
    role->vtable->commit (role, pending);

  mapped = meta_wayland_surface_get_buffer (surface) != NULL;
  if (mapped == role->mapped)
    return;

  role->mapped = mapped;

  if (mapped)
    {
      if (role->vtable && role->vtable->map)
        role->vtable->map (role);
    }
  else
    {
      if (role->vtable && role->vtable->unmap)
        role->vtable->unmap (role);

      /* The window stays around, but dependents such as popups must go. */
      meta_wayland_surface_notify_unmapped (surface);
    }
}

static MetaWaylandSurface *
meta_wayland_external_shell_role_get_toplevel (MetaWaylandSurfaceRole *surface_role)
{
  return meta_wayland_surface_role_get_surface (surface_role);
}

static void
meta_wayland_external_shell_role_configure (MetaWaylandShellSurface        *shell_surface,
                                            MetaWaylandWindowConfiguration *configuration)
{
  MetaWaylandExternalShellRole *role =
    META_WAYLAND_EXTERNAL_SHELL_ROLE (shell_surface);

  if (!role->released && role->vtable && role->vtable->configure)
    role->vtable->configure (role, configuration);
}

static void
meta_wayland_external_shell_role_managed (MetaWaylandShellSurface *shell_surface,
                                          MetaWindow              *window)
{
  MetaWaylandExternalShellRole *role =
    META_WAYLAND_EXTERNAL_SHELL_ROLE (shell_surface);

  if (!role->released && role->vtable && role->vtable->managed)
    role->vtable->managed (role, window);
}

static void
meta_wayland_external_shell_role_ping (MetaWaylandShellSurface *shell_surface,
                                       uint32_t                 serial)
{
  MetaWaylandExternalShellRole *role =
    META_WAYLAND_EXTERNAL_SHELL_ROLE (shell_surface);

  if (!role->released && role->vtable && role->vtable->ping)
    role->vtable->ping (role, serial);
  else
    /* No way to reach the client; never let the window be declared dead. */
    meta_wayland_external_shell_role_pong (role, serial);
}

static void
meta_wayland_external_shell_role_close (MetaWaylandShellSurface *shell_surface)
{
  MetaWaylandExternalShellRole *role =
    META_WAYLAND_EXTERNAL_SHELL_ROLE (shell_surface);

  if (!role->released && role->vtable && role->vtable->close)
    role->vtable->close (role);
}

static void
meta_wayland_external_shell_role_init (MetaWaylandExternalShellRole *role)
{
}

static void
meta_wayland_external_shell_role_class_init (MetaWaylandExternalShellRoleClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  MetaWaylandSurfaceRoleClass *surface_role_class =
    META_WAYLAND_SURFACE_ROLE_CLASS (klass);
  MetaWaylandShellSurfaceClass *shell_surface_class =
    META_WAYLAND_SHELL_SURFACE_CLASS (klass);

  object_class->set_property = meta_wayland_external_shell_role_set_property;
  object_class->get_property = meta_wayland_external_shell_role_get_property;
  object_class->dispose = meta_wayland_external_shell_role_dispose;

  surface_role_class->apply_state = meta_wayland_external_shell_role_apply_state;
  surface_role_class->get_toplevel = meta_wayland_external_shell_role_get_toplevel;

  shell_surface_class->configure = meta_wayland_external_shell_role_configure;
  shell_surface_class->managed = meta_wayland_external_shell_role_managed;
  shell_surface_class->ping = meta_wayland_external_shell_role_ping;
  shell_surface_class->close = meta_wayland_external_shell_role_close;

  obj_props[PROP_VTABLE] =
    g_param_spec_pointer ("vtable", NULL, NULL,
                          G_PARAM_READWRITE |
                          G_PARAM_CONSTRUCT_ONLY |
                          G_PARAM_STATIC_STRINGS);
  obj_props[PROP_USER_DATA] =
    g_param_spec_pointer ("user-data", NULL, NULL,
                          G_PARAM_READWRITE |
                          G_PARAM_CONSTRUCT_ONLY |
                          G_PARAM_STATIC_STRINGS);
  obj_props[PROP_USER_DATA_DESTROY] =
    g_param_spec_pointer ("user-data-destroy", NULL, NULL,
                          G_PARAM_READWRITE |
                          G_PARAM_CONSTRUCT_ONLY |
                          G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, N_PROPS, obj_props);
}

/**
 * meta_wayland_external_shell_role_can_assign:
 * @surface: a surface
 * @vtable: the vtable the role would be assigned with
 *
 * Whether meta_wayland_external_shell_role_assign() would succeed: the surface
 * has no role yet, or had one with the same @vtable that has been released.
 */
gboolean
meta_wayland_external_shell_role_can_assign (MetaWaylandSurface                       *surface,
                                             const MetaWaylandExternalShellRoleVTable *vtable)
{
  MetaWaylandExternalShellRole *role;

  g_return_val_if_fail (surface != NULL, FALSE);

  if (!surface->role)
    return TRUE;

  if (!META_IS_WAYLAND_EXTERNAL_SHELL_ROLE (surface->role))
    return FALSE;

  role = META_WAYLAND_EXTERNAL_SHELL_ROLE (surface->role);
  return role->released && role->vtable == vtable;
}

/**
 * meta_wayland_external_shell_role_release:
 * @role: an external shell role
 *
 * Detaches @role from the shell object that owns it, destroying the window and
 * the user data, without calling the vtable. A surface keeps its role for
 * life, but the same kind of shell object may be created for it again.
 */
void
meta_wayland_external_shell_role_release (MetaWaylandExternalShellRole *role)
{
  GDestroyNotify user_data_destroy;
  gpointer user_data;

  g_return_if_fail (META_IS_WAYLAND_EXTERNAL_SHELL_ROLE (role));

  if (role->released)
    return;

  role->released = TRUE;

  meta_wayland_shell_surface_destroy_window (META_WAYLAND_SHELL_SURFACE (role));

  if (role->mapped)
    {
      role->mapped = FALSE;
      meta_wayland_surface_notify_unmapped (
        meta_wayland_surface_role_get_surface (META_WAYLAND_SURFACE_ROLE (role)));
    }

  user_data = g_steal_pointer (&role->user_data);
  user_data_destroy = role->user_data_destroy;
  if (user_data && user_data_destroy)
    user_data_destroy (user_data);
}

MetaWaylandExternalShellRole *
meta_wayland_external_shell_role_assign (MetaWaylandSurface                       *surface,
                                         const MetaWaylandExternalShellRoleVTable *vtable,
                                         gpointer                                  user_data,
                                         GDestroyNotify                            user_data_destroy)
{
  g_return_val_if_fail (surface != NULL, NULL);
  g_return_val_if_fail (vtable != NULL, NULL);

  if (!meta_wayland_external_shell_role_can_assign (surface, vtable))
    return NULL;

  if (surface->role)
    {
      MetaWaylandExternalShellRole *role =
        META_WAYLAND_EXTERNAL_SHELL_ROLE (surface->role);

      role->user_data = user_data;
      role->user_data_destroy = user_data_destroy;
      role->released = FALSE;

      /* The properties are construct-only; only rerun the assigned hook. */
      meta_wayland_surface_assign_role (surface,
                                        META_TYPE_WAYLAND_EXTERNAL_SHELL_ROLE,
                                        NULL);
      return role;
    }

  if (!meta_wayland_surface_assign_role (surface,
                                         META_TYPE_WAYLAND_EXTERNAL_SHELL_ROLE,
                                         "vtable", vtable,
                                         "user-data", user_data,
                                         "user-data-destroy", user_data_destroy,
                                         NULL))
    return NULL;

  return META_WAYLAND_EXTERNAL_SHELL_ROLE (surface->role);
}

MetaWindow *
meta_wayland_external_shell_role_create_window (MetaWaylandExternalShellRole *role)
{
  MetaWaylandShellSurface *shell_surface = META_WAYLAND_SHELL_SURFACE (role);
  MetaWaylandSurfaceRole *surface_role = META_WAYLAND_SURFACE_ROLE (role);
  MetaWaylandSurface *surface;
  MetaWindow *window;

  g_return_val_if_fail (META_IS_WAYLAND_EXTERNAL_SHELL_ROLE (role), NULL);

  surface = meta_wayland_surface_role_get_surface (surface_role);

  meta_wayland_shell_surface_destroy_window (shell_surface);
  meta_wayland_actor_surface_reset_actor (META_WAYLAND_ACTOR_SURFACE (role));

  window = meta_window_wayland_new (display_from_surface (surface), surface);
  meta_wayland_shell_surface_set_window (shell_surface, window);

  /* The shell positions these windows itself; don't let Mutter's default
   * placement move them on first map. */
  window->placed = TRUE;

  return window;
}

void
meta_wayland_external_shell_role_destroy_window (MetaWaylandExternalShellRole *role)
{
  g_return_if_fail (META_IS_WAYLAND_EXTERNAL_SHELL_ROLE (role));

  meta_wayland_shell_surface_destroy_window (META_WAYLAND_SHELL_SURFACE (role));
}

MetaWaylandSurface *
meta_wayland_external_shell_role_get_surface (MetaWaylandExternalShellRole *role)
{
  g_return_val_if_fail (META_IS_WAYLAND_EXTERNAL_SHELL_ROLE (role), NULL);

  return meta_wayland_surface_role_get_surface (META_WAYLAND_SURFACE_ROLE (role));
}

/**
 * meta_wayland_external_shell_role_ack_configure:
 * @role: an external shell role
 * @serial: the configure serial the client acknowledged
 *
 * Records that the client acknowledged @serial, to be applied with the next
 * commit. Configures of window-initiated size changes must use the serial of
 * the #MetaWaylandWindowConfiguration passed to the role's configure vfunc
 * for this to complete them.
 */
void
meta_wayland_external_shell_role_ack_configure (MetaWaylandExternalShellRole *role,
                                                uint32_t                      serial)
{
  MetaWaylandSurface *surface;
  MetaWaylandSurfaceState *pending;

  g_return_if_fail (META_IS_WAYLAND_EXTERNAL_SHELL_ROLE (role));

  surface = meta_wayland_surface_role_get_surface (META_WAYLAND_SURFACE_ROLE (role));
  pending = meta_wayland_surface_get_pending_state (surface);
  if (!pending)
    return;

  pending->has_acked_configure_serial = TRUE;
  pending->acked_configure_serial = serial;
}

/**
 * meta_wayland_external_shell_role_pong:
 * @role: an external shell role
 * @serial: the serial of the ping being answered
 *
 * Completes a ping on behalf of @role, marking its window as alive.
 */
void
meta_wayland_external_shell_role_pong (MetaWaylandExternalShellRole *role,
                                       uint32_t                      serial)
{
  MetaWaylandSurface *surface;

  g_return_if_fail (META_IS_WAYLAND_EXTERNAL_SHELL_ROLE (role));

  surface = meta_wayland_surface_role_get_surface (META_WAYLAND_SURFACE_ROLE (role));
  meta_display_pong_for_serial (display_from_surface (surface), serial);
}

gpointer
meta_wayland_external_shell_role_get_user_data (MetaWaylandExternalShellRole *role)
{
  g_return_val_if_fail (META_IS_WAYLAND_EXTERNAL_SHELL_ROLE (role), NULL);

  return role->user_data;
}
