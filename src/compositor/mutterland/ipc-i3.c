/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/ipc-i3.h"

#include <gio/gunixsocketaddress.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <stdlib.h>
#include <string.h>

#include "meta/display.h"
#include "meta/meta-context.h"
#include "meta/meta-wayland-compositor.h"
#include "wayland/meta-wayland.h"

#define MAX_PAYLOAD (64 * 1024)
#define MAX_QUEUE   (1024 * 1024)
#define HEADER_LEN  14

/* Synthetic container ids sit at the top of the int32 range: waybar reads
 * "id" with asInt(), so they must fit, and window ids are small stamps. */
#define ID_ROOT    0x7fff0000
#define ID_OUTPUT  0x7ffe0000
#define ID_WS      0x7f000000

enum
{
  MSG_RUN_COMMAND = 0, MSG_GET_WORKSPACES, MSG_SUBSCRIBE, MSG_GET_OUTPUTS,
  MSG_GET_TREE, MSG_GET_MARKS, MSG_GET_BAR_CONFIG, MSG_GET_VERSION,
  MSG_GET_BINDING_MODES, MSG_GET_CONFIG, MSG_SEND_TICK, MSG_SYNC,
  MSG_GET_BINDING_STATE,
  MSG_GET_INPUTS = 100, MSG_GET_SEATS = 101,
};

enum { EV_WORKSPACE = 0, EV_OUTPUT, EV_MODE, EV_WINDOW, EV_BARCONFIG,
       EV_BINDING, EV_SHUTDOWN, EV_TICK };

static const char * const event_names[] = {
  "workspace", "output", "mode", "window", "barconfig_update", "binding",
  "shutdown", "tick",
};

struct _MetaIpcI3
{
  MetaIpc *ipc;
  GSocketService *service;
  char *path;
  guint listener_id;
  GPtrArray *clients;

  /* Mirror of the core's state, kept current by its events. */
  GHashTable *windows;     /* guint64* -> a{sv} */
  GHashTable *workspaces;  /* "output/index" -> a{sv} */
  GVariant *outputs;       /* aa{sv} */
  guint64 focus;
  char *focused_ws;
};

typedef struct
{
  int ref_count;
  MetaIpcI3 *owner;
  GSocketConnection *connection;
  GCancellable *cancellable;
  GString *in;
  GQueue *out;
  gsize out_bytes;
  gboolean writing;
  gboolean closed;
  guint32 subscribed;   /* bitmask of EV_* */
} Client;

static void read_more (Client *client);
static void pump (Client *client);

/* --- clients: framing and async output --------------------------------- */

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
  g_autoptr (GError) error = NULL;

  if (!g_output_stream_write_all_finish (G_OUTPUT_STREAM (source), result, NULL, &error))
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

/* Takes @json (g_malloc'd). */
static void
send_raw (Client  *client,
          guint32  type,
          char    *json,
          gsize    len)
{
  guint8 *data;
  guint32 len32;

  if (client->closed ||
      client->out_bytes + len + HEADER_LEN > MAX_QUEUE)
    {
      if (!client->closed)
        {
          g_warning ("IPC: dropping slow i3 client");
          client_close (client);
        }
      g_free (json);
      return;
    }

  data = g_malloc (HEADER_LEN + len);
  len32 = len;
  memcpy (data, "i3-ipc", 6);
  memcpy (data + 6, &len32, 4);
  memcpy (data + 10, &type, 4);
  memcpy (data + HEADER_LEN, json, len);
  g_free (json);

  g_queue_push_tail (client->out, g_bytes_new_take (data, HEADER_LEN + len));
  client->out_bytes += HEADER_LEN + len;
  pump (client);
}

/* Takes @node. */
static void
send_msg (Client   *client,
          guint32   type,
          JsonNode *node)
{
  g_autoptr (JsonGenerator) gen = json_generator_new ();
  gsize len;
  char *json;

  json_generator_set_root (gen, node);
  json_node_unref (node);
  json = json_generator_to_data (gen, &len);
  send_raw (client, type, json, len);
}

/* --- model -------------------------------------------------------------- */

static const char *
d_str (GVariant *d, const char *key)
{
  const char *s = NULL;

  g_variant_lookup (d, key, "&s", &s);
  return s ? s : "";
}

static guint32
d_u32 (GVariant *d, const char *key)
{
  guint32 v = 0;

  g_variant_lookup (d, key, "u", &v);
  return v;
}

static guint64
d_u64 (GVariant *d, const char *key)
{
  guint64 v = 0;

  g_variant_lookup (d, key, "t", &v);
  return v;
}

static gboolean
d_bool (GVariant *d, const char *key)
{
  gboolean v = FALSE;

  g_variant_lookup (d, key, "b", &v);
  return v;
}

static gint64
d_int (GVariant *d, const char *key)
{
  g_autoptr (GVariant) v = g_variant_lookup_value (d, key, NULL);

  if (!v)
    return 0;
  if (g_variant_is_of_type (v, G_VARIANT_TYPE_UINT32))
    return g_variant_get_uint32 (v);
  if (g_variant_is_of_type (v, G_VARIANT_TYPE_INT32))
    return g_variant_get_int32 (v);
  if (g_variant_is_of_type (v, G_VARIANT_TYPE_UINT64))
    return g_variant_get_uint64 (v);
  return 0;
}

static char *
ws_key (const char *output, guint index)
{
  return g_strdup_printf ("%s/%u", output, index);
}

static void
model_clear (MetaIpcI3 *self)
{
  g_hash_table_remove_all (self->windows);
  g_hash_table_remove_all (self->workspaces);
  g_clear_pointer (&self->outputs, g_variant_unref);
  self->focus = 0;
}

