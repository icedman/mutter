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
#include "meta/window.h"
#include "wayland/meta-wayland-outputs.h"
#include "wayland/meta-wayland-private.h"

#include "wlr-foreign-toplevel-management-unstable-v1-server-protocol.h"

typedef struct _Toplevel Toplevel;

struct _MetaIpcWlrToplevels
{
  MetaIpc *ipc;
  MetaWaylandCompositor *compositor;
  guint listener_id;
  struct wl_global *global;
  GHashTable *windows;   /* guint64* -> Toplevel */
  GPtrArray *managers;   /* wl_resource of zwlr_foreign_toplevel_manager_v1 */
  guint output_sync_id;
};

struct _Toplevel
{
  MetaIpcWlrToplevels *owner;
  guint64 id;
  char *title;
  char *app_id;
  char *output;          /* "1", "2", ... */
  gboolean focused, minimized, maximized, fullscreen;
  GPtrArray *handles;    /* Handle* */
};

/* One per (manager, window). Outlives the Toplevel until the client
 * destroys it. */
typedef struct
{
  struct wl_resource *resource;
  Toplevel *toplevel;    /* NULL once the window is gone */
  struct wl_resource *entered;   /* wl_output last entered, or NULL */
  struct wl_listener entered_destroy;
} Handle;

/* --- outputs ------------------------------------------------------------ */

static gboolean
output_matches (MetaWaylandOutput *wayland_output,
                const char        *id)
{
  MetaMonitor *monitor = meta_wayland_output_get_monitor (wayland_output);
  MetaLogicalMonitor *logical;

  if (!monitor || !(logical = meta_monitor_get_logical_monitor (monitor)))
    return FALSE;
  return meta_logical_monitor_get_number (logical) + 1 == atoi (id);
}

/* The client's wl_output for monitor @id, or NULL. */
static struct wl_resource *
find_output (MetaIpcWlrToplevels *self,
             struct wl_client    *client,
             const char          *id)
{
  GHashTableIter iter;
  gpointer value;

  g_hash_table_iter_init (&iter, self->compositor->outputs);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      const GList *r;

      if (!output_matches (value, id))
        continue;
      for (r = meta_wayland_output_get_resources (value); r; r = r->next)
        if (wl_resource_get_client (r->data) == client)
          return r->data;
    }
  return NULL;
}

static void
handle_clear_entered (Handle *h)
{
  if (!h->entered)
    return;
  wl_list_remove (&h->entered_destroy.link);
  wl_list_init (&h->entered_destroy.link);
  h->entered = NULL;
}

static void
entered_destroyed (struct wl_listener *listener,
                   void               *data)
{
  Handle *h = wl_container_of (listener, h, entered_destroy);

  /* The resource is going away: nothing to send, just forget it. */
  wl_list_remove (&h->entered_destroy.link);
  wl_list_init (&h->entered_destroy.link);
  h->entered = NULL;
}

/* Returns TRUE if anything was sent. */
static gboolean
sync_output (Handle *h)
{
  Toplevel *t = h->toplevel;
  struct wl_client *client = wl_resource_get_client (h->resource);
  struct wl_resource *want = find_output (t->owner, client, t->output);

  if (want == h->entered)
    return FALSE;

  if (h->entered)
    {
      zwlr_foreign_toplevel_handle_v1_send_output_leave (h->resource, h->entered);
      handle_clear_entered (h);
    }
  if (want)
    {
      h->entered = want;
      h->entered_destroy.notify = entered_destroyed;
      wl_resource_add_destroy_listener (want, &h->entered_destroy);
      zwlr_foreign_toplevel_handle_v1_send_output_enter (h->resource, want);
    }
  return TRUE;
}

/* --- handle ------------------------------------------------------------- */

static void
send_state (Handle *h)
{
  Toplevel *t = h->toplevel;
  struct wl_array state;
  uint32_t *s;

  wl_array_init (&state);
  if (t->maximized)
    {
      s = wl_array_add (&state, sizeof *s);
      *s = ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MAXIMIZED;
    }
  if (t->minimized)
    {
      s = wl_array_add (&state, sizeof *s);
      *s = ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED;
    }
  if (t->focused)
    {
      s = wl_array_add (&state, sizeof *s);
      *s = ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED;
    }
  if (t->fullscreen &&
      wl_resource_get_version (h->resource) >= ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN_SINCE_VERSION)
    {
      s = wl_array_add (&state, sizeof *s);
      *s = ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN;
    }
  zwlr_foreign_toplevel_handle_v1_send_state (h->resource, &state);
  wl_array_release (&state);
}

static MetaWindow *
find_window (MetaIpcWlrToplevels *self,
             guint64              id)
{
  MetaDisplay *display = meta_plugin_get_display (meta_ipc_get_plugin (self->ipc));
  g_autoptr (GList) windows = meta_display_list_all_windows (display);
  GList *l;

  for (l = windows; l; l = l->next)
    if (meta_window_get_id (l->data) == id)
      return l->data;
  return NULL;
}

