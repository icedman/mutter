/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * ext-session-lock-v1, hosted by the default plugin. See
 * agents/SESSION-LOCK.md.
 *
 * Step 2: lock state machine and the blank lock group. Lock surfaces
 * (get_lock_surface) and input confinement are not implemented yet.
 */

#include "config.h"

#include "compositor/mutterland/surface-state.h"
#include "compositor/mutterland/session-lock.h"
#include "compositor/mutterland/external-shell-role.h"
#include "compositor/mutterland/session-lock-private.h"

#include <wayland-server-core.h>

#include "clutter/clutter.h"
#include "backends/meta-monitor-private.h"
#include "compositor/meta-window-actor-private.h"
#include "core/window-private.h"
#include "clutter/clutter-stage-private.h"
#include "meta/compositor.h"
#include "meta/display.h"
#include "meta/meta-context.h"
#include "meta/meta-backend.h"
#include "meta/meta-logical-monitor.h"
#include "meta/meta-monitor-manager.h"
#include "meta/meta-monitor.h"
#include "meta/window.h"
#include "meta/meta-wayland-compositor.h"
#include "wayland/meta-wayland-plugin-shell.h"
#include "wayland/meta-wayland-client-private.h"
#include "wayland/meta-wayland-input.h"
#include "wayland/meta-wayland-outputs.h"
#include "wayland/meta-wayland-private.h"
#include "wayland/meta-wayland-seat.h"
#include "wayland/meta-wayland-surface-private.h"
#include "wayland/meta-wayland-window-configuration.h"
#include "wayland/meta-wayland-xdg-shell.h"
#include "wayland/meta-wayland-filter-manager.h"

#include "ext-session-lock-v1-server-protocol.h"

typedef enum
{
  SESSION_LOCK_POLICY_ON,
  SESSION_LOCK_POLICY_RESTRICTED,
  SESSION_LOCK_POLICY_OFF,
} SessionLockPolicy;

typedef enum
{
  LOCK_STATE_UNLOCKED,
  LOCK_STATE_LOCKING,  /* blanking, "locked" not sent yet */
  LOCK_STATE_LOCKED,   /* "locked" sent; owner may be NULL (orphan) */
} LockState;

/* Above everything shell-owned, including layer-shell overlays. */
#define LOCK_STACK_LAYER ((MetaStackLayer) (META_LAYER_TOP + 2))

typedef struct _LockSurface LockSurface;

typedef struct _LockObject
{
  MetaSessionLock *lock;      /* NULL once the plugin side is freed */
  struct wl_resource *resource;
  gboolean sent_locked;
  gboolean finished;
} LockObject;

typedef struct
{
  uint32_t serial;
  int width;
  int height;
} ConfigureRecord;

struct _LockSurface
{
  MetaSessionLock *lock;      /* NULL once the plugin side is freed */
  LockObject *obj;            /* NULL once the lock object is gone */
  struct wl_resource *resource;
  MetaWaylandExternalShellRole *role;
  MetaWindow *window;
  char *connector;

  GQueue configures;          /* ConfigureRecord, oldest first */
  gboolean configure_sent;
  gboolean acked;
  int acked_width;
  int acked_height;
  int last_width;
  int last_height;
  gboolean mapped;
  gboolean closed;
};

struct _MetaSessionLock
{
  MetaPlugin *plugin;
  MetaDisplay *display;
  MetaWaylandCompositor *compositor;
  MetaMonitorManager *monitor_manager;
  ClutterStage *stage;
  SessionLockPolicy policy;
  struct wl_global *global;

  LockState state;
  LockObject *owner;          /* NULL in UNLOCKED and for an orphan lock */
  GList *objects;             /* all live LockObjects */

  GList *surfaces;            /* LockSurface */
  MetaSessionLockLogind *logind;

  ClutterActor *group;
  ClutterActor *blank_group;
  ClutterActor *surface_group;
  GHashTable *painted_views;
  gulong after_paint_id;
  gulong monitors_changed_id;

  MetaWaylandEventHandler *input_handler;
  gulong focus_window_id;
  gboolean updating_focus;

  gboolean window_group_was_visible;
  gboolean top_group_was_visible;
};

/* One lock per compositor; see meta_session_lock_is_active(). */
static MetaSessionLock *active_instance;

gboolean
meta_session_lock_is_locked (MetaSessionLock *lock)
{
  return lock && lock->state != LOCK_STATE_UNLOCKED;
}

gboolean
meta_session_lock_is_active (void)
{
  return meta_session_lock_is_locked (active_instance);
}