static void
model_add_window (MetaIpcI3 *self, GVariant *w)
{
  guint64 *id = g_new (guint64, 1);

  *id = d_u64 (w, "id");
  g_hash_table_replace (self->windows, id, g_variant_ref (w));
  if (d_bool (w, "focused"))
    self->focus = *id;
}

static void
model_add_workspace (MetaIpcI3 *self, GVariant *w)
{
  g_hash_table_replace (self->workspaces,
                        ws_key (d_str (w, "output"), d_u32 (w, "index")),
                        g_variant_ref (w));
  if (d_bool (w, "focused"))
    {
      g_free (self->focused_ws);
      self->focused_ws = ws_key (d_str (w, "output"), d_u32 (w, "index"));
    }
}

static void
model_load (MetaIpcI3 *self, GVariant *state)
{
  g_autoptr (GVariant) windows = g_variant_get_child_value (state, 1);
  g_autoptr (GVariant) workspaces = g_variant_get_child_value (state, 2);
  GVariantIter it;
  GVariant *child;

  model_clear (self);
  g_variant_iter_init (&it, windows);
  while ((child = g_variant_iter_next_value (&it)))
    {
      model_add_window (self, child);
      g_variant_unref (child);
    }
  g_variant_iter_init (&it, workspaces);
  while ((child = g_variant_iter_next_value (&it)))
    {
      model_add_workspace (self, child);
      g_variant_unref (child);
    }
  self->outputs = g_variant_get_child_value (state, 3);
}

/* Fresh state; also flushes pending core events into the model first. */
static void
refresh (MetaIpcI3 *self)
{
  GVariant *r = meta_ipc_call (self->ipc, "GetState", NULL, NULL);

  if (r)
    g_variant_unref (g_variant_ref_sink (r));
}

/* --- JSON building ------------------------------------------------------ */

static void
set_rect (JsonObject *o, const char *key, GVariant *rect)
{
  JsonObject *r = json_object_new ();
  gint32 x = 0, y = 0, w = 0, h = 0;

  if (rect)
    g_variant_get (rect, "(iiii)", &x, &y, &w, &h);
  json_object_set_int_member (r, "x", x);
  json_object_set_int_member (r, "y", y);
  json_object_set_int_member (r, "width", w);
  json_object_set_int_member (r, "height", h);
  json_object_set_object_member (o, key, r);
}

static void
set_rect_of (JsonObject *o, const char *key, GVariant *dict, const char *field)
{
  g_autoptr (GVariant) rect = dict ? g_variant_lookup_value (dict, field, NULL) : NULL;

  set_rect (o, key, rect);
}

static void
set_empty_array (JsonObject *o, const char *key)
{
  json_object_set_array_member (o, key, json_array_new ());
}

static GVariant *
find_output (MetaIpcI3 *self, const char *id)
{
  GVariantIter it;
  GVariant *o;

  if (!self->outputs)
    return NULL;
  g_variant_iter_init (&it, self->outputs);
  while ((o = g_variant_iter_next_value (&it)))
    {
      if (g_str_equal (d_str (o, "id"), id))
        return o; /* caller unrefs */
      g_variant_unref (o);
    }
  return NULL;
}

static gboolean
layout_off (MetaIpcI3 *self)
{
  GHashTableIter it;
  gpointer k, v;

  g_hash_table_iter_init (&it, self->workspaces);
  while (g_hash_table_iter_next (&it, &k, &v))
    return *d_str (v, "output") == '\0';
  return TRUE;
}

/* Output (id) the workspace @ws lives on. Without a layout all workspaces
 * are one global set, shown on the first output. */
static const char *
ws_output_id (GVariant *ws)
{
  const char *o = d_str (ws, "output");

  return *o ? o : "1";
}

static char *
ws_name (GVariant *ws)
{
  return g_strdup_printf ("%u", d_u32 (ws, "index"));
}

static gboolean
ws_urgent (MetaIpcI3 *self, GVariant *ws)
{
  GHashTableIter it;
  gpointer k, v;
  gboolean off = layout_off (self);
  guint idx = d_u32 (ws, "index");

  g_hash_table_iter_init (&it, self->windows);
  while (g_hash_table_iter_next (&it, &k, &v))
    {
      if (d_bool (v, "urgent") && d_u32 (v, "workspace") == idx &&
          (off || g_str_equal (d_str (v, "output"), d_str (ws, "output"))))
        return TRUE;
    }
  return FALSE;
}

static JsonObject *
workspace_object (MetaIpcI3 *self, GVariant *ws)
{
  JsonObject *o = json_object_new ();
  g_autofree char *name = ws_name (ws);
  g_autoptr (GVariant) out = find_output (self, ws_output_id (ws));
  guint idx = d_u32 (ws, "index");

  json_object_set_int_member (o, "id", ID_WS + (out ? d_u32 (out, "index") : 0) * 1000 + idx);
  json_object_set_string_member (o, "type", "workspace");
  json_object_set_int_member (o, "num", idx);
  json_object_set_string_member (o, "name", name);
  json_object_set_boolean_member (o, "visible", d_bool (ws, "active"));
  json_object_set_boolean_member (o, "focused", d_bool (ws, "focused"));
  json_object_set_boolean_member (o, "urgent", ws_urgent (self, ws));
  set_rect_of (o, "rect", out, "geometry");
  json_object_set_string_member (o, "output", out ? d_str (out, "name") : "");
  json_object_set_string_member (o, "layout", "splith");
  json_object_set_string_member (o, "orientation", "horizontal");
  json_object_set_null_member (o, "representation");
  return o;
}

static int
cmp_ws (gconstpointer a, gconstpointer b)
{
  GVariant *x = *(GVariant **) a, *y = *(GVariant **) b;
  int c = g_strcmp0 (ws_output_id (x), ws_output_id (y));

  return c ? c : (int) d_u32 (x, "index") - (int) d_u32 (y, "index");
}