#define WITH_WINDOW(h, w) \
  Handle *h = wl_resource_get_user_data (resource); \
  MetaWindow *w = h && h->toplevel ? find_window (h->toplevel->owner, h->toplevel->id) : NULL; \
  if (!w) \
    return;

static void
req_set_maximized (struct wl_client *client, struct wl_resource *resource)
{
  WITH_WINDOW (h, w)
  if (meta_window_can_maximize (w))
    meta_window_maximize (w);
}

static void
req_unset_maximized (struct wl_client *client, struct wl_resource *resource)
{
  WITH_WINDOW (h, w)
  meta_window_unmaximize (w);
}

static void
req_set_minimized (struct wl_client *client, struct wl_resource *resource)
{
  WITH_WINDOW (h, w)
  if (!h->toplevel->minimized)
    meta_window_minimize (w);
}

static void
req_unset_minimized (struct wl_client *client, struct wl_resource *resource)
{
  WITH_WINDOW (h, w)
  if (h->toplevel->minimized)
    meta_window_unminimize (w);
}

static void
req_activate (struct wl_client   *client,
              struct wl_resource *resource,
              struct wl_resource *seat)
{
  Handle *h = wl_resource_get_user_data (resource);
  g_autoptr (GVariant) args = NULL;
  g_autoptr (GVariant) result = NULL;

  if (!h || !h->toplevel)
    return;

  args = g_variant_ref_sink (g_variant_new ("(t)", h->toplevel->id));
  result = meta_ipc_call (h->toplevel->owner->ipc, "FocusWindow", args, NULL);
  if (result)
    g_variant_ref_sink (result);
}

static void
req_close (struct wl_client *client, struct wl_resource *resource)
{
  Handle *h = wl_resource_get_user_data (resource);
  g_autoptr (GVariant) args = NULL;
  g_autoptr (GVariant) result = NULL;

  if (!h || !h->toplevel)
    return;

  args = g_variant_ref_sink (g_variant_new ("(t)", h->toplevel->id));
  result = meta_ipc_call (h->toplevel->owner->ipc, "CloseWindow", args, NULL);
  if (result)
    g_variant_ref_sink (result);
}

static void
req_set_rectangle (struct wl_client   *client,
                   struct wl_resource *resource,
                   struct wl_resource *surface,
                   int32_t x, int32_t y, int32_t width, int32_t height)
{
  /* Only a hint for minimize animations; we have none. */
  if (width < 0 || height < 0)
    wl_resource_post_error (resource,
                            ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_ERROR_INVALID_RECTANGLE,
                            "negative rectangle size");
}