static gboolean
all_views_painted (MetaSessionLock *lock)
{
  graphene_rect_t rect;
  GList *views, *l;
  gboolean all = TRUE;

  rect = GRAPHENE_RECT_INIT (0, 0,
                             clutter_actor_get_width (CLUTTER_ACTOR (lock->stage)),
                             clutter_actor_get_height (CLUTTER_ACTOR (lock->stage)));
  views = clutter_stage_get_views_for_rect (lock->stage, &rect);
  for (l = views; l; l = l->next)
    {
      if (!g_hash_table_contains (lock->painted_views, l->data))
        {
          all = FALSE;
          break;
        }
    }
  g_list_free (views);
  return all;
}

static void
send_locked (MetaSessionLock *lock)
{
  lock->state = LOCK_STATE_LOCKED;
  meta_session_lock_logind_set_locked (lock->logind, TRUE);
  if (lock->owner && !lock->owner->sent_locked)
    {
      lock->owner->sent_locked = TRUE;
      ext_session_lock_v1_send_locked (lock->owner->resource);
    }
  g_clear_signal_handler (&lock->after_paint_id, lock->stage);
}

static void
maybe_send_locked (MetaSessionLock *lock)
{
  if (lock->state == LOCK_STATE_LOCKING && all_views_painted (lock))
    send_locked (lock);
}

static void
on_after_paint (ClutterStage     *stage,
                ClutterStageView *view,
                ClutterFrame     *frame,
                MetaSessionLock  *lock)
{
  g_hash_table_add (lock->painted_views, view);
  maybe_send_locked (lock);
}

static void close_all_surfaces (MetaSessionLock *lock);
static int get_surface_monitor_index (LockSurface *surf);
static void arrange_surfaces (MetaSessionLock *lock);

static void
rebuild_blank_actors (MetaSessionLock *lock)
{
  int n_monitors = meta_display_get_n_monitors (lock->display);
  int i;

  clutter_actor_destroy_all_children (lock->blank_group);

  for (i = 0; i < n_monitors; i++)
    {
      MtkRectangle rect;
      ClutterActor *blank;

      meta_display_get_monitor_geometry (lock->display, i, &rect);
      blank = clutter_actor_new ();
      clutter_actor_set_background_color (blank, &COGL_COLOR_INIT (0, 0, 0, 255));
      clutter_actor_set_position (blank, rect.x, rect.y);
      clutter_actor_set_size (blank, rect.width, rect.height);
      clutter_actor_add_child (lock->blank_group, blank);
    }

  /* Stay above anything added to the stage since the last rebuild. */
  clutter_actor_set_child_above_sibling (CLUTTER_ACTOR (lock->stage),
                                         lock->group, NULL);
  g_hash_table_remove_all (lock->painted_views);
  clutter_actor_queue_redraw (CLUTTER_ACTOR (lock->stage));
}

static void
on_monitors_changed (MetaMonitorManager *manager,
                     MetaSessionLock    *lock)
{
  if (lock->state == LOCK_STATE_UNLOCKED)
    return;

  rebuild_blank_actors (lock);
  arrange_surfaces (lock);
}

/* ---- Input confinement ------------------------------------------------ */

static gboolean
is_lock_surface (MetaSessionLock   *lock,
                 MetaWaylandSurface *surface)
{
  MetaWaylandSurface *toplevel;
  GList *l;

  if (!surface)
    return FALSE;

  toplevel = meta_wayland_plugin_surface_get_toplevel (surface);
  for (l = lock->surfaces; l; l = l->next)
    {
      LockSurface *surf = l->data;

      if (!surf->closed && surf->role &&
          meta_wayland_external_shell_role_get_surface (surf->role) == toplevel)
        return TRUE;
    }

  return FALSE;
}

/* Pointer, touch, tablet and keyboard focus may only ever be a lock surface
 * (or one of its subsurfaces). Clipboard and DnD offers follow the keyboard
 * focus, so they are confined with it. */
static MetaWaylandSurface *
lock_get_focus_surface (MetaWaylandEventHandler *handler,
                        ClutterFocus            *focus,
                        gpointer                 user_data)
{
  MetaWaylandSurface *surface;

  surface = meta_wayland_event_handler_chain_up_get_focus_surface (handler,
                                                                   focus);
  if (!active_instance || !is_lock_surface (active_instance, surface))
    return NULL;

  return surface;
}

static void
lock_focus (MetaWaylandEventHandler *handler,
            ClutterFocus            *focus,
            MetaWaylandSurface      *surface,
            gpointer                 user_data)
{
  meta_wayland_event_handler_chain_up_focus (handler, focus, surface);
}