/* Workspaces sorted by (output, index); entries are borrowed. */
static GPtrArray *
sorted_workspaces (MetaIpcI3 *self)
{
  GPtrArray *a = g_ptr_array_new ();
  GHashTableIter it;
  gpointer k, v;

  g_hash_table_iter_init (&it, self->workspaces);
  while (g_hash_table_iter_next (&it, &k, &v))
    g_ptr_array_add (a, v);
  g_ptr_array_sort (a, cmp_ws);
  return a;
}

static JsonObject *
window_object (MetaIpcI3 *self, GVariant *w, gboolean on_active_ws)
{
  JsonObject *o = json_object_new ();
  guint64 id = d_u64 (w, "id");
  gboolean floating = d_bool (w, "floating");

  json_object_set_int_member (o, "id", id);
  json_object_set_string_member (o, "type", floating ? "floating_con" : "con");
  json_object_set_string_member (o, "name", d_str (w, "title"));
  json_object_set_string_member (o, "app_id", d_str (w, "app_id"));
  json_object_set_int_member (o, "pid", d_int (w, "pid"));
  json_object_set_boolean_member (o, "focused", id == self->focus);
  json_object_set_boolean_member (o, "urgent", d_bool (w, "urgent"));
  json_object_set_boolean_member (o, "visible", on_active_ws && !d_bool (w, "minimized"));
  json_object_set_boolean_member (o, "sticky", FALSE);
  json_object_set_int_member (o, "fullscreen_mode", d_bool (w, "fullscreen") ? 1 : 0);
  json_object_set_string_member (o, "layout", "none");
  json_object_set_string_member (o, "orientation", "none");
  json_object_set_string_member (o, "border", "none");
  json_object_set_int_member (o, "current_border_width", 0);
  json_object_set_string_member (o, "shell", "xdg_shell");
  json_object_set_null_member (o, "percent");
  set_rect_of (o, "rect", w, "geometry");
  set_rect_of (o, "window_rect", w, "geometry");
  set_rect_of (o, "deco_rect", NULL, "");
  set_rect_of (o, "geometry", NULL, "");
  set_empty_array (o, "nodes");
  set_empty_array (o, "floating_nodes");
  set_empty_array (o, "focus");
  set_empty_array (o, "marks");
  return o;
}

static GVariant *
workspace_of_window (MetaIpcI3 *self, GVariant *w)
{
  g_autofree char *key = NULL;
  const char *out = layout_off (self) ? "" : d_str (w, "output");

  key = ws_key (out, d_u32 (w, "workspace"));
  return g_hash_table_lookup (self->workspaces, key);
}

static JsonObject *
workspace_node (MetaIpcI3 *self, GVariant *ws)
{
  JsonObject *o = workspace_object (self, ws);
  JsonArray *nodes = json_array_new (), *floating = json_array_new (),
            *focus = json_array_new ();
  GHashTableIter it;
  gpointer k, v;
  gboolean active = d_bool (ws, "active");
  gboolean off = layout_off (self);
  guint idx = d_u32 (ws, "index");
  gboolean has_focused = FALSE;

  g_hash_table_iter_init (&it, self->windows);
  while (g_hash_table_iter_next (&it, &k, &v))
    {
      JsonObject *c;

      if (d_u32 (v, "workspace") != idx ||
          (!off && !g_str_equal (d_str (v, "output"), d_str (ws, "output"))))
        continue;

      c = window_object (self, v, active);
      if (d_u64 (v, "id") == self->focus)
        {
          json_array_add_int_element (focus, d_u64 (v, "id")); /* focused first */
          has_focused = TRUE;
        }
      json_array_add_object_element (d_bool (v, "floating") ? floating : nodes, c);
    }

  if (!has_focused && json_array_get_length (nodes) > 0)
    json_array_add_int_element (focus, json_object_get_int_member (
        json_array_get_object_element (nodes, 0), "id"));

  json_object_set_array_member (o, "nodes", nodes);
  json_object_set_array_member (o, "floating_nodes", floating);
  json_object_set_array_member (o, "focus", focus);
  return o;
}

static JsonObject *
output_object (MetaIpcI3 *self, GVariant *out)
{
  JsonObject *o = json_object_new ();
  JsonObject *mode = json_object_new ();
  g_autoptr (GVariant) rect = g_variant_lookup_value (out, "geometry", NULL);
  gint32 x, y, w, h;
  g_autofree char *cur = g_strdup_printf ("%u", d_u32 (out, "active_workspace"));

  g_variant_get (rect, "(iiii)", &x, &y, &w, &h);
  json_object_set_string_member (o, "name", d_str (out, "name"));
  json_object_set_boolean_member (o, "active", TRUE);
  json_object_set_boolean_member (o, "primary", d_u32 (out, "index") == 1);
  set_rect (o, "rect", rect);
  json_object_set_string_member (o, "current_workspace", cur);
  json_object_set_string_member (o, "make", "unknown");
  json_object_set_string_member (o, "model", "unknown");
  json_object_set_string_member (o, "serial", "unknown");
  json_object_set_double_member (o, "scale", 1.0);
  json_object_set_string_member (o, "transform", "normal");
  json_object_set_boolean_member (o, "focused", d_bool (out, "focused"));
  json_object_set_boolean_member (o, "dpms", TRUE);
  json_object_set_boolean_member (o, "power", TRUE);
  json_object_set_int_member (mode, "width", w);
  json_object_set_int_member (mode, "height", h);
  json_object_set_int_member (mode, "refresh", 60000);
  json_object_set_object_member (o, "current_mode", mode);
  set_empty_array (o, "modes");
  return o;
}