static void
req_destroy (struct wl_client *client, struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static void
req_set_fullscreen (struct wl_client   *client,
                    struct wl_resource *resource,
                    struct wl_resource *output)
{
  WITH_WINDOW (h, w)
  meta_window_make_fullscreen (w);
}

static void
req_unset_fullscreen (struct wl_client *client, struct wl_resource *resource)
{
  WITH_WINDOW (h, w)
  meta_window_unmake_fullscreen (w);
}

static const struct zwlr_foreign_toplevel_handle_v1_interface handle_interface = {
  req_set_maximized,
  req_unset_maximized,
  req_set_minimized,
  req_unset_minimized,
  req_activate,
  req_close,
  req_set_rectangle,
  req_destroy,
  req_set_fullscreen,
  req_unset_fullscreen,
};

static void
handle_destroyed (struct wl_resource *resource)
{
  Handle *h = wl_resource_get_user_data (resource);

  handle_clear_entered (h);
  if (h->toplevel)
    g_ptr_array_remove (h->toplevel->handles, h);
  g_free (h);
}

static void
announce (struct wl_resource *manager,
          Toplevel           *t)
{
  struct wl_client *client = wl_resource_get_client (manager);
  Handle *h = g_new0 (Handle, 1);

  h->resource = wl_resource_create (client, &zwlr_foreign_toplevel_handle_v1_interface,
                                    wl_resource_get_version (manager), 0);
  if (!h->resource)
    {
      g_free (h);
      wl_client_post_no_memory (client);
      return;
    }

  h->toplevel = t;
  wl_list_init (&h->entered_destroy.link);
  wl_resource_set_implementation (h->resource, &handle_interface, h, handle_destroyed);
  g_ptr_array_add (t->handles, h);

  zwlr_foreign_toplevel_manager_v1_send_toplevel (manager, h->resource);
  zwlr_foreign_toplevel_handle_v1_send_title (h->resource, t->title);
  zwlr_foreign_toplevel_handle_v1_send_app_id (h->resource, t->app_id);
  sync_output (h);
  send_state (h);
  zwlr_foreign_toplevel_handle_v1_send_done (h->resource);
}

/* --- manager ------------------------------------------------------------ */

static void
manager_stop (struct wl_client   *client,
              struct wl_resource *resource)
{
  MetaIpcWlrToplevels *self = wl_resource_get_user_data (resource);

  if (self)
    g_ptr_array_remove (self->managers, resource);
  wl_resource_set_user_data (resource, NULL);
  zwlr_foreign_toplevel_manager_v1_send_finished (resource);
  /* `finished` is the end of the object: the server destroys it. */
  wl_resource_destroy (resource);
}

static const struct zwlr_foreign_toplevel_manager_v1_interface manager_interface = {
  manager_stop,
};

static void
manager_destroyed (struct wl_resource *resource)
{
  MetaIpcWlrToplevels *self = wl_resource_get_user_data (resource);

  if (self)
    g_ptr_array_remove (self->managers, resource);
}

/* --- model -------------------------------------------------------------- */

static void
toplevel_free (Toplevel *t)
{
  guint i;

  for (i = 0; i < t->handles->len; i++)
    ((Handle *) g_ptr_array_index (t->handles, i))->toplevel = NULL;
  g_ptr_array_unref (t->handles);
  g_free (t->title);
  g_free (t->app_id);
  g_free (t->output);
  g_free (t);
}

static void
bind_manager (struct wl_client *client,
              void             *data,
              uint32_t          version,
              uint32_t          id)
{
  MetaIpcWlrToplevels *self = data;
  struct wl_resource *resource;
  GHashTableIter iter;
  gpointer value;

  resource = wl_resource_create (client, &zwlr_foreign_toplevel_manager_v1_interface,
                                 version, id);
  if (!resource)
    {
      wl_client_post_no_memory (client);
      return;
    }

  wl_resource_set_implementation (resource, &manager_interface, self, manager_destroyed);
  g_ptr_array_add (self->managers, resource);

  g_hash_table_iter_init (&iter, self->windows);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    announce (resource, value);
}

static void
read_flags (Toplevel *t,
            GVariant *dict,
            gboolean *state_changed,
            gboolean *output_changed)
{
  gboolean b;
  const char *s;

  if (g_variant_lookup (dict, "focused", "b", &b) && b != t->focused)
    {
      t->focused = b;
      *state_changed = TRUE;
    }
  if (g_variant_lookup (dict, "minimized", "b", &b) && b != t->minimized)
    {
      t->minimized = b;
      *state_changed = TRUE;
    }
  if (g_variant_lookup (dict, "maximized", "b", &b) && b != t->maximized)
    {
      t->maximized = b;
      *state_changed = TRUE;
    }
  if (g_variant_lookup (dict, "fullscreen", "b", &b) && b != t->fullscreen)
    {
      t->fullscreen = b;
      *state_changed = TRUE;
    }
  if (g_variant_lookup (dict, "output", "&s", &s) && g_strcmp0 (s, t->output))
    {
      g_free (t->output);
      t->output = g_strdup (s);
      *output_changed = TRUE;
    }
}

static void
add_window (MetaIpcWlrToplevels *self,
            GVariant            *dict)
{
  Toplevel *t = g_new0 (Toplevel, 1);
  const char *title = "", *app_id = "";
  gboolean dummy_a = FALSE, dummy_b = FALSE;
  guint i;

  g_variant_lookup (dict, "id", "t", &t->id);
  if (g_hash_table_contains (self->windows, &t->id))
    {
      g_free (t);
      return;
    }

  t->owner = self;
  g_variant_lookup (dict, "title", "&s", &title);
  g_variant_lookup (dict, "app_id", "&s", &app_id);
  t->title = g_strdup (title);
  t->app_id = g_strdup (app_id);
  t->output = g_strdup ("");
  t->handles = g_ptr_array_new ();
  read_flags (t, dict, &dummy_a, &dummy_b);

  g_hash_table_insert (self->windows, g_memdup2 (&t->id, sizeof t->id), t);
  for (i = 0; i < self->managers->len; i++)
    announce (g_ptr_array_index (self->managers, i), t);
}

static gboolean
resync_outputs_idle (gpointer data)
{
  MetaIpcWlrToplevels *self = data;
  GHashTableIter iter;
  gpointer value;

  self->output_sync_id = 0;
  g_hash_table_iter_init (&iter, self->windows);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      Toplevel *t = value;
      guint i;

      for (i = 0; i < t->handles->len; i++)
        {
          Handle *h = g_ptr_array_index (t->handles, i);

          if (sync_output (h))
            zwlr_foreign_toplevel_handle_v1_send_done (h->resource);
        }
    }
  return G_SOURCE_REMOVE;
}

