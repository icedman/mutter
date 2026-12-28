/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * A subset of niri's IPC (niri-ipc 26.04): one JSON request per line, answered
 * with {"Ok": ...} or {"Err": "..."}; "EventStream" turns the connection into a
 * feed of events. Whatever the core's events say changed, the niri view is
 * rebuilt from GetState and diffed, so it cannot drift.
 */

#include "config.h"

#include "compositor/mutterland/ipc-niri.h"

#include <gio/gunixsocketaddress.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>

#include "meta/display.h"
#include "meta/meta-context.h"
#include "meta/meta-wayland-compositor.h"
#include "wayland/meta-wayland.h"

#define MAX_LINE   (64 * 1024)
#define MAX_QUEUE  (1024 * 1024)
#define NIRI_VERSION "26.04 (mutterland)"

/* Workspace ids are output * ID_STRIDE + index (output 0 with layout off). */
#define ID_STRIDE  1000

struct _MetaIpcNiri
{
  MetaIpc *ipc;
  GSocketService *service;
  char *path;
  guint listener_id;
  guint refresh_id;
  GFileMonitor *config_monitor;
  guint ack_id;
  GPtrArray *clients;

  /* The niri view as last announced. */
  JsonNode *workspaces;    /* array */
  GHashTable *windows;     /* guint64* -> JsonNode object, is_focused false */
  JsonNode *outputs;       /* object, by connector */
  GHashTable *active;      /* workspace id -> window id (guint64*) */
  guint64 focus;
  char *focused_output;
};

typedef struct
{
  int ref_count;
  MetaIpcNiri *owner;
  GSocketConnection *connection;
  GCancellable *cancellable;
  GString *in;
  GQueue *out;       /* GBytes */
  gsize out_bytes;
  gboolean writing;
  gboolean streaming;
  gboolean closed;
  gboolean eof;
} Client;

static void read_more (Client *client);
static void pump (Client *client);

/* --- clients ------------------------------------------------------------ */

static Client *
client_ref (Client *client)
{
  client->ref_count++;
  return client;
}

static void
client_unref (Client *client)
{
  if (--client->ref_count > 0)
    return;

  g_queue_free_full (client->out, (GDestroyNotify) g_bytes_unref);
  g_string_free (client->in, TRUE);
  g_object_unref (client->cancellable);
  g_object_unref (client->connection);
  g_free (client);
}

static void
client_close (Client *client)
{
  if (client->closed)
    return;

  client->closed = TRUE;
  g_cancellable_cancel (client->cancellable);
  g_io_stream_close (G_IO_STREAM (client->connection), NULL, NULL);
  if (g_ptr_array_remove (client->owner->clients, client))
    client_unref (client);
}

static void
on_written (GObject      *source,
            GAsyncResult *result,
            gpointer      user_data)
{
  Client *client = user_data;

  if (!g_output_stream_write_all_finish (G_OUTPUT_STREAM (source), result, NULL, NULL))
    {
      client_close (client);
    }
  else
    {
      GBytes *done = g_queue_pop_head (client->out);

      if (done)
        {
          client->out_bytes -= g_bytes_get_size (done);
          g_bytes_unref (done);
        }
      client->writing = FALSE;
      pump (client);
      if (client->eof && !client->streaming && g_queue_is_empty (client->out))
        client_close (client);
    }

  client_unref (client);
}

static void
pump (Client *client)
{
  GBytes *head;

  if (client->writing || client->closed)
    return;

  head = g_queue_peek_head (client->out);
  if (!head)
    return;

  client->writing = TRUE;
  g_output_stream_write_all_async (g_io_stream_get_output_stream (G_IO_STREAM (client->connection)),
                                   g_bytes_get_data (head, NULL),
                                   g_bytes_get_size (head),
                                   G_PRIORITY_DEFAULT, client->cancellable,
                                   on_written, client_ref (client));
}

/* Sends {@key: @value} as one line; takes @value. */
static void
send_tagged (Client     *client,
             const char *key,
             JsonNode   *value)
{
  JsonObject *obj = json_object_new ();
  g_autoptr (JsonNode) node = NULL;
  gsize len;
  char *data;

  json_object_set_member (obj, key, value);
  node = json_node_init_object (json_node_alloc (), obj);
  json_object_unref (obj);
  data = json_to_string (node, FALSE);
  len = strlen (data);

  if (client->closed || client->out_bytes + len + 1 > MAX_QUEUE)
    {
      if (!client->closed)
        {
          g_warning ("IPC: dropping slow niri client");
          client_close (client);
        }
      g_free (data);
      return;
    }

  data = g_realloc (data, len + 1);
  data[len] = '\n';
  g_queue_push_tail (client->out, g_bytes_new_take (data, len + 1));
  client->out_bytes += len + 1;
  pump (client);
}

/* --- JSON helpers ------------------------------------------------------- */

static JsonNode *
object_node (JsonObject *o)
{
  JsonNode *node = json_node_init_object (json_node_alloc (), o);

  json_object_unref (o);
  return node;
}

static JsonNode *
array_node (JsonArray *a)
{
  JsonNode *node = json_node_init_array (json_node_alloc (), a);

  json_array_unref (a);
  return node;
}

/* {@name: @value}, the shape of every non-unit niri enum value. */
static JsonNode *
variant_node (const char *name,
              JsonNode   *value)
{
  JsonObject *o = json_object_new ();

  json_object_set_member (o, name, value);
  return object_node (o);
}