static JsonNode *
build_get_workspaces (MetaIpcI3 *self)
{
  JsonArray *a = json_array_new ();
  g_autoptr (GPtrArray) list = sorted_workspaces (self);
  guint i;

  for (i = 0; i < list->len; i++)
    json_array_add_object_element (a, workspace_object (self, g_ptr_array_index (list, i)));
  return json_node_init_array (json_node_alloc (), a);
}

static JsonNode *
build_get_outputs (MetaIpcI3 *self)
{
  JsonArray *a = json_array_new ();
  GVariantIter it;
  GVariant *o;

  if (self->outputs)
    {
      g_variant_iter_init (&it, self->outputs);
      while ((o = g_variant_iter_next_value (&it)))
        {
          json_array_add_object_element (a, output_object (self, o));
          g_variant_unref (o);
        }
    }
  return json_node_init_array (json_node_alloc (), a);
}

static JsonNode *
build_get_tree (MetaIpcI3 *self)
{
  JsonObject *root = json_object_new ();
  JsonArray *outs = json_array_new (), *root_focus = json_array_new ();
  g_autoptr (GPtrArray) list = sorted_workspaces (self);
  GVariantIter it;
  GVariant *out;
  gint32 x1 = 0, y1 = 0, x2 = 0, y2 = 0;

  if (self->outputs)
    {
      g_variant_iter_init (&it, self->outputs);
      while ((out = g_variant_iter_next_value (&it)))
        {
          JsonObject *o = output_object (self, out);
          JsonArray *nodes = json_array_new (), *focus = json_array_new ();
          g_autoptr (GVariant) rect = g_variant_lookup_value (out, "geometry", NULL);
          gint32 x, y, w, h;
          guint i;

          g_variant_get (rect, "(iiii)", &x, &y, &w, &h);
          x1 = MIN (x1, x); y1 = MIN (y1, y);
          x2 = MAX (x2, x + w); y2 = MAX (y2, y + h);

          for (i = 0; i < list->len; i++)
            {
              GVariant *ws = g_ptr_array_index (list, i);
              JsonObject *node;

              /* Keep the output's own sort: list is sorted by output id. */
              if (!g_str_equal (ws_output_id (ws), d_str (out, "id")))
                continue;
              node = workspace_node (self, ws);
              if (d_bool (ws, "active"))
                json_array_add_int_element (focus, json_object_get_int_member (node, "id"));
              json_array_add_object_element (nodes, node);
            }

          json_object_set_int_member (o, "id", ID_OUTPUT + d_u32 (out, "index"));
          json_object_set_string_member (o, "type", "output");
          json_object_set_string_member (o, "layout", "output");
          json_object_set_string_member (o, "orientation", "none");
          json_object_set_boolean_member (o, "urgent", FALSE);
          json_object_set_array_member (o, "nodes", nodes);
          set_empty_array (o, "floating_nodes");
          json_object_set_array_member (o, "focus", focus);
          if (d_bool (out, "focused"))
            json_array_add_int_element (root_focus, ID_OUTPUT + d_u32 (out, "index"));
          json_array_add_object_element (outs, o);
          g_variant_unref (out);
        }
    }

  json_object_set_int_member (root, "id", ID_ROOT);
  json_object_set_string_member (root, "type", "root");
  json_object_set_string_member (root, "name", "root");
  json_object_set_string_member (root, "layout", "splith");
  json_object_set_string_member (root, "orientation", "horizontal");
  json_object_set_boolean_member (root, "focused", FALSE);
  json_object_set_boolean_member (root, "urgent", FALSE);
  {
    JsonObject *r = json_object_new ();

    json_object_set_int_member (r, "x", x1);
    json_object_set_int_member (r, "y", y1);
    json_object_set_int_member (r, "width", x2 - x1);
    json_object_set_int_member (r, "height", y2 - y1);
    json_object_set_object_member (root, "rect", r);
  }
  json_object_set_array_member (root, "nodes", outs);
  set_empty_array (root, "floating_nodes");
  json_object_set_array_member (root, "focus", root_focus);
  return json_node_init_object (json_node_alloc (), root);
}

/* --- commands ----------------------------------------------------------- */

/* Runs a core method; returns NULL or an error message (static/owned by
 * @error). */
static gboolean
core_call (MetaIpcI3 *self,
           const char *method,
           GVariant   *params,
           GError    **error)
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

static char *
unquote (const char *s)
{
  char *t = g_strstrip (g_strdup (s));
  gsize n = strlen (t);

  if (n >= 2 && (t[0] == '"' || t[0] == '\'') && t[n - 1] == t[0])
    {
      char *u = g_strndup (t + 1, n - 2);

      g_free (t);
      return u;
    }
  return t;
}

/* A bar click can't say which output it came from (`workspace "2"`), and
 * names repeat across outputs. The pointer is on the clicked bar's monitor,
 * so that is the output the switch applies to. */
static char *
pointer_output (MetaIpcI3 *self)
{
  MetaDisplay *display = meta_plugin_get_display (meta_ipc_get_plugin (self->ipc));

  if (layout_off (self))
    return g_strdup ("");
  return g_strdup_printf ("%d", meta_display_get_current_monitor (display) + 1);
}