/* Everything else propagates to the default handler, which delivers it to
 * the (confined) focus surface, or drops it if there is none. */
static const MetaWaylandEventInterface lock_event_interface = {
  .get_focus_surface = lock_get_focus_surface,
  .focus = lock_focus,
};

/* Keep the keyboard focus on a lock window, preferring the monitor the
 * pointer is on. */
static void
update_keyboard_focus (MetaSessionLock *lock)
{
  LockSurface *best = NULL;
  int current = meta_display_get_current_monitor (lock->display);
  GList *l;

  if (lock->state == LOCK_STATE_UNLOCKED || lock->updating_focus)
    return;

  for (l = lock->surfaces; l; l = l->next)
    {
      LockSurface *surf = l->data;

      if (surf->closed || !surf->mapped || !surf->window)
        continue;
      if (meta_window_has_focus (surf->window))
        return;
      if (!best || get_surface_monitor_index (surf) == current)
        best = surf;
    }

  if (!best)
    return;

  lock->updating_focus = TRUE;
  meta_window_focus (best->window,
                     meta_display_get_current_time_roundtrip (lock->display));
  lock->updating_focus = FALSE;
}

static void
on_focus_window_changed (MetaDisplay     *display,
                         GParamSpec      *pspec,
                         MetaSessionLock *lock)
{
  /* Nobody else may take the focus while locked. */
  update_keyboard_focus (lock);
}

static void
attach_input_confinement (MetaSessionLock *lock)
{
  MetaWaylandInput *input = meta_wayland_seat_get_input (lock->compositor->seat);

  lock->input_handler =
    meta_wayland_input_attach_event_handler (input, &lock_event_interface,
                                             TRUE, lock);
  lock->focus_window_id =
    g_signal_connect (lock->display, "notify::focus-window",
                      G_CALLBACK (on_focus_window_changed), lock);
}

static void
detach_input_confinement (MetaSessionLock *lock)
{
  g_clear_signal_handler (&lock->focus_window_id, lock->display);

  if (lock->input_handler)
    {
      MetaWaylandInput *input =
        meta_wayland_seat_get_input (lock->compositor->seat);

      meta_wayland_input_detach_event_handler (input, lock->input_handler);
      lock->input_handler = NULL;
    }
}

static void
show_lock_group (MetaSessionLock *lock)
{
  MetaCompositor *compositor = meta_display_get_compositor (lock->display);
  ClutterActor *window_group = meta_compositor_get_window_group (compositor);
  ClutterActor *top_group = meta_compositor_get_top_window_group (compositor);

  lock->group = clutter_actor_new ();
  lock->blank_group = clutter_actor_new ();
  lock->surface_group = clutter_actor_new ();
  clutter_actor_add_child (lock->group, lock->blank_group);
  clutter_actor_add_child (lock->group, lock->surface_group);
  clutter_actor_add_child (CLUTTER_ACTOR (lock->stage), lock->group);

  /* Do not composite or scan out anything beneath the lock. */
  lock->window_group_was_visible = clutter_actor_is_visible (window_group);
  lock->top_group_was_visible = clutter_actor_is_visible (top_group);
  clutter_actor_hide (window_group);
  clutter_actor_hide (top_group);

  /* Per-window casts read window actors directly; blank them. */
  meta_compositor_set_capture_restricted (compositor, TRUE);

  lock->painted_views = g_hash_table_new (NULL, NULL);
  lock->monitors_changed_id =
    g_signal_connect (lock->monitor_manager, "monitors-changed",
                      G_CALLBACK (on_monitors_changed), lock);
  rebuild_blank_actors (lock);
  attach_input_confinement (lock);
}

static void
hide_lock_group (MetaSessionLock *lock)
{
  MetaCompositor *compositor = meta_display_get_compositor (lock->display);

  g_clear_signal_handler (&lock->monitors_changed_id, lock->monitor_manager);
  g_clear_signal_handler (&lock->after_paint_id, lock->stage);
  detach_input_confinement (lock);
  meta_compositor_set_capture_restricted (compositor, FALSE);
  meta_session_lock_logind_set_locked (lock->logind, FALSE);

  if (lock->window_group_was_visible)
    clutter_actor_show (meta_compositor_get_window_group (compositor));
  if (lock->top_group_was_visible)
    clutter_actor_show (meta_compositor_get_top_window_group (compositor));

  /* Lock windows live in the group; they must go before it does. */
  close_all_surfaces (lock);
  lock->blank_group = NULL;
  lock->surface_group = NULL;
  g_clear_pointer (&lock->group, clutter_actor_destroy);
  g_clear_pointer (&lock->painted_views, g_hash_table_destroy);
}