static void
on_event (MetaIpc    *ipc,
          const char *name,
          GVariant   *params,
          gpointer    user_data)
{
  MetaIpcWlrToplevels *self = user_data;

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
      gboolean text = FALSE, state = FALSE, output = FALSE;
      guint i;

      g_variant_get_child (params, 1, "t", &id);
      t = g_hash_table_lookup (self->windows, &id);
      if (!t)
        return;

      if (g_variant_lookup (changed, "title", "&s", &value))
        {
          g_free (t->title);
          t->title = g_strdup (value);
          text = TRUE;
        }
      if (g_variant_lookup (changed, "app_id", "&s", &value))
        {
          g_free (t->app_id);
          t->app_id = g_strdup (value);
          text = TRUE;
        }
      read_flags (t, changed, &state, &output);

      for (i = 0; i < t->handles->len; i++)
        {
          Handle *h = g_ptr_array_index (t->handles, i);

          if (text)
            {
              zwlr_foreign_toplevel_handle_v1_send_title (h->resource, t->title);
              zwlr_foreign_toplevel_handle_v1_send_app_id (h->resource, t->app_id);
            }
          if (output)
            sync_output (h);
          if (state)
            send_state (h);
          if (text || state || output)
            zwlr_foreign_toplevel_handle_v1_send_done (h->resource);
        }
    }
  else if (g_str_equal (name, "FocusChanged"))
    {
      /* Exactly one window is activated: clear the old one, set the new. */
      guint64 id;
      GHashTableIter iter;
      gpointer value;

      g_variant_get_child (params, 1, "t", &id);
      g_hash_table_iter_init (&iter, self->windows);
      while (g_hash_table_iter_next (&iter, NULL, &value))
        {
          Toplevel *t = value;
          gboolean want = t->id == id;
          guint i;

          if (t->focused == want)
            continue;
          t->focused = want;
          for (i = 0; i < t->handles->len; i++)
            {
              Handle *h = g_ptr_array_index (t->handles, i);

              send_state (h);
              zwlr_foreign_toplevel_handle_v1_send_done (h->resource);
            }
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
        zwlr_foreign_toplevel_handle_v1_send_closed (((Handle *) g_ptr_array_index (t->handles, i))->resource);
      g_hash_table_remove (self->windows, &id);
    }
  else if (g_str_equal (name, "OutputsChanged"))
    {
      /* wl_output objects are replaced on monitor changes; new ones are not
       * bound yet at this point, so look again from an idle. */
      if (!self->output_sync_id)
        self->output_sync_id = g_idle_add (resync_outputs_idle, self);
    }
}

MetaIpcWlrToplevels *
meta_ipc_wlr_toplevels_new (MetaIpc *ipc)
{
  MetaIpcWlrToplevels *self;
  MetaDisplay *display = meta_plugin_get_display (meta_ipc_get_plugin (ipc));
  MetaWaylandCompositor *compositor =
    meta_context_get_wayland_compositor (meta_display_get_context (display));
  g_autoptr (GVariant) state = NULL;

  if (!compositor)
    return NULL;

  self = g_new0 (MetaIpcWlrToplevels, 1);
  self->ipc = ipc;
  self->compositor = compositor;
  self->windows = g_hash_table_new_full (g_int64_hash, g_int64_equal, g_free,
                                         (GDestroyNotify) toplevel_free);
  self->managers = g_ptr_array_new ();

  state = meta_ipc_call (ipc, "GetState", NULL, NULL);
  if (state)
    {
      g_autoptr (GVariant) windows = NULL;
      GVariantIter iter;
      GVariant *dict;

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
                      &zwlr_foreign_toplevel_manager_v1_interface, 3, self, bind_manager);
  if (!self->global)
    {
      meta_ipc_wlr_toplevels_free (self);
      return NULL;
    }

  return self;
}

void
meta_ipc_wlr_toplevels_free (MetaIpcWlrToplevels *self)
{
  GHashTableIter iter;
  gpointer value;
  guint i;

  if (!self)
    return;

  meta_ipc_remove_listener (self->ipc, self->listener_id);
  g_clear_handle_id (&self->output_sync_id, g_source_remove);
  g_clear_pointer (&self->global, wl_global_destroy);

  for (i = 0; i < self->managers->len; i++)
    {
      struct wl_resource *manager = g_ptr_array_index (self->managers, i);

      zwlr_foreign_toplevel_manager_v1_send_finished (manager);
      wl_resource_set_user_data (manager, NULL);
      wl_resource_destroy (manager);
    }

  /* Handles survive until their clients destroy them; cut the links. */
  g_hash_table_iter_init (&iter, self->windows);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      Toplevel *t = value;

      for (i = 0; i < t->handles->len; i++)
        ((Handle *) g_ptr_array_index (t->handles, i))->toplevel = NULL;
    }

  g_hash_table_unref (self->windows);
  g_ptr_array_unref (self->managers);
  g_free (self);
}