/* Executes one command; returns TRUE or sets @error. */
static gboolean
run_one (MetaIpcI3 *self,
         guint64    con_id,
         const char *cmd,
         GError   **error)
{
  g_autofree char *c = g_strstrip (g_strdup (cmd));
  guint64 target = con_id ? con_id : self->focus;

  if (g_str_has_prefix (c, "workspace ") || g_str_equal (c, "workspace"))
    {
      g_autofree char *arg = g_strdup (c + strlen ("workspace"));
      g_autofree char *name = NULL;
      char *p;

      /* Skip flags (--no-auto-back-and-forth) and the "number" keyword. */
      arg = g_strstrip (arg);
      while (g_str_has_prefix (arg, "--"))
        {
          p = strchr (arg, ' ');
          if (!p)
            break;
          memmove (arg, p + 1, strlen (p));
          arg = g_strstrip (arg);
        }
      if (g_str_has_prefix (arg, "number "))
        memmove (arg, arg + 7, strlen (arg + 7) + 1);

      name = unquote (arg);
      if (g_str_equal (name, "next") || g_str_equal (name, "next_on_output"))
        return core_call (self, "Dispatch", g_variant_new ("(s)", "workspaceNext"), error);
      if (g_str_equal (name, "prev") || g_str_equal (name, "prev_on_output") ||
          g_str_equal (name, "previous"))
        return core_call (self, "Dispatch", g_variant_new ("(s)", "workspacePrevious"), error);
      if (g_ascii_isdigit (name[0]) && atoi (name) > 0)
        {
          g_autofree char *output = pointer_output (self);

          return core_call (self, "SwitchWorkspace",
                            g_variant_new ("(su)", output, (guint32) atoi (name)), error);
        }
      g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_NOT_FOUND,
                   "No workspace named \"%s\"", name);
      return FALSE;
    }

  if (g_str_equal (c, "focus"))
    {
      if (!target)
        goto no_target;
      return core_call (self, "FocusWindow", g_variant_new ("(t)", target), error);
    }
  if (g_str_equal (c, "focus left") || g_str_equal (c, "focus right") ||
      g_str_equal (c, "focus up") || g_str_equal (c, "focus down"))
    {
      const char *dir = c + 6;
      const char *cmdname = g_str_equal (dir, "left") ? "focusWindowLeft" :
                            g_str_equal (dir, "right") ? "focusWindowRight" :
                            g_str_equal (dir, "up") ? "focusWindowTop" :
                            "focusWindowBottom";

      return core_call (self, "Dispatch", g_variant_new ("(s)", cmdname), error);
    }
  if (g_str_equal (c, "kill"))
    {
      if (!target)
        goto no_target;
      return core_call (self, "CloseWindow", g_variant_new ("(t)", target), error);
    }
  if (g_str_has_prefix (c, "fullscreen"))
    return core_call (self, "Dispatch", g_variant_new ("(s)", "toggleFullscreen"), error);
  if (g_str_has_prefix (c, "floating"))
    return core_call (self, "Dispatch", g_variant_new ("(s)", "toggleFloating"), error);
  if (g_str_has_prefix (c, "move container to workspace") ||
      g_str_has_prefix (c, "move window to workspace"))
    {
      const char *rest = strstr (c, "workspace") + strlen ("workspace");
      g_autofree char *arg = g_strstrip (g_strdup (rest));
      g_autofree char *name = NULL;

      if (g_str_has_prefix (arg, "number "))
        memmove (arg, arg + 7, strlen (arg + 7) + 1);
      name = unquote (arg);
      if (!target)
        goto no_target;
      if (!g_ascii_isdigit (name[0]) || atoi (name) <= 0)
        {
          g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_NOT_FOUND,
                       "No workspace named \"%s\"", name);
          return FALSE;
        }
      return core_call (self, "MoveWindowToWorkspace",
                        g_variant_new ("(tsub)", target, "", (guint32) atoi (name), FALSE),
                        error);
    }
  if (g_str_has_prefix (c, "exec "))
    return core_call (self, "Dispatch", g_variant_new ("(s)", c), error);
  if (g_str_equal (c, "exit"))
    return core_call (self, "Quit", NULL, error);
  /* All monitors only: Mutter has one power state. */
  if (g_str_equal (c, "output * dpms on") || g_str_equal (c, "output * dpms off"))
    return core_call (self, "SetMonitorPower",
                      g_variant_new ("(b)", g_str_has_suffix (c, " on")), error);
  if (g_str_equal (c, "reload"))
    return core_call (self, "ReloadConfig", NULL, error);

  g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_INVALID_ARGS,
               "Unsupported command: %s", c);
  return FALSE;

no_target:
  g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_NOT_FOUND, "No such window");
  return FALSE;
}

static JsonNode *
run_command (MetaIpcI3 *self,
             const char *payload)
{
  JsonArray *results = json_array_new ();
  g_auto (GStrv) parts = g_strsplit (payload, ";", -1);
  int i;

  for (i = 0; parts[i]; i++)
    {
      g_autoptr (GError) error = NULL;
      JsonObject *r = json_object_new ();
      char *cmd = g_strstrip (parts[i]);
      guint64 con_id = 0;
      gboolean ok;

      if (*cmd == '\0')
        {
          json_object_unref (r);
          continue;
        }

      if (*cmd == '[')
        {
          char *end = strchr (cmd, ']');
          char *id = strstr (cmd, "con_id=");

          if (!end)
            {
              json_object_set_boolean_member (r, "success", FALSE);
              json_object_set_string_member (r, "error", "Unterminated criteria");
              json_array_add_object_element (results, r);
              continue;
            }
          if (id && id < end)
            con_id = g_ascii_strtoull (id + 7, NULL, 10);
          cmd = end + 1;
        }

      ok = run_one (self, con_id, cmd, &error);
      json_object_set_boolean_member (r, "success", ok);
      if (!ok)
        json_object_set_string_member (r, "error", error->message);
      json_array_add_object_element (results, r);
    }

  return json_node_init_array (json_node_alloc (), results);
}

/* --- requests ----------------------------------------------------------- */

static JsonNode *
success_node (gboolean ok)
{
  JsonObject *o = json_object_new ();

  json_object_set_boolean_member (o, "success", ok);
  return json_node_init_object (json_node_alloc (), o);
}

static JsonNode *
empty_array_node (void)
{
  return json_node_init_array (json_node_alloc (), json_array_new ());
}

