/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */


#include "config.h"

#include "compositor/mutterland/ipc-wayland.h"

#include <wayland-server-core.h>

#include "backends/meta-monitor-private.h"
#include "meta/display.h"
#include "meta/meta-context.h"
#include "meta/meta-logical-monitor.h"
#include "meta/meta-monitor.h"
#include "meta/meta-wayland-compositor.h"
#include "wayland/meta-wayland-outputs.h"
#include "wayland/meta-wayland-private.h"

#include "ext-workspace-v1-server-protocol.h"

typedef struct _Manager Manager;

typedef struct
{
  char *output;
  guint index;
  gboolean active;
} WsModel;

struct _MetaIpcWorkspaces
{
  MetaIpc *ipc;
  MetaWaylandCompositor *compositor;
  guint listener_id;
  struct wl_global *global;
  GHashTable *model;     /* "output/index" -> WsModel */
  GPtrArray *managers;   /* Manager* */
  guint sync_id;         /* idle: one atomic update per batch of events */
};

/* A group or workspace resource of one manager. Outlives the manager. */
typedef struct
{
  Manager *manager;      /* NULL once detached */
  struct wl_resource *resource;
  char *key;             /* workspace "output/index", or group output */
  gboolean is_group;
  char *output;
  guint index;
  guint32 state;         /* last state sent (workspace) */
  GHashTable *entered;   /* group: wl_output resource -> EnteredOutput */
} Child;

typedef struct
{
  Child *group;
  struct wl_resource *output;
  struct wl_listener destroy;
} EnteredOutput;

struct _Manager
{
  MetaIpcWorkspaces *owner;
  struct wl_resource *resource;
  GHashTable *groups;      /* output -> Child */
  GHashTable *workspaces;  /* key -> Child */
  GPtrArray *pending;      /* Child*, activate requests until commit */
  gboolean stopped;
};

static char *
ws_key (const char *output,
        guint       index)
{
  return g_strdup_printf ("%s/%u", output, index);
}

/* --- outputs ------------------------------------------------------------ */

static void
entered_free (EnteredOutput *e)
{
  wl_list_remove (&e->destroy.link);
  g_free (e);
}

static void
entered_destroyed (struct wl_listener *listener,
                   void               *data)
{
  EnteredOutput *e = wl_container_of (listener, e, destroy);

  /* Removing frees e (and unlinks the listener, which is being run). */
  wl_list_remove (&e->destroy.link);
  wl_list_init (&e->destroy.link);
  g_hash_table_remove (e->group->entered, e->output);
}

static gboolean
output_matches (MetaWaylandOutput *wayland_output,
                const char        *group_output)
{
  MetaMonitor *monitor = meta_wayland_output_get_monitor (wayland_output);
  MetaLogicalMonitor *logical;
  g_autofree char *id = NULL;

  if (!group_output[0])
    return TRUE;
  if (!monitor)
    return FALSE;
  logical = meta_monitor_get_logical_monitor (monitor);
  if (!logical)
    return FALSE;
  id = g_strdup_printf ("%d", meta_logical_monitor_get_number (logical) + 1);
  return g_str_equal (id, group_output);
}