static JsonNode *
wrap_member (const char *name,
             const char *member,
             JsonNode   *value)
{
  JsonObject *o = json_object_new ();

  json_object_set_member (o, member, value);
  return variant_node (name, object_node (o));
}

static JsonNode *
string_node (const char *s)
{
  return json_node_init_string (json_node_alloc (), s);
}

static void
set_id_or_null (JsonObject *o,
                const char *name,
                guint64     id)
{
  if (id)
    json_object_set_int_member (o, name, id);
  else
    json_object_set_null_member (o, name);
}

static void
set_string_or_null (JsonObject *o,
                    const char *name,
                    const char *value)
{
  if (value && *value)
    json_object_set_string_member (o, name, value);
  else
    json_object_set_null_member (o, name);
}

static JsonArray *
pair (double a, double b, gboolean integers)
{
  JsonArray *array = json_array_new ();

  if (integers)
    {
      json_array_add_int_element (array, (gint64) a);
      json_array_add_int_element (array, (gint64) b);
    }
  else
    {
      json_array_add_double_element (array, a);
      json_array_add_double_element (array, b);
    }
  return array;
}

/* --- building the niri view from GetState ------------------------------- */

static const char *
d_str (GVariant *d, const char *key)
{
  const char *s = "";

  g_variant_lookup (d, key, "&s", &s);
  return s;
}

static guint32
d_u32 (GVariant *d, const char *key)
{
  guint32 v = 0;

  g_variant_lookup (d, key, "u", &v);
  return v;
}

static gboolean
d_bool (GVariant *d, const char *key)
{
  gboolean v = FALSE;

  g_variant_lookup (d, key, "b", &v);
  return v;
}

/* Connector name of the output with the core's id @id; the first output for
 * "" (layout off, workspaces are global). */
static const char *
output_name (GVariant   *outputs,
             const char *id)
{
  gsize i, n = g_variant_n_children (outputs);

  for (i = 0; i < n; i++)
    {
      g_autoptr (GVariant) out = g_variant_get_child_value (outputs, i);
      const char *name = "";

      if (*id && !g_str_equal (d_str (out, "id"), id))
        continue;
      g_variant_lookup (out, "name", "&s", &name);
      return name; /* borrowed from @outputs' serialised data */
    }
  return "";
}

static JsonNode *
output_object (GVariant *out)
{
  static const char *const transforms[] = {
    "Normal", "90", "180", "270", "Flipped", "Flipped90", "Flipped180", "Flipped270",
  };
  JsonObject *o = json_object_new ();
  JsonObject *logical = json_object_new ();
  JsonArray *modes = json_array_new ();
  int x = 0, y = 0, w = 0, h = 0, mm_w = 0, mm_h = 0, mode_w, mode_h;
  double scale = 1.0, refresh;
  guint32 transform = d_u32 (out, "transform");

  g_variant_lookup (out, "geometry", "(iiii)", &x, &y, &w, &h);
  g_variant_lookup (out, "scale", "d", &scale);
  g_variant_lookup (out, "physical_size", "(ii)", &mm_w, &mm_h);

  json_object_set_string_member (o, "name", d_str (out, "name"));
  json_object_set_string_member (o, "make", d_str (out, "make"));
  json_object_set_string_member (o, "model", d_str (out, "model"));
  set_string_or_null (o, "serial", d_str (out, "serial"));
  if (mm_w > 0 && mm_h > 0)
    json_object_set_array_member (o, "physical_size", pair (mm_w, mm_h, TRUE));
  else
    json_object_set_null_member (o, "physical_size");

  if (g_variant_lookup (out, "mode", "(iid)", &mode_w, &mode_h, &refresh))
    {
      JsonObject *mode = json_object_new ();

      json_object_set_int_member (mode, "width", mode_w);
      json_object_set_int_member (mode, "height", mode_h);
      json_object_set_int_member (mode, "refresh_rate", (gint64) (refresh * 1000 + 0.5));
      json_object_set_boolean_member (mode, "is_preferred", TRUE);
      json_array_add_object_element (modes, mode);
      json_object_set_int_member (o, "current_mode", 0);
    }
  else
    {
      json_object_set_null_member (o, "current_mode");
    }
  json_object_set_array_member (o, "modes", modes);
  json_object_set_boolean_member (o, "is_custom_mode", FALSE);
  json_object_set_boolean_member (o, "vrr_supported", FALSE);
  json_object_set_boolean_member (o, "vrr_enabled", FALSE);

  json_object_set_int_member (logical, "x", x);
  json_object_set_int_member (logical, "y", y);
  json_object_set_int_member (logical, "width", w);
  json_object_set_int_member (logical, "height", h);
  json_object_set_double_member (logical, "scale", scale);
  json_object_set_string_member (logical, "transform",
                                 transforms[transform < G_N_ELEMENTS (transforms) ? transform : 0]);
  json_object_set_object_member (o, "logical", logical);
  return object_node (o);
}

static guint64
workspace_id (const char *output, guint index)
{
  return (guint64) g_ascii_strtoull (output, NULL, 10) * ID_STRIDE + index;
}