static gboolean
subscribe (Client *client, const char *payload)
{
  g_autoptr (JsonParser) parser = json_parser_new ();
  JsonNode *root;
  JsonArray *a;
  guint i, j;
  guint32 mask = 0;

  if (!json_parser_load_from_data (parser, payload, -1, NULL) ||
      !(root = json_parser_get_root (parser)) || !JSON_NODE_HOLDS_ARRAY (root))
    return FALSE;

  a = json_node_get_array (root);
  for (i = 0; i < json_array_get_length (a); i++)
    {
      const char *name = json_array_get_string_element (a, i);
      gboolean found = FALSE;

      for (j = 0; name && j < G_N_ELEMENTS (event_names); j++)
        if (g_str_equal (name, event_names[j]))
          {
            mask |= 1u << j;
            found = TRUE;
          }
      if (!found)
        return FALSE;
    }

  client->subscribed |= mask;
  return TRUE;
}

static JsonNode *
version_node (void)
{
  JsonObject *o = json_object_new ();

  json_object_set_int_member (o, "major", 1);
  json_object_set_int_member (o, "minor", 9);
  json_object_set_int_member (o, "patch", 0);
  json_object_set_string_member (o, "human_readable", "1.9.0 (mutterland)");
  json_object_set_string_member (o, "loaded_config_file_name", "");
  return json_node_init_object (json_node_alloc (), o);
}

static JsonNode *
string_array_node (const char *first)
{
  JsonArray *a = json_array_new ();

  if (first)
    json_array_add_string_element (a, first);
  return json_node_init_array (json_node_alloc (), a);
}

static JsonNode *
seats_node (void)
{
  JsonArray *a = json_array_new ();
  JsonObject *o = json_object_new ();

  json_object_set_string_member (o, "name", "seat0");
  json_object_set_int_member (o, "capabilities", 0);
  json_object_set_int_member (o, "focus", 0);
  set_empty_array (o, "devices");
  json_array_add_object_element (a, o);
  return json_node_init_array (json_node_alloc (), a);
}

static JsonNode *
object_node (const char *key, const char *value)
{
  JsonObject *o = json_object_new ();

  json_object_set_string_member (o, key, value);
  return json_node_init_object (json_node_alloc (), o);
}

static void
handle_request (Client     *client,
                guint32     type,
                const char *payload)
{
  MetaIpcI3 *self = client->owner;
  JsonNode *reply;

  if (type != MSG_SUBSCRIBE)
    refresh (self);

  switch (type)
    {
    case MSG_RUN_COMMAND:
      reply = run_command (self, payload);
      break;
    case MSG_GET_WORKSPACES:
      reply = build_get_workspaces (self);
      break;
    case MSG_SUBSCRIBE:
      {
        /* waybar compares this byte for byte with sway's reply. */
        gboolean ok = subscribe (client, payload);
        const char *text = ok ? "{\"success\": true}" : "{\"success\": false}";

        send_raw (client, type, g_strdup (text), strlen (text));
        return;
      }
    case MSG_GET_OUTPUTS:
      reply = build_get_outputs (self);
      break;
    case MSG_GET_TREE:
      reply = build_get_tree (self);
      break;
    case MSG_GET_VERSION:
      reply = version_node ();
      break;
    case MSG_GET_BINDING_MODES:
      reply = string_array_node ("default");
      break;
    case MSG_GET_BINDING_STATE:
      reply = object_node ("name", "default");
      break;
    case MSG_GET_CONFIG:
      reply = object_node ("config", "");
      break;
    case MSG_GET_SEATS:
      reply = seats_node ();
      break;
    case MSG_SEND_TICK:
    case MSG_SYNC:
      reply = success_node (TRUE);
      break;
    case MSG_GET_MARKS:
    case MSG_GET_BAR_CONFIG:
    case MSG_GET_INPUTS:
    default:
      reply = empty_array_node ();
      break;
    }

  send_msg (client, type, reply);
}