static void
sync_group_outputs (Manager *m,
                    Child   *group)
{
  MetaWaylandCompositor *compositor = m->owner->compositor;
  struct wl_client *client = wl_resource_get_client (m->resource);
  g_autoptr (GHashTable) wanted = g_hash_table_new (NULL, NULL);
  GHashTableIter iter;
  gpointer key, value;
  GList *stale = NULL, *l;

  g_hash_table_iter_init (&iter, compositor->outputs);
  while (g_hash_table_iter_next (&iter, &key, &value))
    {
      MetaWaylandOutput *wo = value;
      const GList *r;

      if (!output_matches (wo, group->output))
        continue;
      for (r = meta_wayland_output_get_resources (wo); r; r = r->next)
        if (wl_resource_get_client (r->data) == client)
          g_hash_table_add (wanted, r->data);
    }

  g_hash_table_iter_init (&iter, group->entered);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    if (!g_hash_table_contains (wanted, key))
      stale = g_list_prepend (stale, key);
  for (l = stale; l; l = l->next)
    {
      ext_workspace_group_handle_v1_send_output_leave (group->resource, l->data);
      g_hash_table_remove (group->entered, l->data);
    }
  g_list_free (stale);

  g_hash_table_iter_init (&iter, wanted);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    {
      EnteredOutput *e;

      if (g_hash_table_contains (group->entered, key))
        continue;
      e = g_new0 (EnteredOutput, 1);
      e->group = group;
      e->output = key;
      e->destroy.notify = entered_destroyed;
      wl_resource_add_destroy_listener (key, &e->destroy);
      g_hash_table_insert (group->entered, key, e);
      ext_workspace_group_handle_v1_send_output_enter (group->resource, key);
    }
}

/* --- child resources ---------------------------------------------------- */

static void
child_resource_destroyed (struct wl_resource *resource)
{
  Child *c = wl_resource_get_user_data (resource);

  if (c->manager)
    {
      g_ptr_array_remove (c->manager->pending, c);
      g_hash_table_steal (c->is_group ? c->manager->groups : c->manager->workspaces,
                          c->key);
    }
  g_clear_pointer (&c->entered, g_hash_table_destroy);
  g_free (c->key);
  g_free (c->output);
  g_free (c);
}