static JsonNode *
window_object (GVariant *w,
               gboolean  layout_on,
               guint64   ws_id)
{
  JsonObject *o = json_object_new ();
  JsonObject *layout = json_object_new ();
  guint64 id = 0;
  int x = 0, y = 0, width = 0, height = 0;
  guint32 column = d_u32 (w, "column"), row = d_u32 (w, "row");

  g_variant_lookup (w, "id", "t", &id);
  g_variant_lookup (w, "geometry", "(iiii)", &x, &y, &width, &height);

  json_object_set_int_member (o, "id", id);
  set_string_or_null (o, "title", d_str (w, "title"));
  set_string_or_null (o, "app_id", d_str (w, "app_id"));
  set_id_or_null (o, "pid", d_u32 (w, "pid"));
  set_id_or_null (o, "workspace_id", ws_id);
  json_object_set_boolean_member (o, "is_focused", FALSE);
  json_object_set_boolean_member (o, "is_floating",
                                  !layout_on || d_bool (w, "floating"));
  json_object_set_boolean_member (o, "is_urgent", d_bool (w, "urgent"));

  if (column && row)
    json_object_set_array_member (layout, "pos_in_scrolling_layout",
                                  pair (column, row, TRUE));
  else
    json_object_set_null_member (layout, "pos_in_scrolling_layout");
  json_object_set_array_member (layout, "tile_size", pair (width, height, FALSE));
  json_object_set_array_member (layout, "window_size", pair (width, height, TRUE));
  json_object_set_null_member (layout, "tile_pos_in_workspace_view");
  json_object_set_array_member (layout, "window_offset_in_tile", pair (0, 0, FALSE));
  json_object_set_object_member (o, "layout", layout);
  json_object_set_null_member (o, "focus_timestamp");
  return object_node (o);
}

/* A copy of @window (an object node) with is_focused set as given. */
static JsonNode *
with_focus (JsonNode *window,
            gboolean  focused)
{
  JsonObject *from = json_node_get_object (window);
  JsonObject *to = json_object_new ();
  g_autoptr (GList) names = json_object_get_members (from);
  GList *l;

  for (l = names; l; l = l->next)
    json_object_set_member (to, l->data,
                            json_node_copy (json_object_get_member (from, l->data)));
  json_object_set_boolean_member (to, "is_focused", focused);
  return object_node (to);
}

static guint64 *
u64_dup (guint64 v)
{
  return g_memdup2 (&v, sizeof v);
}

static int
compare_u64 (gconstpointer a, gconstpointer b)
{
  guint64 x = **(guint64 * const *) a, y = **(guint64 * const *) b;

  return x < y ? -1 : x > y;
}

static GPtrArray *
sorted_ids (GHashTable *windows)
{
  GPtrArray *ids = g_ptr_array_new ();
  GHashTableIter iter;
  gpointer key;

  g_hash_table_iter_init (&iter, windows);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    g_ptr_array_add (ids, key);
  g_ptr_array_sort (ids, compare_u64);
  return ids;
}

static int
compare_workspaces (gconstpointer a, gconstpointer b)
{
  GVariant *x = *(GVariant * const *) a, *y = *(GVariant * const *) b;
  int order = g_strcmp0 (d_str (x, "output"), d_str (y, "output"));

  return order ? order : (int) d_u32 (x, "index") - (int) d_u32 (y, "index");
}

static void
broadcast (MetaIpcNiri *self,
           const char  *name,
           JsonNode    *value) /* borrowed */
{
  g_autoptr (GPtrArray) copy = g_ptr_array_copy (self->clients, NULL, NULL);
  guint i;

  for (i = 0; i < copy->len; i++)
    {
      Client *client = g_ptr_array_index (copy, i);

      if (client->streaming && !client->closed)
        send_tagged (client, name, json_node_copy (value));
    }
}