static void
start_locking (MetaSessionLock *lock)
{
  lock->state = LOCK_STATE_LOCKING;
  show_lock_group (lock);
  lock->after_paint_id =
    g_signal_connect (lock->stage, "after-paint",
                      G_CALLBACK (on_after_paint), lock);
}

static void
lock_object_deny (LockObject *obj)
{
  obj->finished = TRUE;
  ext_session_lock_v1_send_finished (obj->resource);
}

static void
lock_object_resource_destroyed (struct wl_resource *resource)
{
  LockObject *obj = wl_resource_get_user_data (resource);
  MetaSessionLock *lock = obj->lock;

  if (lock)
    {
      GList *l;

      for (l = lock->surfaces; l; l = l->next)
        {
          LockSurface *surf = l->data;

          if (surf->obj == obj)
            surf->obj = NULL;
        }

      lock->objects = g_list_remove (lock->objects, obj);

      if (lock->owner == obj)
        {
          lock->owner = NULL;

          /* Client died or destroyed before locked: abandon the attempt.
           * After locked: stay locked and blank (orphan), wait for a new
           * lock(). */
          if (lock->state == LOCK_STATE_LOCKING)
            {
              hide_lock_group (lock);
              lock->state = LOCK_STATE_UNLOCKED;
            }
        }
    }

  g_free (obj);
}

static void
session_lock_destroy_request (struct wl_client   *client,
                              struct wl_resource *resource)
{
  LockObject *obj = wl_resource_get_user_data (resource);

  if (obj->sent_locked)
    {
      wl_resource_post_error (resource,
                              EXT_SESSION_LOCK_V1_ERROR_INVALID_DESTROY,
                              "destroy after locked, use unlock_and_destroy");
      return;
    }

  wl_resource_destroy (resource);
}

/* ---- Lock surfaces ---------------------------------------------------- */

static MetaMonitor *
find_monitor (MetaSessionLock *lock,
              const char      *connector)
{
  GList *l;

  if (!connector)
    return NULL;

  for (l = meta_monitor_manager_get_monitors (lock->monitor_manager);
       l; l = l->next)
    {
      if (g_strcmp0 (meta_monitor_get_connector (l->data), connector) == 0)
        return l->data;
    }

  return NULL;
}

/* Index of the logical monitor the surface covers, or -1 if it is gone. */
static int
get_surface_monitor_index (LockSurface *surf)
{
  MetaMonitor *monitor = find_monitor (surf->lock, surf->connector);
  MetaLogicalMonitor *logical_monitor;
  int number;

  if (!monitor)
    return -1;

  logical_monitor = meta_monitor_get_logical_monitor (monitor);
  if (!logical_monitor)
    return -1;

  number = meta_logical_monitor_get_number (logical_monitor);
  if (number < 0 || number >= meta_display_get_n_monitors (surf->lock->display))
    return -1;

  return number;
}

static void
send_configure_with_serial (LockSurface *surf,
                            uint32_t     serial,
                            int          width,
                            int          height)
{
  ConfigureRecord *record;

  if (!surf->resource || surf->closed)
    return;

  record = g_new0 (ConfigureRecord, 1);
  record->serial = serial;
  record->width = width;
  record->height = height;
  g_queue_push_tail (&surf->configures, record);

  surf->configure_sent = TRUE;
  surf->last_width = width;
  surf->last_height = height;
  ext_session_lock_surface_v1_send_configure (surf->resource,
                                              serial, width, height);
}

static void
close_surface (LockSurface *surf)
{
  if (surf->closed)
    return;

  surf->closed = TRUE;
  surf->mapped = FALSE;

  if (surf->role && surf->window)
    {
      surf->window = NULL;
      meta_wayland_external_shell_role_destroy_window (surf->role);
    }
}

static void
close_all_surfaces (MetaSessionLock *lock)
{
  GList *l;

  for (l = lock->surfaces; l; l = l->next)
    close_surface (l->data);
}

/* Keep the window above the blank group; the stack code lowers actors
 * within their current parent, so it needs a group of its own. */
static void
ensure_actor_parent (LockSurface *surf)
{
  MetaWindowActor *window_actor;
  ClutterActor *actor;

  if (!surf->window || !surf->lock->surface_group)
    return;

  window_actor = meta_window_actor_from_window (surf->window);
  if (!window_actor)
    return;

  actor = CLUTTER_ACTOR (window_actor);
  if (clutter_actor_get_parent (actor) == surf->lock->surface_group)
    return;

  g_object_ref (actor);
  clutter_actor_remove_child (clutter_actor_get_parent (actor), actor);
  clutter_actor_add_child (surf->lock->surface_group, actor);
  g_object_unref (actor);
}