static void
on_read (GObject      *source,
         GAsyncResult *result,
         gpointer      user_data)
{
  Client *client = user_data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GBytes) bytes =
    g_input_stream_read_bytes_finish (G_INPUT_STREAM (source), result, &error);

  if (!bytes || g_bytes_get_size (bytes) == 0 || client->closed)
    {
      client_close (client);
      client_unref (client);
      return;
    }

  g_string_append_len (client->in, g_bytes_get_data (bytes, NULL),
                       g_bytes_get_size (bytes));

  while (!client->closed && client->in->len >= HEADER_LEN)
    {
      guint32 len, type;
      g_autofree char *payload = NULL;

      if (memcmp (client->in->str, "i3-ipc", 6) != 0)
        {
          g_warning ("IPC: bad i3 magic; closing");
          client_close (client);
          break;
        }

      memcpy (&len, client->in->str + 6, 4);
      memcpy (&type, client->in->str + 10, 4);
      if (len > MAX_PAYLOAD)
        {
          g_warning ("IPC: i3 payload too large; closing");
          client_close (client);
          break;
        }
      if (client->in->len < HEADER_LEN + len)
        break;

      payload = g_strndup (client->in->str + HEADER_LEN, len);
      g_string_erase (client->in, 0, HEADER_LEN + len);
      handle_request (client, type, payload);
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

/* --- events ------------------------------------------------------------- */

static void
broadcast (MetaIpcI3 *self,
           int        ev,
           JsonNode  *node)
{
  g_autoptr (GPtrArray) copy = g_ptr_array_copy (self->clients, NULL, NULL);
  guint i;

  for (i = 0; i < copy->len; i++)
    {
      Client *client = g_ptr_array_index (copy, i);

      if (client->closed || !(client->subscribed & (1u << ev)))
        continue;
      send_msg (client, 0x80000000u | ev, json_node_copy (node));
    }

  json_node_unref (node);
}

static void
window_event (MetaIpcI3 *self,
              const char *change,
              GVariant   *w)
{
  JsonObject *o = json_object_new ();
  GVariant *ws = workspace_of_window (self, w);

  json_object_set_string_member (o, "change", change);
  json_object_set_object_member (o, "container",
                                 window_object (self, w, ws && d_bool (ws, "active")));
  broadcast (self, EV_WINDOW, json_node_init_object (json_node_alloc (), o));
}

static void
workspace_event (MetaIpcI3 *self,
                 const char *change,
                 GVariant   *current,
                 GVariant   *old)
{
  JsonObject *o = json_object_new ();
  JsonObject *cur = current ? workspace_node (self, current) : NULL;
  JsonObject *prev = old ? workspace_node (self, old) : NULL;

  json_object_set_string_member (o, "change", change);
  if (cur)
    json_object_set_object_member (o, "current", cur);
  else
    json_object_set_null_member (o, "current");
  if (prev)
    {
      /* The old one is no longer the focused/visible one. */
      json_object_set_boolean_member (prev, "focused", FALSE);
      json_object_set_boolean_member (prev, "visible", FALSE);
      json_object_set_object_member (o, "old", prev);
    }
  else
    json_object_set_null_member (o, "old");
  broadcast (self, EV_WORKSPACE, json_node_init_object (json_node_alloc (), o));
}

static gboolean
has_key (GVariant *d, const char *key)
{
  g_autoptr (GVariant) v = g_variant_lookup_value (d, key, NULL);

  return v != NULL;
}

static GVariant *
merge_dict (GVariant *old, GVariant *changed)
{
  GVariantDict dict;
  GVariantIter it;
  const char *key;
  GVariant *value;

  g_variant_dict_init (&dict, old);
  g_variant_iter_init (&it, changed);
  while (g_variant_iter_next (&it, "{&sv}", &key, &value))
    {
      g_variant_dict_insert_value (&dict, key, value);
      g_variant_unref (value);
    }
  return g_variant_ref_sink (g_variant_dict_end (&dict));
}

static void
on_event (MetaIpc    *ipc,
          const char *name,
          GVariant   *params,
          gpointer    user_data)
{
  MetaIpcI3 *self = user_data;
  g_autoptr (GVariant) arg = g_variant_get_child_value (params, 1);

  if (g_str_equal (name, "WindowOpened"))
    {
      GVariant *w;

      model_add_window (self, arg);
      w = g_hash_table_lookup (self->windows, (guint64[]) { d_u64 (arg, "id") });
      if (w)
        window_event (self, "new", w);
    }
  else if (g_str_equal (name, "WindowClosed"))
    {
      guint64 id = g_variant_get_uint64 (arg);
      GVariant *w = g_hash_table_lookup (self->windows, &id);

      if (w)
        {
          g_variant_ref (w);
          if (self->focus == id)
            self->focus = 0;
          window_event (self, "close", w);
          g_hash_table_remove (self->windows, &id);
          g_variant_unref (w);
        }
    }
  else if (g_str_equal (name, "WindowChanged"))
    {
      g_autoptr (GVariant) changed = g_variant_get_child_value (params, 2);
      guint64 id = g_variant_get_uint64 (arg);
      GVariant *old = g_hash_table_lookup (self->windows, &id);
      g_autoptr (GVariant) merged = NULL;

      if (old)
        {
          guint64 *key = g_new (guint64, 1);
          const char *change = NULL;
          GVariant *stored;

          *key = id;
          merged = merge_dict (old, changed);
          g_hash_table_replace (self->windows, key, g_variant_ref (merged));
          stored = g_hash_table_lookup (self->windows, &id);

          if (has_key (changed, "title") ||
              has_key (changed, "app_id"))
            change = "title";
          else if (has_key (changed, "fullscreen"))
            change = "fullscreen_mode";
          else if (has_key (changed, "floating"))
            change = "floating";
          else if (has_key (changed, "workspace") ||
                   has_key (changed, "output"))
            change = "move";
          else if (has_key (changed, "urgent"))
            change = "urgent";

          if (change)
            window_event (self, change, stored);
        }
    }
  else if (g_str_equal (name, "FocusChanged"))
    {
      guint64 id = g_variant_get_uint64 (arg);
      GVariant *w;

      self->focus = id;
      w = id ? g_hash_table_lookup (self->windows, &id) : NULL;
      if (w)
        window_event (self, "focus", w);
    }
  else if (g_str_equal (name, "WorkspaceChanged"))
    {
      g_autofree char *key = ws_key (d_str (arg, "output"), d_u32 (arg, "index"));
      GVariant *old = g_hash_table_lookup (self->workspaces, key);
      gboolean was_focused = old && d_bool (old, "focused");
      gboolean was_active = old && d_bool (old, "active");

      if (d_bool (arg, "removed"))
        {
          if (old)
            {
              g_variant_ref (old);
              workspace_event (self, "empty", old, NULL);
              g_hash_table_remove (self->workspaces, key);
              g_variant_unref (old);
            }
          return;
        }

      {
        g_autofree char *prev_key = g_strdup (self->focused_ws);
        GVariant *prev = prev_key ? g_hash_table_lookup (self->workspaces, prev_key) : NULL;
        GVariant *cur;

        if (prev)
          g_variant_ref (prev);
        model_add_workspace (self, arg);
        cur = g_hash_table_lookup (self->workspaces, key);

        if (!old)
          workspace_event (self, "init", cur, NULL);
        if ((d_bool (arg, "focused") && !was_focused) ||
            (d_bool (arg, "active") && !was_active))
          {
            /* Not a switch if this *is* the previously focused one. */
            if (!(prev && g_str_equal (prev_key, key)))
              workspace_event (self, "focus", cur, prev);
          }
        g_clear_pointer (&prev, g_variant_unref);
      }
    }
  else if (g_str_equal (name, "OutputsChanged"))
    {
      g_clear_pointer (&self->outputs, g_variant_unref);
      self->outputs = g_variant_ref (arg);
      {
        JsonObject *o = json_object_new ();

        json_object_set_string_member (o, "change", "unspecified");
        broadcast (self, EV_OUTPUT, json_node_init_object (json_node_alloc (), o));
      }
    }
}

/* --- connections -------------------------------------------------------- */

static gboolean
on_incoming (GSocketService    *service,
             GSocketConnection *connection,
             GObject           *source,
             gpointer           user_data)
{
  MetaIpcI3 *self = user_data;
  GSocket *socket = g_socket_connection_get_socket (connection);
  g_autoptr (GCredentials) peer = g_socket_get_credentials (socket, NULL);
  g_autoptr (GCredentials) me = g_credentials_new ();
  Client *client;

  if (!peer || !g_credentials_is_same_user (peer, me, NULL))
    {
      g_warning ("IPC: rejected i3 socket peer with a different uid");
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
  const char *override = g_getenv ("MUTTER_IPC_I3_SOCKET");
  MetaDisplay *mdisplay = meta_plugin_get_display (meta_ipc_get_plugin (ipc));
  MetaWaylandCompositor *wl =
    meta_context_get_wayland_compositor (meta_display_get_context (mdisplay));
  const char *display = wl ? meta_wayland_get_wayland_display_name (wl) : NULL;
  g_autofree char *name = NULL;

  if (override && *override)
    return g_strdup (override);

  if (!display || !*display)
    display = g_getenv ("WAYLAND_DISPLAY");

  name = g_strdup_printf ("mutterland-i3-%s.sock", display && *display ? display : "wayland-0");
  return g_build_filename (g_get_user_runtime_dir (), name, NULL);
}

static void
import_environment (void)
{
  char *argv[] = { (char *) "dbus-update-activation-environment",
                   (char *) "--systemd", (char *) "SWAYSOCK", (char *) "I3SOCK", NULL };
  g_autoptr (GError) error = NULL;

  if (!g_spawn_async (NULL, argv, NULL,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                      G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, NULL, &error))
    g_message ("IPC: not importing SWAYSOCK into the session: %s", error->message);
}

static void
i3_destroy (MetaIpcI3 *self)
{
  g_hash_table_unref (self->windows);
  g_hash_table_unref (self->workspaces);
  g_clear_pointer (&self->outputs, g_variant_unref);
  g_ptr_array_unref (self->clients);
  g_free (self->focused_ws);
  g_free (self->path);
  g_free (self);
}

MetaIpcI3 *
meta_ipc_i3_new (MetaIpc  *ipc,
                 gboolean  import_env)
{
  MetaIpcI3 *self = g_new0 (MetaIpcI3, 1);
  g_autoptr (GError) error = NULL;
  g_autoptr (GSocketAddress) address = NULL;
  GVariant *state;
  struct stat st;

  self->ipc = ipc;
  self->path = socket_path (ipc);
  self->clients = g_ptr_array_new ();
  self->windows = g_hash_table_new_full (g_int64_hash, g_int64_equal, g_free,
                                         (GDestroyNotify) g_variant_unref);
  self->workspaces = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                            (GDestroyNotify) g_variant_unref);

  /* Same rules as the JSON socket: replace a stale socket, never a live one
   * or a non-socket. */
  if (g_lstat (self->path, &st) == 0)
    {
      g_autoptr (GSocketClient) probe = g_socket_client_new ();
      g_autoptr (GSocketAddress) existing = g_unix_socket_address_new (self->path);
      g_autoptr (GSocketConnection) live = NULL;

      if (S_ISSOCK (st.st_mode))
        {
          if ((live = g_socket_client_connect (probe, G_SOCKET_CONNECTABLE (existing),
                                               NULL, NULL)))
            {
              g_warning ("IPC: %s is in use by another instance; i3 transport disabled",
                         self->path);
              i3_destroy (self);
              return NULL;
            }
          g_unlink (self->path);
        }
    }

  self->service = g_socket_service_new ();
  address = g_unix_socket_address_new (self->path);
  if (!g_socket_listener_add_address (G_SOCKET_LISTENER (self->service), address,
                                      G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_DEFAULT,
                                      NULL, NULL, &error))
    {
      g_warning ("IPC: cannot listen on %s: %s", self->path, error->message);
      g_object_unref (self->service);
      i3_destroy (self);
      return NULL;
    }

  g_chmod (self->path, 0600);

  state = meta_ipc_call (ipc, "GetState", NULL, NULL);
  if (state)
    {
      g_variant_ref_sink (state);
      model_load (self, state);
      g_variant_unref (state);
    }

  g_signal_connect (self->service, "incoming", G_CALLBACK (on_incoming), self);
  g_socket_service_start (self->service);
  self->listener_id = meta_ipc_add_listener (ipc, on_event, self);

  /* Tools that look for sway or i3 find us. */
  g_setenv ("SWAYSOCK", self->path, TRUE);
  g_setenv ("I3SOCK", self->path, TRUE);
  g_message ("IPC: i3/sway socket %s", self->path);

  if (import_env && !g_getenv ("MUTTER_IPC_SOCKET") && !g_getenv ("MUTTER_IPC_I3_SOCKET"))
    import_environment ();
  return self;
}

void
meta_ipc_i3_free (MetaIpcI3 *self)
{
  if (!self)
    return;

  meta_ipc_remove_listener (self->ipc, self->listener_id);
  while (self->clients->len)
    client_close (g_ptr_array_index (self->clients, self->clients->len - 1));

  g_socket_service_stop (self->service);
  g_socket_listener_close (G_SOCKET_LISTENER (self->service));
  g_object_unref (self->service);
  g_unlink (self->path);
  g_unsetenv ("SWAYSOCK");
  g_unsetenv ("I3SOCK");
  i3_destroy (self);
}