/* Rebuilds the view and tells event stream clients what changed. */
static void
refresh (MetaIpcNiri *self)
{
  g_autoptr (GVariant) state = NULL;
  g_autoptr (GVariant) windows = NULL;
  g_autoptr (GVariant) workspaces = NULL;
  g_autoptr (GVariant) outputs = NULL;
  g_autoptr (GPtrArray) ordered = g_ptr_array_new_with_free_func ((GDestroyNotify) g_variant_unref);
  g_autoptr (GPtrArray) new_ids = NULL;
  g_autoptr (GPtrArray) old_ids = NULL;
  g_autoptr (GHashTable) new_windows =
    g_hash_table_new_full (g_int64_hash, g_int64_equal, g_free,
                           (GDestroyNotify) json_node_unref);
  g_autoptr (GHashTable) urgent = g_hash_table_new_full (g_int64_hash, g_int64_equal, g_free, NULL);
  GHashTable *old_windows;
  JsonArray *list = json_array_new ();
  JsonObject *by_name = json_object_new ();
  JsonNode *node;
  GVariant *r;
  guint64 focus = 0;
  gboolean layout_on = FALSE;
  gsize i, j, n_ws;
  GVariant *features;

  r = meta_ipc_call (self->ipc, "GetState", NULL, NULL);
  if (!r)
    {
      json_array_unref (list);
      json_object_unref (by_name);
      return;
    }
  state = g_variant_ref_sink (r);
  g_variant_get (state, "(t@aa{sv}@aa{sv}@aa{sv})", NULL, &windows, &workspaces, &outputs);

  features = meta_ipc_get_property (self->ipc, "Features");
  if (features)
    {
      g_autofree const char **names = NULL;

      g_variant_ref_sink (features);
      names = g_variant_get_strv (features, NULL);
      layout_on = g_strv_contains (names, "layout");
      g_variant_unref (features);
    }

  n_ws = g_variant_n_children (workspaces);
  for (i = 0; i < n_ws; i++)
    g_ptr_array_add (ordered, g_variant_get_child_value (workspaces, i));
  g_ptr_array_sort (ordered, compare_workspaces);

  /* Windows, joined to their workspace. */
  for (i = 0; i < g_variant_n_children (windows); i++)
    {
      g_autoptr (GVariant) w = g_variant_get_child_value (windows, i);
      guint64 id = 0, ws_id = 0;

      g_variant_lookup (w, "id", "t", &id);
      for (j = 0; j < ordered->len; j++)
        {
          GVariant *ws = g_ptr_array_index (ordered, j);
          const char *output = d_str (ws, "output");

          if (d_u32 (ws, "index") == d_u32 (w, "workspace") &&
              (!*output || g_str_equal (output, d_str (w, "output"))))
            {
              ws_id = workspace_id (output, d_u32 (ws, "index"));
              break;
            }
        }

      if (d_bool (w, "focused"))
        {
          focus = id;
          if (ws_id)
            g_hash_table_insert (self->active, u64_dup (ws_id), u64_dup (id));
        }
      if (ws_id && d_bool (w, "urgent"))
        g_hash_table_add (urgent, u64_dup (ws_id));

      g_hash_table_insert (new_windows, u64_dup (id), window_object (w, layout_on, ws_id));
    }

  new_ids = sorted_ids (new_windows);

  for (i = 0; i < ordered->len; i++)
    {
      GVariant *ws = g_ptr_array_index (ordered, i);
      const char *output = d_str (ws, "output");
      guint64 id = workspace_id (output, d_u32 (ws, "index"));
      guint64 *last = g_hash_table_lookup (self->active, &id);
      JsonNode *window = last ? g_hash_table_lookup (new_windows, last) : NULL;
      JsonObject *o = json_object_new ();
      guint64 active_window = 0;

      /* The window last focused there, while it is still there. */
      if (window &&
          (guint64) json_object_get_int_member_with_default (json_node_get_object (window),
                                                             "workspace_id", 0) == id)
        active_window = *last;
      for (j = 0; !active_window && j < new_ids->len; j++)
        {
          guint64 *candidate = g_ptr_array_index (new_ids, j);
          JsonNode *other = g_hash_table_lookup (new_windows, candidate);

          if ((guint64) json_object_get_int_member_with_default (json_node_get_object (other),
                                                                 "workspace_id", 0) == id)
            active_window = *candidate;
        }


      json_object_set_int_member (o, "id", id);
      json_object_set_int_member (o, "idx", d_u32 (ws, "index"));
      json_object_set_null_member (o, "name");
      set_string_or_null (o, "output", output_name (outputs, output));
      json_object_set_boolean_member (o, "is_urgent", g_hash_table_contains (urgent, &id));
      json_object_set_boolean_member (o, "is_active", d_bool (ws, "active"));
      json_object_set_boolean_member (o, "is_focused", d_bool (ws, "focused"));
      set_id_or_null (o, "active_window_id", active_window);
      json_array_add_object_element (list, o);
    }

  g_clear_pointer (&self->focused_output, g_free);
  for (i = 0; i < g_variant_n_children (outputs); i++)
    {
      g_autoptr (GVariant) out = g_variant_get_child_value (outputs, i);

      json_object_set_member (by_name, d_str (out, "name"), output_object (out));
      if (d_bool (out, "focused"))
        self->focused_output = g_strdup (d_str (out, "name"));
    }
  g_clear_pointer (&self->outputs, json_node_unref);
  self->outputs = object_node (by_name);

  /* Workspaces go first, windows refer to them. */
  node = array_node (list);
  if (!self->workspaces || !json_node_equal (node, self->workspaces))
    {
      g_autoptr (JsonNode) event = NULL;
      JsonObject *o = json_object_new ();

      json_object_set_member (o, "workspaces", json_node_copy (node));
      event = object_node (o);
      broadcast (self, "WorkspacesChanged", event);
    }
  g_clear_pointer (&self->workspaces, json_node_unref);
  self->workspaces = node;

  old_windows = self->windows;
  self->windows = g_hash_table_ref (new_windows);

  for (i = 0; i < new_ids->len; i++)
    {
      guint64 *id = g_ptr_array_index (new_ids, i);
      JsonNode *window = g_hash_table_lookup (new_windows, id);
      JsonNode *previous = g_hash_table_lookup (old_windows, id);
      g_autoptr (JsonNode) event = NULL;
      JsonObject *o;

      if (previous && json_node_equal (previous, window))
        continue;
      o = json_object_new ();
      json_object_set_member (o, "window", with_focus (window, *id == focus));
      event = object_node (o);
      broadcast (self, "WindowOpenedOrChanged", event);
    }

  old_ids = sorted_ids (old_windows);
  for (i = 0; i < old_ids->len; i++)
    {
      guint64 *id = g_ptr_array_index (old_ids, i);
      g_autoptr (JsonNode) event = NULL;
      JsonObject *o;

      if (g_hash_table_contains (new_windows, id))
        continue;
      o = json_object_new ();
      json_object_set_int_member (o, "id", *id);
      event = object_node (o);
      broadcast (self, "WindowClosed", event);
    }
  g_hash_table_unref (old_windows);

  if (focus != self->focus)
    {
      g_autoptr (JsonNode) event = NULL;
      JsonObject *o = json_object_new ();

      set_id_or_null (o, "id", focus);
      event = object_node (o);
      self->focus = focus;
      broadcast (self, "WindowFocusChanged", event);
    }
}