static void
arrange_surface (LockSurface *surf)
{
  MtkRectangle rect;
  int index;

  if (surf->closed || !surf->lock)
    return;

  index = get_surface_monitor_index (surf);
  if (index < 0)
    {
      /* The output is gone: the surface is inert, the blank stays. */
      close_surface (surf);
      return;
    }

  meta_display_get_monitor_geometry (surf->lock->display, index, &rect);

  if (surf->window)
    {
      meta_window_set_type (surf->window, META_WINDOW_DOCK);
      meta_window_set_stack_layer_override (surf->window, TRUE,
                                            LOCK_STACK_LAYER);
      meta_window_set_shell_focus_policy (surf->window, surf->mapped, TRUE);
    }

  if (surf->mapped && surf->acked && surf->window)
    {
      /* The window machinery sends the configure (see role_configure). */
      meta_window_move_resize_frame (surf->window, FALSE,
                                     rect.x, rect.y, rect.width, rect.height);
    }
  else if (!surf->configure_sent ||
           rect.width != surf->last_width || rect.height != surf->last_height)
    {
      send_configure_with_serial (surf,
                                  wl_display_next_serial (
                                    meta_wayland_compositor_get_wayland_display (surf->lock->compositor)),
                                  rect.width, rect.height);
    }
}

static void
arrange_surfaces (MetaSessionLock *lock)
{
  GList *l, *copy = g_list_copy (lock->surfaces);

  for (l = copy; l; l = l->next)
    {
      if (g_list_find (lock->surfaces, l->data))
        arrange_surface (l->data);
    }
  g_list_free (copy);
}

static void
surface_post_error (LockSurface *surf,
                    uint32_t     code,
                    const char  *msg)
{
  if (surf->resource)
    wl_resource_post_error (surf->resource, code, "%s", msg);
}

static void
role_commit (MetaWaylandExternalShellRole *role,
             MetaWaylandSurfaceState      *pending)
{
  LockSurface *surf = meta_wayland_external_shell_role_get_user_data (role);
  MetaWaylandSurface *surface = meta_wayland_external_shell_role_get_surface (role);

  if (!surf->resource || surf->closed)
    return;

  if (!surf->acked)
    {
      if (surface_state_has_new_buffer (pending))
        surface_post_error (surf,
                            EXT_SESSION_LOCK_SURFACE_V1_ERROR_COMMIT_BEFORE_FIRST_ACK,
                            "buffer committed before the first ack_configure");
      return;
    }

  if (pending->newly_attached && !pending->buffer)
    {
      surface_post_error (surf, EXT_SESSION_LOCK_SURFACE_V1_ERROR_NULL_BUFFER,
                          "null buffer committed");
      return;
    }

  if (!surface_has_buffer (surface))
    {
      surface_post_error (surf, EXT_SESSION_LOCK_SURFACE_V1_ERROR_NULL_BUFFER,
                          "commit without a buffer after the first ack");
      return;
    }

  if (meta_wayland_surface_get_width (surface) != surf->acked_width ||
      meta_wayland_surface_get_height (surface) != surf->acked_height)
    {
      surface_post_error (surf,
                          EXT_SESSION_LOCK_SURFACE_V1_ERROR_DIMENSIONS_MISMATCH,
                          "buffer size does not match the acked configure");
      return;
    }
}

static void
role_map (MetaWaylandExternalShellRole *role)
{
  LockSurface *surf = meta_wayland_external_shell_role_get_user_data (role);

  surf->mapped = TRUE;
  ensure_actor_parent (surf);
  arrange_surface (surf);
  update_keyboard_focus (surf->lock);
}

static void
role_unmap (MetaWaylandExternalShellRole *role)
{
  LockSurface *surf = meta_wayland_external_shell_role_get_user_data (role);

  surf->mapped = FALSE;
}

static void
role_configure (MetaWaylandExternalShellRole    *role,
                MetaWaylandWindowConfiguration *configuration)
{
  LockSurface *surf = meta_wayland_external_shell_role_get_user_data (role);

  if (!configuration->has_size || !surf->resource || surf->closed)
    return;

  send_configure_with_serial (surf, configuration->serial,
                              configuration->width / configuration->scale,
                              configuration->height / configuration->scale);
}

