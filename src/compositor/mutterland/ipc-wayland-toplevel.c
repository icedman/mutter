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

#include "meta/display.h"
#include "meta/meta-context.h"
#include "meta/meta-wayland-compositor.h"

#include "ext-foreign-toplevel-list-v1-server-protocol.h"

struct _MetaIpcToplevelList
{
  MetaIpc *ipc;
  guint listener_id;
  struct wl_global *global;
  GHashTable *windows;   /* guint64* -> Toplevel */
  GPtrArray *lists;      /* wl_resource of ext_foreign_toplevel_list_v1 */
};

typedef struct
{
  guint64 id;
  char *identifier;
  char *title;
  char *app_id;
  GPtrArray *handles;    /* wl_resource, one per bound list */
} Toplevel;

/* Handle resources outlive the plugin object, so they must not point at it. */
typedef struct
{
  struct wl_resource *resource;
  Toplevel *toplevel;    /* NULL once the window is gone */
} Handle;

static void
toplevel_free (Toplevel *t)
{
  guint i;

  /* Handles stay alive until the client destroys them; just detach. */
  for (i = 0; i < t->handles->len; i++)
    {
      Handle *h = wl_resource_get_user_data (g_ptr_array_index (t->handles, i));

      if (h)
        h->toplevel = NULL;
    }
  g_ptr_array_unref (t->handles);
  g_free (t->identifier);
  g_free (t->title);
  g_free (t->app_id);
  g_free (t);
}