static gboolean
refresh_idle (gpointer user_data)
{
  MetaIpcNiri *self = user_data;

  self->refresh_id = 0;
  refresh (self);
  return G_SOURCE_REMOVE;
}

static JsonNode *
config_loaded (void)
{
  JsonObject *o = json_object_new ();

  json_object_set_boolean_member (o, "failed", FALSE);
  return object_node (o);
}

static void
announce_config_loaded (MetaIpcNiri *self)
{
  g_autoptr (JsonNode) event = config_loaded ();

  broadcast (self, "ConfigLoaded", event);
}

/* niri reloads its config when a file changes and says so, and DMS waits for
 * that after writing its layout before it writes again. We read none of those
 * files, but have to acknowledge the write or DMS stalls. */
static gboolean
ack_config (gpointer user_data)
{
  MetaIpcNiri *self = user_data;

  self->ack_id = 0;
  announce_config_loaded (self);
  return G_SOURCE_REMOVE;
}

static void
on_config_changed (GFileMonitor      *monitor,
                   GFile             *file,
                   GFile             *other,
                   GFileMonitorEvent  type,
                   MetaIpcNiri       *self)
{
  g_clear_handle_id (&self->ack_id, g_source_remove);
  self->ack_id = g_timeout_add (200, ack_config, self);
}

/* The core forbids calling back into it from here, so refresh later. */
static void
on_event (MetaIpc    *ipc,
          const char *name,
          GVariant   *params,
          gpointer    user_data)
{
  MetaIpcNiri *self = user_data;

  if (g_str_equal (name, "ConfigReloaded"))
    announce_config_loaded (self);
  if (!self->refresh_id)
    self->refresh_id = g_idle_add (refresh_idle, self);
}

/* --- requests ----------------------------------------------------------- */

static JsonNode *
windows_array (MetaIpcNiri *self)
{
  g_autoptr (GPtrArray) ids = sorted_ids (self->windows);
  JsonArray *a = json_array_new ();
  guint i;

  for (i = 0; i < ids->len; i++)
    {
      guint64 *id = g_ptr_array_index (ids, i);

      json_array_add_element (a, with_focus (g_hash_table_lookup (self->windows, id),
                                             *id == self->focus));
    }
  return array_node (a);
}

static void
start_stream (Client *client)
{
  MetaIpcNiri *self = client->owner;
  JsonObject *o;

  /* Older subscribers hear about pending changes before the newcomer joins. */
  refresh (self);
  send_tagged (client, "Ok", string_node ("Handled"));
  client->streaming = TRUE;

  o = json_object_new ();
  json_object_set_member (o, "workspaces", json_node_copy (self->workspaces));
  send_tagged (client, "WorkspacesChanged", object_node (o));
  o = json_object_new ();
  json_object_set_member (o, "windows", windows_array (self));
  send_tagged (client, "WindowsChanged", object_node (o));
  o = json_object_new ();
  json_object_set_boolean_member (o, "is_open", FALSE);
  send_tagged (client, "OverviewOpenedOrClosed", object_node (o));
  send_tagged (client, "ConfigLoaded", config_loaded ());
}

static gboolean
core_call (MetaIpcNiri *self,
           const char  *method,
           GVariant    *params,
           GError     **error)
{
  GVariant *r;

  if (params)
    g_variant_ref_sink (params);
  r = meta_ipc_call (self->ipc, method, params, error);
  if (params)
    g_variant_unref (params);
  if (!r)
    return FALSE;
  g_variant_unref (g_variant_ref_sink (r));
  return TRUE;
}

static gboolean
dispatch (MetaIpcNiri *self,
          const char  *command,
          GError     **error)
{
  return core_call (self, "Dispatch", g_variant_new ("(s)", command), error);
}

/* An optional unsigned member; 0 if absent or null. */
static guint64
arg_id (JsonObject *args,
        const char *name)
{
  JsonNode *node = json_object_get_member (args, name);

  if (!node || !JSON_NODE_HOLDS_VALUE (node))
    return 0;
  return json_node_get_int (node);
}

/* niri's WorkspaceReferenceArg: {"Id": n} or {"Index": n}. */
static gboolean
workspace_reference (MetaIpcNiri *self,
                     JsonObject  *args,
                     char       **output,
                     guint       *index,
                     GError     **error)
{
  JsonNode *node = json_object_get_member (args, "reference");
  JsonObject *ref = node && JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
  guint64 id = ref ? arg_id (ref, "Id") : 0;

  if (id)
    {
      *output = id >= ID_STRIDE ?
                g_strdup_printf ("%u", (guint) (id / ID_STRIDE)) : g_strdup ("");
      *index = id % ID_STRIDE;
      return TRUE;
    }
  if (ref && arg_id (ref, "Index"))
    {
      *output = g_strdup ("");
      *index = arg_id (ref, "Index");
      return TRUE;
    }

  g_set_error_literal (error, META_IPC_ERROR, META_IPC_ERROR_INVALID_ARGS,
                       "Workspaces are addressed by Id or Index");
  return FALSE;
}