static void
child_destroy_request (struct wl_client   *client,
                       struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static void
group_create_workspace (struct wl_client   *client,
                        struct wl_resource *resource,
                        const char         *name)
{
  /* Workspaces are fixed by the layout config. */
}

static const struct ext_workspace_group_handle_v1_interface group_interface = {
  group_create_workspace,
  child_destroy_request,
};

static void
ws_activate (struct wl_client   *client,
             struct wl_resource *resource)
{
  Child *c = wl_resource_get_user_data (resource);

  if (c->manager && !g_ptr_array_find (c->manager->pending, c, NULL))
    g_ptr_array_add (c->manager->pending, c);
}

static void
ws_ignored (struct wl_client   *client,
            struct wl_resource *resource)
{
}

static void
ws_assign (struct wl_client   *client,
           struct wl_resource *resource,
           struct wl_resource *group)
{
}

static const struct ext_workspace_handle_v1_interface ws_interface = {
  child_destroy_request,
  ws_activate,
  ws_ignored,   /* deactivate */
  ws_assign,
  ws_ignored,   /* remove */
};

static Child *
child_new (Manager *m,
           gboolean is_group,
           const char *output,
           guint index,
           const char *key)
{
  Child *c = g_new0 (Child, 1);
  struct wl_client *client = wl_resource_get_client (m->resource);

  c->resource = wl_resource_create (client,
                                    is_group ? &ext_workspace_group_handle_v1_interface
                                             : &ext_workspace_handle_v1_interface,
                                    wl_resource_get_version (m->resource), 0);
  if (!c->resource)
    {
      g_free (c);
      wl_client_post_no_memory (client);
      return NULL;
    }

  c->manager = m;
  c->is_group = is_group;
  c->output = g_strdup (output);
  c->index = index;
  c->key = g_strdup (key);
  if (is_group)
    c->entered = g_hash_table_new_full (NULL, NULL, NULL, (GDestroyNotify) entered_free);
  wl_resource_set_implementation (c->resource, is_group ? (gpointer) &group_interface
                                                        : (gpointer) &ws_interface,
                                  c, child_resource_destroyed);
  g_hash_table_insert (is_group ? m->groups : m->workspaces, c->key, c);
  return c;
}

static void
child_detach (Manager *m,
              Child   *c)
{
  g_ptr_array_remove (m->pending, c);
  g_hash_table_steal (c->is_group ? m->groups : m->workspaces, c->key);
  c->manager = NULL;
}

/* --- sync a manager with the model -------------------------------------- */

static void
send_ws_state (Child *c,
               gboolean active)
{
  c->state = active ? EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE : 0;
  ext_workspace_handle_v1_send_state (c->resource, c->state);
}

static void
sync_manager (Manager *m)
{
  MetaIpcWorkspaces *self = m->owner;
  GHashTableIter iter;
  gpointer key, value;
  g_autoptr (GHashTable) wanted_groups = g_hash_table_new (g_str_hash, g_str_equal);
  GList *gone = NULL, *l;

  if (m->stopped)
    return;

  g_hash_table_iter_init (&iter, self->model);
  while (g_hash_table_iter_next (&iter, &key, &value))
    g_hash_table_add (wanted_groups, ((WsModel *) value)->output);

  /* Groups first, so workspaces can enter them. */
  g_hash_table_iter_init (&iter, wanted_groups);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    {
      Child *g = g_hash_table_lookup (m->groups, key);

      if (!g)
        {
          g = child_new (m, TRUE, key, 0, key);
          if (!g)
            continue;
          ext_workspace_manager_v1_send_workspace_group (m->resource, g->resource);
          ext_workspace_group_handle_v1_send_capabilities (g->resource, 0);
        }
      sync_group_outputs (m, g);
    }

  g_hash_table_iter_init (&iter, self->model);
  while (g_hash_table_iter_next (&iter, &key, &value))
    {
      WsModel *w = value;
      Child *c = g_hash_table_lookup (m->workspaces, key);
      Child *g = g_hash_table_lookup (m->groups, w->output);
      g_autofree char *name = g_strdup_printf ("%u", w->index);
      struct wl_array coords;
      uint32_t *coord;

      if (!c)
        {
          c = child_new (m, FALSE, w->output, w->index, key);
          if (!c)
            continue;
          ext_workspace_manager_v1_send_workspace (m->resource, c->resource);
          ext_workspace_handle_v1_send_id (c->resource, key);
          ext_workspace_handle_v1_send_name (c->resource, name);
          wl_array_init (&coords);
          coord = wl_array_add (&coords, sizeof *coord);
          *coord = w->index - 1;
          ext_workspace_handle_v1_send_coordinates (c->resource, &coords);
          wl_array_release (&coords);
          ext_workspace_handle_v1_send_capabilities (c->resource,
                                                     EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_ACTIVATE);
          send_ws_state (c, w->active);
          if (g)
            ext_workspace_group_handle_v1_send_workspace_enter (g->resource, c->resource);
        }
      else if ((c->state != 0) != w->active)
        send_ws_state (c, w->active);
    }

  /* Removed workspaces, then groups. */
  g_hash_table_iter_init (&iter, m->workspaces);
  while (g_hash_table_iter_next (&iter, &key, &value))
    if (!g_hash_table_contains (self->model, key))
      gone = g_list_prepend (gone, value);
  for (l = gone; l; l = l->next)
    {
      Child *c = l->data;
      Child *g = g_hash_table_lookup (m->groups, c->output);

      if (g)
        ext_workspace_group_handle_v1_send_workspace_leave (g->resource, c->resource);
      ext_workspace_handle_v1_send_removed (c->resource);
      child_detach (m, c);
    }
  g_list_free (gone);
  gone = NULL;

  g_hash_table_iter_init (&iter, m->groups);
  while (g_hash_table_iter_next (&iter, &key, &value))
    if (!g_hash_table_contains (wanted_groups, key))
      gone = g_list_prepend (gone, value);
  for (l = gone; l; l = l->next)
    {
      Child *g = l->data;

      ext_workspace_group_handle_v1_send_removed (g->resource);
      child_detach (m, g);
    }
  g_list_free (gone);

  ext_workspace_manager_v1_send_done (m->resource);
}

static gboolean
sync_idle (gpointer data)
{
  MetaIpcWorkspaces *self = data;
  guint i;

  self->sync_id = 0;
  for (i = 0; i < self->managers->len; i++)
    sync_manager (g_ptr_array_index (self->managers, i));
  return G_SOURCE_REMOVE;
}

/* A workspace switch is two events (old off, new on); clients render on
 * `done`, so batch them into one. */
static void
sync_all (MetaIpcWorkspaces *self)
{
  if (!self->sync_id)
    self->sync_id = g_idle_add (sync_idle, self);
}

/* --- manager resource --------------------------------------------------- */

static void
manager_commit (struct wl_client   *client,
                struct wl_resource *resource)
{
  Manager *m = wl_resource_get_user_data (resource);
  g_autoptr (GPtrArray) pending = NULL;
  guint i;

  if (!m)
    return;

  pending = g_ptr_array_new ();
  for (i = 0; i < m->pending->len; i++)
    g_ptr_array_add (pending, g_ptr_array_index (m->pending, i));
  g_ptr_array_set_size (m->pending, 0);

  /* Failures (workspace vanished, layout off) are not protocol errors; the
   * next state update shows what really happened. */
  for (i = 0; i < pending->len; i++)
    {
      Child *c = g_ptr_array_index (pending, i);

      g_autoptr (GVariant) args =
        g_variant_ref_sink (g_variant_new ("(su)", c->output, c->index));
      g_autoptr (GVariant) result =
        meta_ipc_call (m->owner->ipc, "SwitchWorkspace", args, NULL);

      if (result)
        g_variant_ref_sink (result);
    }
}

static void manager_free (Manager *m);

static void
manager_stop (struct wl_client   *client,
              struct wl_resource *resource)
{
  Manager *m = wl_resource_get_user_data (resource);

  if (m)
    {
      g_ptr_array_remove (m->owner->managers, m);
      wl_resource_set_user_data (resource, NULL);
      manager_free (m);
    }
  ext_workspace_manager_v1_send_finished (resource);
  /* `finished` is a destructor event: the server destroys the object. */
  wl_resource_destroy (resource);
}

static const struct ext_workspace_manager_v1_interface manager_interface = {
  manager_commit,
  manager_stop,
};

static void
manager_free (Manager *m)
{
  GHashTableIter iter;
  gpointer value;

  g_hash_table_iter_init (&iter, m->groups);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    ((Child *) value)->manager = NULL;
  g_hash_table_iter_init (&iter, m->workspaces);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    ((Child *) value)->manager = NULL;
  /* The tables do not own the children; resources free them. */
  g_hash_table_unref (m->groups);
  g_hash_table_unref (m->workspaces);
  g_ptr_array_unref (m->pending);
  g_free (m);
}

static void
manager_resource_destroyed (struct wl_resource *resource)
{
  Manager *m = wl_resource_get_user_data (resource);

  if (!m)
    return;
  g_ptr_array_remove (m->owner->managers, m);
  manager_free (m);
}

static void
bind_manager (struct wl_client *client,
              void             *data,
              uint32_t          version,
              uint32_t          id)
{
  MetaIpcWorkspaces *self = data;
  Manager *m = g_new0 (Manager, 1);

  m->owner = self;
  m->groups = g_hash_table_new (g_str_hash, g_str_equal);
  m->workspaces = g_hash_table_new (g_str_hash, g_str_equal);
  m->pending = g_ptr_array_new ();
  m->resource = wl_resource_create (client, &ext_workspace_manager_v1_interface,
                                    version, id);
  if (!m->resource)
    {
      manager_free (m);
      wl_client_post_no_memory (client);
      return;
    }

  wl_resource_set_implementation (m->resource, &manager_interface, m,
                                  manager_resource_destroyed);
  g_ptr_array_add (self->managers, m);
  sync_manager (m);
}

/* --- model -------------------------------------------------------------- */

static void
ws_model_free (WsModel *w)
{
  g_free (w->output);
  g_free (w);
}

static void
model_apply (MetaIpcWorkspaces *self,
             GVariant          *dict)
{
  const char *output = "";
  guint32 index = 0;
  gboolean active = FALSE, removed = FALSE;
  g_autofree char *key = NULL;

  g_variant_lookup (dict, "output", "&s", &output);
  g_variant_lookup (dict, "index", "u", &index);
  g_variant_lookup (dict, "active", "b", &active);
  g_variant_lookup (dict, "removed", "b", &removed);
  if (index == 0)
    return;

  key = ws_key (output, index);
  if (removed)
    {
      g_hash_table_remove (self->model, key);
      return;
    }

  {
    WsModel *w = g_hash_table_lookup (self->model, key);

    if (!w)
      {
        w = g_new0 (WsModel, 1);
        w->output = g_strdup (output);
        w->index = index;
        g_hash_table_insert (self->model, g_strdup (key), w);
      }
    w->active = active;
  }
}

static void
on_event (MetaIpc    *ipc,
          const char *name,
          GVariant   *params,
          gpointer    user_data)
{
  MetaIpcWorkspaces *self = user_data;

  if (g_str_equal (name, "WorkspaceChanged"))
    {
      g_autoptr (GVariant) dict = g_variant_get_child_value (params, 1);

      model_apply (self, dict);
      sync_all (self);
    }
  else if (g_str_equal (name, "OutputsChanged"))
    {
      /* wl_output objects are replaced on monitor changes. */
      sync_all (self);
    }
}

MetaIpcWorkspaces *
meta_ipc_workspaces_new (MetaIpc *ipc)
{
  MetaIpcWorkspaces *self;
  MetaDisplay *display = meta_plugin_get_display (meta_ipc_get_plugin (ipc));
  MetaWaylandCompositor *compositor =
    meta_context_get_wayland_compositor (meta_display_get_context (display));
  g_autoptr (GVariant) state = NULL;

  if (!compositor)
    return NULL;

  self = g_new0 (MetaIpcWorkspaces, 1);
  self->ipc = ipc;
  self->compositor = compositor;
  self->model = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                       (GDestroyNotify) ws_model_free);
  self->managers = g_ptr_array_new ();

  state = meta_ipc_call (ipc, "GetState", NULL, NULL);
  if (state)
    {
      g_autoptr (GVariant) workspaces = NULL;
      GVariantIter iter;
      GVariant *dict;

      g_variant_ref_sink (state);
      workspaces = g_variant_get_child_value (state, 2);
      g_variant_iter_init (&iter, workspaces);
      while ((dict = g_variant_iter_next_value (&iter)))
        {
          model_apply (self, dict);
          g_variant_unref (dict);
        }
    }
  self->listener_id = meta_ipc_add_listener (ipc, on_event, self);

  self->global =
    wl_global_create (meta_wayland_compositor_get_wayland_display (compositor),
                      &ext_workspace_manager_v1_interface, 1, self, bind_manager);
  if (!self->global)
    {
      meta_ipc_workspaces_free (self);
      return NULL;
    }

  return self;
}

void
meta_ipc_workspaces_free (MetaIpcWorkspaces *self)
{
  guint i;

  if (!self)
    return;

  g_debug ("IPC: freeing ext-workspace bridge");
  meta_ipc_remove_listener (self->ipc, self->listener_id);
  g_clear_handle_id (&self->sync_id, g_source_remove);
  g_clear_pointer (&self->global, wl_global_destroy);

  for (i = 0; i < self->managers->len; i++)
    {
      Manager *m = g_ptr_array_index (self->managers, i);

      struct wl_resource *resource = m->resource;

      ext_workspace_manager_v1_send_finished (resource);
      wl_resource_set_user_data (resource, NULL);
      manager_free (m);
      wl_resource_destroy (resource);
    }

  g_hash_table_unref (self->model);
  g_ptr_array_unref (self->managers);
  g_free (self);
}