static void
handle_destroy_request (struct wl_client   *client,
                        struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct ext_foreign_toplevel_handle_v1_interface handle_interface = {
  handle_destroy_request,
};

static void
handle_resource_destroyed (struct wl_resource *resource)
{
  Handle *h = wl_resource_get_user_data (resource);

  if (!h)
    return;
  if (h->toplevel)
    g_ptr_array_remove (h->toplevel->handles, resource);
  g_free (h);
}

static void
send_state (struct wl_resource *handle,
            Toplevel           *t,
            gboolean            initial)
{
  if (initial)
    ext_foreign_toplevel_handle_v1_send_identifier (handle, t->identifier);
  ext_foreign_toplevel_handle_v1_send_title (handle, t->title);
  ext_foreign_toplevel_handle_v1_send_app_id (handle, t->app_id);
  ext_foreign_toplevel_handle_v1_send_done (handle);
}

static void
announce (struct wl_resource *list,
          Toplevel           *t)
{
  struct wl_client *client = wl_resource_get_client (list);
  Handle *h = g_new0 (Handle, 1);

  h->resource = wl_resource_create (client, &ext_foreign_toplevel_handle_v1_interface,
                                    wl_resource_get_version (list), 0);
  if (!h->resource)
    {
      g_free (h);
      wl_client_post_no_memory (client);
      return;
    }

  h->toplevel = t;
  wl_resource_set_implementation (h->resource, &handle_interface, h,
                                  handle_resource_destroyed);
  g_ptr_array_add (t->handles, h->resource);

  ext_foreign_toplevel_list_v1_send_toplevel (list, h->resource);
  send_state (h->resource, t, TRUE);
}

/* --- list resource ------------------------------------------------------ */

static void
list_stop (struct wl_client   *client,
           struct wl_resource *resource)
{
  MetaIpcToplevelList *self = wl_resource_get_user_data (resource);

  /* No more toplevel events after this. */
  if (self)
    g_ptr_array_remove (self->lists, resource);
  wl_resource_set_user_data (resource, NULL);
  ext_foreign_toplevel_list_v1_send_finished (resource);
}

static void
list_destroy (struct wl_client   *client,
              struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct ext_foreign_toplevel_list_v1_interface list_interface = {
  list_stop,
  list_destroy,
};

static void
list_resource_destroyed (struct wl_resource *resource)
{
  MetaIpcToplevelList *self = wl_resource_get_user_data (resource);

  if (self)
    g_ptr_array_remove (self->lists, resource);
}

static void
bind_list (struct wl_client *client,
           void             *data,
           uint32_t          version,
           uint32_t          id)
{
  MetaIpcToplevelList *self = data;
  struct wl_resource *resource;
  GHashTableIter iter;
  gpointer value;

  resource = wl_resource_create (client, &ext_foreign_toplevel_list_v1_interface,
                                 version, id);
  if (!resource)
    {
      wl_client_post_no_memory (client);
      return;
    }

  wl_resource_set_implementation (resource, &list_interface, self,
                                  list_resource_destroyed);
  g_ptr_array_add (self->lists, resource);

  g_hash_table_iter_init (&iter, self->windows);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    announce (resource, value);
}

/* --- model -------------------------------------------------------------- */

static Toplevel *
toplevel_from_dict (GVariant *dict)
{
  Toplevel *t = g_new0 (Toplevel, 1);
  const char *title = "", *app_id = "";

  g_variant_lookup (dict, "id", "t", &t->id);
  g_variant_lookup (dict, "title", "&s", &title);
  g_variant_lookup (dict, "app_id", "&s", &app_id);
  t->identifier = g_strdup_printf ("mutterland-%" G_GUINT64_FORMAT, t->id);
  t->title = g_strdup (title);
  t->app_id = g_strdup (app_id);
  t->handles = g_ptr_array_new ();
  return t;
}

static guint64 *
id_key (guint64 id)
{
  return g_memdup2 (&id, sizeof id);
}

static void
add_window (MetaIpcToplevelList *self,
            GVariant            *dict)
{
  Toplevel *t = toplevel_from_dict (dict);
  guint i;

  if (g_hash_table_contains (self->windows, &t->id))
    {
      toplevel_free (t);
      return;
    }

  g_hash_table_insert (self->windows, id_key (t->id), t);
  for (i = 0; i < self->lists->len; i++)
    announce (g_ptr_array_index (self->lists, i), t);
}

static void
on_event (MetaIpc    *ipc,
          const char *name,
          GVariant   *params,
          gpointer    user_data)
{
  MetaIpcToplevelList *self = user_data;

  if (g_str_equal (name, "WindowOpened"))
    {
      g_autoptr (GVariant) dict = g_variant_get_child_value (params, 1);

      add_window (self, dict);
    }
  else if (g_str_equal (name, "WindowChanged"))
    {
      g_autoptr (GVariant) changed = g_variant_get_child_value (params, 2);
      guint64 id;
      const char *value;
      Toplevel *t;
      gboolean dirty = FALSE;
      guint i;

      g_variant_get_child (params, 1, "t", &id);
      t = g_hash_table_lookup (self->windows, &id);
      if (!t)
        return;

      if (g_variant_lookup (changed, "title", "&s", &value))
        {
          g_free (t->title);
          t->title = g_strdup (value);
          dirty = TRUE;
        }
      if (g_variant_lookup (changed, "app_id", "&s", &value))
        {
          g_free (t->app_id);
          t->app_id = g_strdup (value);
          dirty = TRUE;
        }

      for (i = 0; dirty && i < t->handles->len; i++)
        {
          struct wl_resource *handle = g_ptr_array_index (t->handles, i);

          ext_foreign_toplevel_handle_v1_send_title (handle, t->title);
          ext_foreign_toplevel_handle_v1_send_app_id (handle, t->app_id);
          ext_foreign_toplevel_handle_v1_send_done (handle);
        }
    }
  else if (g_str_equal (name, "WindowClosed"))
    {
      guint64 id;
      Toplevel *t;
      guint i;

      g_variant_get_child (params, 1, "t", &id);
      t = g_hash_table_lookup (self->windows, &id);
      if (!t)
        return;

      for (i = 0; i < t->handles->len; i++)
        ext_foreign_toplevel_handle_v1_send_closed (g_ptr_array_index (t->handles, i));
      g_hash_table_remove (self->windows, &id);
    }
}

MetaIpcToplevelList *
meta_ipc_toplevel_list_new (MetaIpc *ipc)
{
  MetaIpcToplevelList *self;
  MetaDisplay *display = meta_plugin_get_display (meta_ipc_get_plugin (ipc));
  MetaWaylandCompositor *compositor =
    meta_context_get_wayland_compositor (meta_display_get_context (display));
  g_autoptr (GVariant) state = NULL;
  g_autoptr (GVariant) windows = NULL;
  GVariantIter iter;
  GVariant *dict;

  if (!compositor)
    return NULL;

  self = g_new0 (MetaIpcToplevelList, 1);
  self->ipc = ipc;
  self->windows = g_hash_table_new_full (g_int64_hash, g_int64_equal, g_free,
                                         (GDestroyNotify) toplevel_free);
  self->lists = g_ptr_array_new ();

  /* Baseline first, then follow events; GetState flushes, so nothing is
   * missed or applied twice. */
  state = meta_ipc_call (ipc, "GetState", NULL, NULL);
  if (state)
    {
      g_variant_ref_sink (state);
      windows = g_variant_get_child_value (state, 1);
      g_variant_iter_init (&iter, windows);
      while ((dict = g_variant_iter_next_value (&iter)))
        {
          add_window (self, dict);
          g_variant_unref (dict);
        }
    }
  self->listener_id = meta_ipc_add_listener (ipc, on_event, self);

  self->global =
    wl_global_create (meta_wayland_compositor_get_wayland_display (compositor),
                      &ext_foreign_toplevel_list_v1_interface, 1, self, bind_list);
  if (!self->global)
    {
      meta_ipc_toplevel_list_free (self);
      return NULL;
    }

  return self;
}

void
meta_ipc_toplevel_list_free (MetaIpcToplevelList *self)
{
  GHashTableIter iter;
  gpointer value;
  guint i;

  if (!self)
    return;

  g_debug ("IPC: freeing ext-foreign-toplevel-list bridge");
  meta_ipc_remove_listener (self->ipc, self->listener_id);
  g_clear_pointer (&self->global, wl_global_destroy);

  /* Resources outlive us: tell clients we are done and cut every link. */
  for (i = 0; i < self->lists->len; i++)
    {
      struct wl_resource *list = g_ptr_array_index (self->lists, i);

      ext_foreign_toplevel_list_v1_send_finished (list);
      wl_resource_set_user_data (list, NULL);
    }

  g_hash_table_iter_init (&iter, self->windows);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      Toplevel *t = value;

      for (i = 0; i < t->handles->len; i++)
        {
          struct wl_resource *handle = g_ptr_array_index (t->handles, i);
          Handle *h = wl_resource_get_user_data (handle);

          if (h)
            h->toplevel = NULL; /* toplevel_free() would do it; be explicit */
        }
    }

  g_hash_table_unref (self->windows);
  g_ptr_array_unref (self->lists);
  g_free (self);
}