/* The core's number of the output with connector @name, 0 if unknown. */
static guint
output_number (MetaIpcNiri *self,
               const char  *name)
{
  g_autoptr (GVariant) state = NULL;
  g_autoptr (GVariant) list = NULL;
  GVariant *r = meta_ipc_call (self->ipc, "GetState", NULL, NULL);
  gsize i;

  if (!r)
    return 0;
  state = g_variant_ref_sink (r);
  list = g_variant_get_child_value (state, 3);

  for (i = 0; i < g_variant_n_children (list); i++)
    {
      g_autoptr (GVariant) out = g_variant_get_child_value (list, i);

      if (g_str_equal (d_str (out, "name"), name))
        return g_ascii_strtoull (d_str (out, "id"), NULL, 10);
    }
  return 0;
}

static gboolean
focus_output (MetaIpcNiri *self,
              const char  *name,
              GError     **error)
{
  guint number = name ? output_number (self, name) : 0;
  g_autofree char *command = g_strdup_printf ("focusMonitor %u", number);

  if (number)
    return dispatch (self, command, error);

  g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_NOT_FOUND,
               "No output named \"%s\"", name ? name : "");
  return FALSE;
}

static gboolean
run_action (MetaIpcNiri *self,
            const char  *action,
            JsonObject  *args,
            GError     **error)
{
  static const struct
  {
    const char *action, *command;
  } simple[] = {
    { "FocusColumnLeft",  "focusWindowLeft" },
    { "FocusColumnRight", "focusWindowRight" },
    { "FocusWindowUp",    "focusWindowTop" },
    { "FocusWindowDown",  "focusWindowBottom" },
    { "FocusWorkspaceDown", "workspaceNext" },
    { "FocusWorkspaceUp",   "workspacePrevious" },
  };
  guint64 id;
  int i;

  for (i = 0; i < G_N_ELEMENTS (simple); i++)
    if (g_str_equal (action, simple[i].action))
      return dispatch (self, simple[i].command, error);

  if (g_str_equal (action, "Quit"))
    return core_call (self, "Quit", NULL, error);
  if (g_str_equal (action, "PowerOffMonitors") || g_str_equal (action, "PowerOnMonitors"))
    return core_call (self, "SetMonitorPower",
                      g_variant_new ("(b)", g_str_equal (action, "PowerOnMonitors")),
                      error);
  if (g_str_equal (action, "FocusWindow"))
    return core_call (self, "FocusWindow",
                      g_variant_new ("(t)", arg_id (args, "id")), error);
  if (g_str_equal (action, "FocusMonitor"))
    return focus_output (self,
                         json_object_get_string_member_with_default (args, "output", NULL),
                         error);
  if (g_str_equal (action, "CloseWindow"))
    {
      id = arg_id (args, "id");
      return core_call (self, "CloseWindow",
                        g_variant_new ("(t)", id ? id : self->focus), error);
    }
  if (g_str_equal (action, "FullscreenWindow"))
    {
      id = arg_id (args, "id");
      /* Our command acts on the focused window. */
      if (id && id != self->focus &&
          !core_call (self, "FocusWindow", g_variant_new ("(t)", id), error))
        return FALSE;
      return dispatch (self, "toggleFullscreen", error);
    }
  if (g_str_equal (action, "ToggleWindowFloating"))
    {
      JsonNode *window;

      id = arg_id (args, "id");
      id = id ? id : self->focus;
      window = g_hash_table_lookup (self->windows, &id);
      return core_call (self, "SetWindowFloating",
                        g_variant_new ("(tb)", id,
                                       !window ||
                                       !json_object_get_boolean_member (json_node_get_object (window),
                                                                        "is_floating")),
                        error);
    }
  if (g_str_equal (action, "FocusWorkspace") ||
      g_str_equal (action, "MoveWindowToWorkspace"))
    {
      g_autofree char *output = NULL;
      guint index;

      if (!workspace_reference (self, args, &output, &index, error))
        return FALSE;
      if (g_str_equal (action, "FocusWorkspace"))
        {
          guint number = g_ascii_strtoull (output, NULL, 10);

          if (!core_call (self, "SwitchWorkspace",
                          g_variant_new ("(su)", output, index), error))
            return FALSE;
          /* As in niri, going to a workspace of another output goes there. */
          if (number && self->focused_output &&
              number != output_number (self, self->focused_output))
            {
              g_autofree char *command = g_strdup_printf ("focusMonitor %u", number);

              return dispatch (self, command, error);
            }
          return TRUE;
        }
      id = arg_id (args, "window_id");
      return core_call (self, "MoveWindowToWorkspace",
                        g_variant_new ("(tsub)", id ? id : self->focus, output, index,
                                       json_object_get_boolean_member_with_default (args, "focus",
                                                                                    TRUE)),
                        error);
    }

  g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_INVALID_ARGS,
               "Unsupported by mutterland: %s", action);
  return FALSE;
}