static void
role_managed (MetaWaylandExternalShellRole *role,
              MetaWindow                   *window)
{
  LockSurface *surf = meta_wayland_external_shell_role_get_user_data (role);

  surf->window = window;
}

static void
role_ping (MetaWaylandExternalShellRole *role,
           uint32_t                      serial)
{
  LockSurface *surf = meta_wayland_external_shell_role_get_user_data (role);
  struct wl_client *client = NULL;

  /* No ping request in the protocol; use the client's xdg_wm_base like
   * layer-shell does, or answer for it. */
  if (surf->resource)
    client = wl_resource_get_client (surf->resource);

  if (!client || !meta_wayland_plugin_ping_client (client, serial))
    meta_wayland_external_shell_role_pong (role, serial);
}

static const MetaWaylandExternalShellRoleVTable role_vtable = {
  .commit = role_commit,
  .map = role_map,
  .unmap = role_unmap,
  .configure = role_configure,
  .managed = role_managed,
  .ping = role_ping,
  /* No close: the user cannot close a lock surface. */
};

static void
surface_ack_configure (struct wl_client   *client,
                       struct wl_resource *resource,
                       uint32_t            serial)
{
  LockSurface *surf = wl_resource_get_user_data (resource);
  ConfigureRecord *record = NULL;
  GList *l;

  if (!surf)
    return;

  for (l = surf->configures.head; l; l = l->next)
    {
      if (((ConfigureRecord *) l->data)->serial == serial)
        {
          record = l->data;
          break;
        }
    }

  if (!record)
    {
      wl_resource_post_error (resource,
                              EXT_SESSION_LOCK_SURFACE_V1_ERROR_INVALID_SERIAL,
                              "unknown configure serial %u", serial);
      return;
    }

  surf->acked = TRUE;
  surf->acked_width = record->width;
  surf->acked_height = record->height;

  /* Drop this record and everything older. */
  while (!g_queue_is_empty (&surf->configures))
    {
      ConfigureRecord *head = g_queue_pop_head (&surf->configures);
      gboolean done = head == record;

      g_free (head);
      if (done)
        break;
    }

  meta_wayland_external_shell_role_ack_configure (surf->role, serial);
}