/* The response to @request, or NULL with @error set. */
static JsonNode *
respond (MetaIpcNiri *self,
         const char  *request,
         GError     **error)
{
  if (g_str_equal (request, "Version"))
    return variant_node (request, string_node (NIRI_VERSION));

  refresh (self);

  if (g_str_equal (request, "Outputs"))
    return variant_node (request, json_node_copy (self->outputs));
  if (g_str_equal (request, "Workspaces"))
    return variant_node (request, json_node_copy (self->workspaces));
  if (g_str_equal (request, "Windows"))
    return variant_node (request, windows_array (self));
  if (g_str_equal (request, "FocusedWindow"))
    {
      JsonNode *window = g_hash_table_lookup (self->windows, &self->focus);

      return variant_node (request, window ? with_focus (window, TRUE) :
                                             json_node_init_null (json_node_alloc ()));
    }
  if (g_str_equal (request, "FocusedOutput"))
    {
      JsonNode *out = self->focused_output ?
        json_object_get_member (json_node_get_object (self->outputs), self->focused_output) : NULL;

      return variant_node (request, out ? json_node_copy (out) :
                                          json_node_init_null (json_node_alloc ()));
    }
  if (g_str_equal (request, "OverviewState"))
    return wrap_member (request, "is_open",
                        json_node_init_boolean (json_node_alloc (), FALSE));

  g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_INVALID_ARGS,
               "Unsupported by mutterland: %s", request);
  return NULL;
}

static void
handle_line (Client     *client,
             const char *line)
{
  MetaIpcNiri *self = client->owner;
  g_autoptr (JsonParser) parser = json_parser_new ();
  g_autoptr (GError) error = NULL;
  JsonNode *root, *response = NULL;

  if (!json_parser_load_from_data (parser, line, -1, &error) ||
      !(root = json_parser_get_root (parser)))
    {
      send_tagged (client, "Err", string_node ("Invalid JSON"));
      return;
    }

  if (JSON_NODE_HOLDS_VALUE (root) && json_node_get_value_type (root) == G_TYPE_STRING)
    {
      if (g_str_equal (json_node_get_string (root), "EventStream"))
        {
          start_stream (client);
          return;
        }
      response = respond (self, json_node_get_string (root), &error);
    }
  else if (JSON_NODE_HOLDS_OBJECT (root))
    {
      JsonNode *node = json_object_get_member (json_node_get_object (root), "Action");

      if (node && JSON_NODE_HOLDS_OBJECT (node) &&
          json_object_get_size (json_node_get_object (node)) == 1)
        {
          JsonObject *action = json_node_get_object (node);
          g_autoptr (GList) names = json_object_get_members (action);
          JsonNode *args = json_object_get_member (action, names->data);

          refresh (self);
          if (JSON_NODE_HOLDS_OBJECT (args) &&
              run_action (self, names->data, json_node_get_object (args), &error))
            response = string_node ("Handled");
        }
    }

  if (response)
    send_tagged (client, "Ok", response);
  else
    send_tagged (client, "Err",
                 string_node (error ? error->message : "Unsupported request"));
}

static void
on_read (GObject      *source,
         GAsyncResult *result,
         gpointer      user_data)
{
  Client *client = user_data;
  g_autoptr (GBytes) bytes =
    g_input_stream_read_bytes_finish (G_INPUT_STREAM (source), result, NULL);
  char *nl;

  if (!bytes || client->closed)
    {
      client_close (client);
      client_unref (client);
      return;
    }

  if (g_bytes_get_size (bytes) == 0)
    {
      client->eof = TRUE;
      if (!client->streaming && !client->writing && g_queue_is_empty (client->out))
        client_close (client);
      client_unref (client);
      return;
    }

  g_string_append_len (client->in, g_bytes_get_data (bytes, NULL),
                       g_bytes_get_size (bytes));

  while (!client->closed && (nl = memchr (client->in->str, '\n', client->in->len)))
    {
      *nl = '\0';
      if (nl > client->in->str)
        handle_line (client, client->in->str);
      g_string_erase (client->in, 0, (nl - client->in->str) + 1);
    }

  if (!client->closed && client->in->len > MAX_LINE)
    {
      g_warning ("IPC: niri request line too long; closing");
      client_close (client);
    }

  if (!client->closed)
    read_more (client);

  client_unref (client);
}

static void
read_more (Client *client)
{
  g_input_stream_read_bytes_async (g_io_stream_get_input_stream (G_IO_STREAM (client->connection)),
                                   4096, G_PRIORITY_DEFAULT, client->cancellable,
                                   on_read, client_ref (client));
}

/* --- socket ------------------------------------------------------------- */

static gboolean
on_incoming (GSocketService    *service,
             GSocketConnection *connection,
             GObject           *source,
             gpointer           user_data)
{
  MetaIpcNiri *self = user_data;
  GSocket *socket = g_socket_connection_get_socket (connection);
  g_autoptr (GCredentials) peer = g_socket_get_credentials (socket, NULL);
  g_autoptr (GCredentials) me = g_credentials_new ();
  Client *client;

  if (!peer || !g_credentials_is_same_user (peer, me, NULL))
    {
      g_warning ("IPC: rejected niri peer with a different uid");
      g_io_stream_close (G_IO_STREAM (connection), NULL, NULL);
      return TRUE;
    }

  client = g_new0 (Client, 1);
  client->ref_count = 1; /* owned by self->clients */
  client->owner = self;
  client->connection = g_object_ref (connection);
  client->cancellable = g_cancellable_new ();
  client->in = g_string_new (NULL);
  client->out = g_queue_new ();
  g_ptr_array_add (self->clients, client);

  read_more (client);
  return TRUE;
}

static char *
socket_path (MetaIpc *ipc)
{
  const char *override = g_getenv ("MUTTER_IPC_NIRI_SOCKET");
  MetaDisplay *mdisplay = meta_plugin_get_display (meta_ipc_get_plugin (ipc));
  MetaWaylandCompositor *wl =
    meta_context_get_wayland_compositor (meta_display_get_context (mdisplay));
  const char *display = wl ? meta_wayland_get_wayland_display_name (wl) : NULL;
  g_autofree char *name = NULL;

  if (override && *override)
    return g_strdup (override);

  if (!display || !*display)
    display = g_getenv ("WAYLAND_DISPLAY");

  name = g_strdup_printf ("mutterland-niri-%s.sock", display && *display ? display : "wayland-0");
  return g_build_filename (g_get_user_runtime_dir (), name, NULL);
}

static void
import_environment (void)
{
  char *argv[] = { (char *) "dbus-update-activation-environment",
                   (char *) "--systemd", (char *) "NIRI_SOCKET", NULL };
  g_autoptr (GError) error = NULL;

  if (!g_spawn_async (NULL, argv, NULL,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                      G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, NULL, &error))
    g_message ("IPC: not importing NIRI_SOCKET into the session: %s", error->message);
}

static void
niri_destroy (MetaIpcNiri *self)
{
  g_clear_pointer (&self->workspaces, json_node_unref);
  g_clear_pointer (&self->outputs, json_node_unref);
  g_hash_table_unref (self->windows);
  g_hash_table_unref (self->active);
  g_ptr_array_unref (self->clients);
  g_free (self->focused_output);
  g_free (self->path);
  g_free (self);
}

MetaIpcNiri *
meta_ipc_niri_new (MetaIpc  *ipc,
                   gboolean  import_env)
{
  MetaIpcNiri *self = g_new0 (MetaIpcNiri, 1);
  g_autoptr (GError) error = NULL;
  g_autoptr (GSocketAddress) address = NULL;
  struct stat st;

  self->ipc = ipc;
  self->path = socket_path (ipc);
  self->clients = g_ptr_array_new ();
  self->windows = g_hash_table_new_full (g_int64_hash, g_int64_equal, g_free,
                                         (GDestroyNotify) json_node_unref);
  self->active = g_hash_table_new_full (g_int64_hash, g_int64_equal, g_free, g_free);

  /* Same rules as the JSON socket: replace a stale socket, never a live one
   * or a non-socket. */
  if (g_lstat (self->path, &st) == 0 && S_ISSOCK (st.st_mode))
    {
      g_autoptr (GSocketClient) probe = g_socket_client_new ();
      g_autoptr (GSocketAddress) existing = g_unix_socket_address_new (self->path);
      g_autoptr (GSocketConnection) live =
        g_socket_client_connect (probe, G_SOCKET_CONNECTABLE (existing), NULL, NULL);

      if (live)
        {
          g_warning ("IPC: %s is in use by another instance; niri transport disabled",
                     self->path);
          niri_destroy (self);
          return NULL;
        }
      g_unlink (self->path);
    }

  self->service = g_socket_service_new ();
  address = g_unix_socket_address_new (self->path);
  if (!g_socket_listener_add_address (G_SOCKET_LISTENER (self->service), address,
                                      G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_DEFAULT,
                                      NULL, NULL, &error))
    {
      g_warning ("IPC: cannot listen on %s: %s", self->path, error->message);
      g_object_unref (self->service);
      niri_destroy (self);
      return NULL;
    }

  g_chmod (self->path, 0600);
  refresh (self);

  g_signal_connect (self->service, "incoming", G_CALLBACK (on_incoming), self);
  g_socket_service_start (self->service);
  self->listener_id = meta_ipc_add_listener (ipc, on_event, self);

  {
    g_autofree char *dir = g_build_filename (g_get_user_config_dir (), "niri", "dms", NULL);
    g_autoptr (GFile) file = g_file_new_for_path (dir);

    self->config_monitor = g_file_monitor_directory (file, G_FILE_MONITOR_NONE, NULL, NULL);
    if (self->config_monitor)
      g_signal_connect (self->config_monitor, "changed",
                        G_CALLBACK (on_config_changed), self);
  }

  /* Shells that look for niri find us. */
  g_setenv ("NIRI_SOCKET", self->path, TRUE);
  g_message ("IPC: niri socket %s", self->path);

  if (import_env && !g_getenv ("MUTTER_IPC_SOCKET") && !g_getenv ("MUTTER_IPC_NIRI_SOCKET"))
    import_environment ();
  return self;
}

void
meta_ipc_niri_free (MetaIpcNiri *self)
{
  if (!self)
    return;

  meta_ipc_remove_listener (self->ipc, self->listener_id);
  g_clear_handle_id (&self->refresh_id, g_source_remove);
  g_clear_handle_id (&self->ack_id, g_source_remove);
  g_clear_object (&self->config_monitor);
  while (self->clients->len)
    client_close (g_ptr_array_index (self->clients, self->clients->len - 1));

  g_socket_service_stop (self->service);
  g_socket_listener_close (G_SOCKET_LISTENER (self->service));
  g_object_unref (self->service);
  g_unlink (self->path);
  g_unsetenv ("NIRI_SOCKET");
  niri_destroy (self);
}