static void
surface_destroy_request (struct wl_client   *client,
                         struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct ext_session_lock_surface_v1_interface surface_interface = {
  surface_destroy_request,
  surface_ack_configure,
};

static void
surface_resource_destroyed (struct wl_resource *resource)
{
  LockSurface *surf = wl_resource_get_user_data (resource);

  if (!surf)
    return;

  surf->resource = NULL;
  if (surf->lock)
    surf->lock->surfaces = g_list_remove (surf->lock->surfaces, surf);
  close_surface (surf);
}

/* Called when the wl_surface (and so the role) goes away. */
static void
lock_surface_free (LockSurface *surf)
{
  ConfigureRecord *record;

  if (surf->resource)
    wl_resource_set_user_data (surf->resource, NULL);
  if (surf->lock)
    surf->lock->surfaces = g_list_remove (surf->lock->surfaces, surf);

  while ((record = g_queue_pop_head (&surf->configures)))
    g_free (record);
  g_free (surf->connector);
  g_free (surf);
}

static void
session_lock_get_lock_surface (struct wl_client   *client,
                               struct wl_resource *resource,
                               uint32_t            id,
                               struct wl_resource *surface_resource,
                               struct wl_resource *output_resource)
{
  LockObject *obj = wl_resource_get_user_data (resource);
  MetaSessionLock *lock = obj->lock;
  MetaWaylandSurface *surface = wl_resource_get_user_data (surface_resource);
  MetaWaylandOutput *wayland_output;
  MetaMonitor *monitor = NULL;
  LockSurface *surf;
  GList *l;

  if (surface->role)
    {
      wl_resource_post_error (resource, EXT_SESSION_LOCK_V1_ERROR_ROLE,
                              "wl_surface@%d already has a role assigned",
                              wl_resource_get_id (surface_resource));
      return;
    }

  if (surface_has_ever_committed (surface) ||
      surface_has_pending_buffer_attached (surface))
    {
      wl_resource_post_error (resource,
                              EXT_SESSION_LOCK_V1_ERROR_ALREADY_CONSTRUCTED,
                              "wl_surface@%d was already committed or "
                              "has a buffer attached",
                              wl_resource_get_id (surface_resource));
      return;
    }

  wayland_output = meta_wayland_output_from_resource (output_resource);
  if (wayland_output)
    monitor = meta_wayland_output_get_monitor (wayland_output);

  if (lock && monitor)
    {
      for (l = lock->surfaces; l; l = l->next)
        {
          LockSurface *other = l->data;

          if (other->obj == obj &&
              g_strcmp0 (other->connector, meta_monitor_get_connector (monitor)) == 0)
            {
              wl_resource_post_error (resource,
                                      EXT_SESSION_LOCK_V1_ERROR_DUPLICATE_OUTPUT,
                                      "output already has a lock surface");
              return;
            }
        }
    }

  surf = g_new0 (LockSurface, 1);
  g_queue_init (&surf->configures);

  /* A denied, replaced or abandoned lock, or a dead output: the surface
   * is created inert, with no window; nothing is ever shown for it. */
  if (!lock || lock->owner != obj || !monitor)
    {
      surf->closed = TRUE;
      surf->resource = wl_resource_create (client,
                                           &ext_session_lock_surface_v1_interface,
                                           wl_resource_get_version (resource), id);
      if (surf->resource)
        wl_resource_set_implementation (surf->resource, &surface_interface,
                                        NULL, NULL);
      lock_surface_free (surf);
      return;
    }

  surf->lock = lock;
  surf->obj = obj;
  surf->connector = g_strdup (meta_monitor_get_connector (monitor));

  surf->role = meta_wayland_external_shell_role_assign (surface, &role_vtable,
                                                        surf,
                                                        (GDestroyNotify) lock_surface_free);
  if (!surf->role)
    {
      wl_resource_post_error (resource, EXT_SESSION_LOCK_V1_ERROR_ROLE,
                              "wl_surface@%d already has another role",
                              wl_resource_get_id (surface_resource));
      lock_surface_free (surf);
      return;
    }

  surf->resource = wl_resource_create (client,
                                       &ext_session_lock_surface_v1_interface,
                                       wl_resource_get_version (resource), id);
  wl_resource_set_implementation (surf->resource, &surface_interface, surf,
                                  surface_resource_destroyed);

  lock->surfaces = g_list_prepend (lock->surfaces, surf);

  surf->window = meta_wayland_external_shell_role_create_window (surf->role);
  ensure_actor_parent (surf);

  /* Initial configure: the full output size. */
  arrange_surface (surf);
}

static void
session_lock_unlock_and_destroy (struct wl_client   *client,
                                 struct wl_resource *resource)
{
  LockObject *obj = wl_resource_get_user_data (resource);
  MetaSessionLock *lock = obj->lock;

  if (!obj->sent_locked)
    {
      wl_resource_post_error (resource,
                              EXT_SESSION_LOCK_V1_ERROR_INVALID_UNLOCK,
                              "unlock_and_destroy before locked was sent");
      return;
    }

  /* Only the current owner can unlock (a replaced lock has been finished
   * and never had locked sent). */
  if (lock && lock->owner == obj)
    {
      lock->owner = NULL;
      hide_lock_group (lock);
      lock->state = LOCK_STATE_UNLOCKED;
    }

  wl_resource_destroy (resource);
}

static const struct ext_session_lock_v1_interface session_lock_interface = {
  session_lock_destroy_request,
  session_lock_get_lock_surface,
  session_lock_unlock_and_destroy,
};

static void
manager_lock (struct wl_client   *client,
              struct wl_resource *manager_resource,
              uint32_t            id)
{
  MetaSessionLock *lock = wl_resource_get_user_data (manager_resource);
  struct wl_resource *resource;
  LockObject *obj;

  resource = wl_resource_create (client, &ext_session_lock_v1_interface,
                                 wl_resource_get_version (manager_resource),
                                 id);
  if (!resource)
    {
      wl_client_post_no_memory (client);
      return;
    }

  obj = g_new0 (LockObject, 1);
  obj->lock = lock;
  obj->resource = resource;
  lock->objects = g_list_prepend (lock->objects, obj);
  wl_resource_set_implementation (resource, &session_lock_interface,
                                  obj, lock_object_resource_destroyed);

  if (lock->owner)
    {
      /* Locking, or locked with a live client. */
      lock_object_deny (obj);
      return;
    }

  lock->owner = obj;

  if (lock->state == LOCK_STATE_UNLOCKED)
    {
      start_locking (lock);
      /* Nothing to paint to wait for (e.g. no views): lock right away. */
      maybe_send_locked (lock);
    }
  else
    {
      /* Orphan lock: already blank, the new client takes over. */
      send_locked (lock);
    }
}

static void
manager_destroy (struct wl_client   *client,
                 struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct ext_session_lock_manager_v1_interface manager_interface = {
  manager_destroy,
  manager_lock,
};

static void
bind_manager (struct wl_client *client,
              void             *data,
              uint32_t          version,
              uint32_t          id)
{
  struct wl_resource *resource;

  resource = wl_resource_create (client,
                                 &ext_session_lock_manager_v1_interface,
                                 version, id);
  if (!resource)
    {
      wl_client_post_no_memory (client);
      return;
    }

  wl_resource_set_implementation (resource, &manager_interface, data, NULL);
}

/*
 * Exposure policy, selected with the MUTTER_SESSION_LOCK environment variable:
 *  - unset or "on": every client sees ext_session_lock_manager_v1
 *  - "restricted": only clients granted the layer-shell capability
 *    (compositor-launched clients) see it
 *  - "off": the global is not advertised
 */
static SessionLockPolicy
get_policy (void)
{
  const char *value = g_getenv ("MUTTER_SESSION_LOCK");

  if (!value || g_str_equal (value, "on"))
    return SESSION_LOCK_POLICY_ON;
  if (g_str_equal (value, "restricted"))
    return SESSION_LOCK_POLICY_RESTRICTED;
  if (g_str_equal (value, "off"))
    return SESSION_LOCK_POLICY_OFF;

  g_warning ("Unknown MUTTER_SESSION_LOCK value '%s', "
             "expected on, off or restricted; using default (on)", value);
  return SESSION_LOCK_POLICY_ON;
}

static MetaWaylandAccess
session_lock_filter (const struct wl_client *wl_client,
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

MetaSessionLock *
meta_session_lock_new (MetaPlugin *plugin)
{
  MetaSessionLock *lock;
  MetaContext *context;
  SessionLockPolicy policy = get_policy ();

  if (policy == SESSION_LOCK_POLICY_OFF)
    return NULL;

  context = meta_display_get_context (meta_plugin_get_display (plugin));
  if (!meta_context_get_wayland_compositor (context))
    return NULL;

  lock = g_new0 (MetaSessionLock, 1);
  lock->plugin = plugin;
  lock->policy = policy;
  lock->compositor = meta_context_get_wayland_compositor (context);
  lock->display = meta_plugin_get_display (plugin);
  lock->monitor_manager =
    meta_backend_get_monitor_manager (meta_context_get_backend (context));
  lock->stage = CLUTTER_STAGE (meta_compositor_get_stage (
    meta_display_get_compositor (lock->display)));
  lock->global =
    wl_global_create (meta_wayland_compositor_get_wayland_display (lock->compositor),
                      &ext_session_lock_manager_v1_interface,
                      1, lock, bind_manager);
  if (!lock->global)
    {
      g_free (lock);
      return NULL;
    }

  if (policy == SESSION_LOCK_POLICY_RESTRICTED)
    meta_wayland_filter_manager_add_global (
      meta_wayland_compositor_get_filter_manager (lock->compositor),
      lock->global, session_lock_filter, lock);

  active_instance = lock;
  lock->logind = meta_session_lock_logind_new (lock, plugin);
  return lock;
}

void
meta_session_lock_free (MetaSessionLock *lock)
{
  GList *l;

  if (!lock)
    return;

  if (active_instance == lock)
    active_instance = NULL;

  /* Not unlocking: the locked hint is left as it is. */
  g_clear_pointer (&lock->logind, meta_session_lock_logind_free);

  /* Detach live objects; do not unlock a locked session on teardown, the
   * compositor is going away with the blank group still shown. */
  for (l = lock->objects; l; l = l->next)
    ((LockObject *) l->data)->lock = NULL;
  g_clear_pointer (&lock->objects, g_list_free);
  for (l = lock->surfaces; l; l = l->next)
    ((LockSurface *) l->data)->lock = NULL;
  g_clear_pointer (&lock->surfaces, g_list_free);
  g_clear_signal_handler (&lock->monitors_changed_id, lock->monitor_manager);
  g_clear_signal_handler (&lock->after_paint_id, lock->stage);
  g_clear_signal_handler (&lock->focus_window_id, lock->display);
  /* The input handler stays attached (it only uses active_instance, which
   * is now NULL and so confines everything); the seat owns its lifetime. */
  g_clear_pointer (&lock->painted_views, g_hash_table_destroy);

  if (lock->policy == SESSION_LOCK_POLICY_RESTRICTED && lock->global)
    meta_wayland_filter_manager_remove_global (
      meta_wayland_compositor_get_filter_manager (lock->compositor),
      lock->global);
  g_clear_pointer (&lock->global, wl_global_destroy);
  g_free (lock);
}
