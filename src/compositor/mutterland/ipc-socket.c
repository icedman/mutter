/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */


#include "config.h"

#include "compositor/mutterland/ipc-socket.h"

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

struct _MetaIpcSocket
{
  MetaIpc *ipc;
  GSocketService *service;
  char *path;
  guint listener_id;
  GPtrArray *clients;
};

typedef struct
{
  int ref_count;
  MetaIpcSocket *owner;
  GSocketConnection *connection;
  GCancellable *cancellable;
  GString *in;
  GQueue *out;       /* GBytes */
  gsize out_bytes;
  gboolean writing;
  gboolean subscribed;
  gboolean closed;
  gboolean eof;      /* peer shut down its write side */
} Client;

static void read_more (Client *client);
static void pump (Client *client);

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

/* --- output ------------------------------------------------------------- */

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
      /* One-shot request (`echo ... | socat`): done once the reply is out. */
      if (client->eof && !client->subscribed && g_queue_is_empty (client->out))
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

/* Takes @node; sends it as one line. */
static void
send_node (Client   *client,
           JsonNode *node)
{
  g_autoptr (JsonGenerator) gen = json_generator_new ();
  gsize len;
  char *data;

  json_generator_set_root (gen, node);
  json_node_unref (node);
  data = json_generator_to_data (gen, &len);

  if (client->closed)
    {
      g_free (data);
      return;
    }

  /* A subscriber that can't keep up is dropped, never allowed to stall us
   * or grow without bound. */
  if (client->out_bytes + len + 1 > MAX_QUEUE)
    {
      g_warning ("IPC: dropping slow socket client");
      g_free (data);
      client_close (client);
      return;
    }

  data = g_realloc (data, len + 1);
  data[len] = '\n';
  g_queue_push_tail (client->out, g_bytes_new_take (data, len + 1));
  client->out_bytes += len + 1;
  pump (client);
}

/* --- request handling --------------------------------------------------- */

/* The elements of tuple @params after the leading serial, as a JSON array. */
static JsonNode *
tail_to_array (GVariant *params)
{
  JsonArray *array = json_array_new ();
  gsize i, n = g_variant_n_children (params);

  for (i = 1; i < n; i++)
    {
      g_autoptr (GVariant) child = g_variant_get_child_value (params, i);

      json_array_add_element (array, json_gvariant_serialize (child));
    }

  return json_node_init_array (json_node_alloc (), array);
}

static JsonNode *
event_node (const char *name,
            GVariant   *params)
{
  JsonObject *obj = json_object_new ();
  g_autoptr (GVariant) serial = g_variant_get_child_value (params, 0);

  json_object_set_string_member (obj, "event", name);
  json_object_set_int_member (obj, "serial", g_variant_get_uint64 (serial));
  json_object_set_member (obj, "data", tail_to_array (params));
  return json_node_init_object (json_node_alloc (), obj);
}

static void
reply (Client     *client,
       JsonNode   *id,
       const char *key,
       JsonNode   *value)
{
  JsonObject *obj = json_object_new ();

  if (id)
    json_object_set_member (obj, "id", json_node_copy (id));
  json_object_set_member (obj, key, value);
  send_node (client, json_node_init_object (json_node_alloc (), obj));
}

static void
reply_error (Client     *client,
             JsonNode   *id,
             const char *code,
             const char *message)
{
  JsonObject *err = json_object_new ();

  json_object_set_string_member (err, "code", code);
  json_object_set_string_member (err, "message", message);
  reply (client, id, "err", json_node_init_object (json_node_alloc (), err));
}

static void
handle_line (Client     *client,
             const char *line)
{
  g_autoptr (JsonParser) parser = json_parser_new ();
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) params = NULL;
  g_autoptr (GVariant) result = NULL;
  JsonNode *root, *id = NULL, *pnode = NULL;
  JsonObject *obj;
  const char *method, *sig;

  if (!json_parser_load_from_data (parser, line, -1, &error))
    {
      reply_error (client, NULL, "InvalidArgs", error->message);
      return;
    }

  root = json_parser_get_root (parser);
  if (!root || !JSON_NODE_HOLDS_OBJECT (root))
    {
      reply_error (client, NULL, "InvalidArgs", "Request must be a JSON object");
      return;
    }

  obj = json_node_get_object (root);
  id = json_object_get_member (obj, "id");
  method = json_object_get_string_member_with_default (obj, "method", NULL);
  pnode = json_object_get_member (obj, "params");

  if (!method)
    {
      reply_error (client, id, "InvalidArgs", "Missing \"method\"");
      return;
    }

  if (g_str_equal (method, "Subscribe"))
    {
      /* GetState flushes pending events first, so the State event below and
       * the feed after it join up exactly (same recipe as D-Bus). */
      GVariant *state = meta_ipc_call (client->owner->ipc, "GetState", NULL, NULL);
      JsonNode *event;

      if (!state)
        {
          reply_error (client, id, "Failed", "Cannot read state");
          return;
        }
      reply (client, id, "ok", json_node_init_array (json_node_alloc (), json_array_new ()));
      g_variant_ref_sink (state);
      event = event_node ("State", state);
      g_variant_unref (state);
      client->subscribed = TRUE;
      send_node (client, event);
      return;
    }

  sig = meta_ipc_method_signature (method);
  if (pnode && sig)
    {
      params = json_gvariant_deserialize (pnode, sig, &error);
      if (!params)
        {
          reply_error (client, id, "InvalidArgs", error->message);
          return;
        }
      g_variant_ref_sink (params);
    }

  g_clear_error (&error);
  result = meta_ipc_call (client->owner->ipc, method, params, &error);
  if (!result)
    {
      reply_error (client, id, meta_ipc_error_name (error),
                   error->message);
      return;
    }

  g_variant_ref_sink (result);
  reply (client, id, "ok", json_gvariant_serialize (result));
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
  char *nl;

  if (!bytes || client->closed)
    {
      client_close (client);
      client_unref (client);
      return;
    }

  if (g_bytes_get_size (bytes) == 0)
    {
      /* Half-close: keep a subscriber's feed going and let a one-shot
       * request's reply drain before closing. */
      client->eof = TRUE;
      if (!client->subscribed && !client->writing && g_queue_is_empty (client->out))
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
      g_warning ("IPC: socket request line too long; closing");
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

/* --- events ------------------------------------------------------------- */

static void
on_event (MetaIpc    *ipc,
          const char *name,
          GVariant   *params,
          gpointer    user_data)
{
  MetaIpcSocket *self = user_data;
  g_autoptr (GPtrArray) copy = g_ptr_array_copy (self->clients, NULL, NULL);
  JsonNode *event = NULL;
  guint i;

  for (i = 0; i < copy->len; i++)
    {
      Client *client = g_ptr_array_index (copy, i);

      if (!client->subscribed || client->closed)
        continue;
      if (!event)
        event = event_node (name, params);
      send_node (client, json_node_copy (event));
    }

  g_clear_pointer (&event, json_node_unref);
}

/* --- connections -------------------------------------------------------- */

static gboolean
peer_is_us (GSocketConnection *connection)
{
  GSocket *socket = g_socket_connection_get_socket (connection);
  g_autoptr (GCredentials) peer = g_socket_get_credentials (socket, NULL);
  g_autoptr (GCredentials) me = g_credentials_new ();

  return peer && g_credentials_is_same_user (peer, me, NULL);
}

static gboolean
on_incoming (GSocketService    *service,
             GSocketConnection *connection,
             GObject           *source,
             gpointer           user_data)
{
  MetaIpcSocket *self = user_data;
  Client *client;

  if (!peer_is_us (connection))
    {
      g_warning ("IPC: rejected socket peer with a different uid");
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
  const char *override = g_getenv ("MUTTER_IPC_SOCKET");
  const char *runtime = g_get_user_runtime_dir ();
  /* Ask the compositor; the environment may still name a parent session's
   * display when running nested. */
  MetaDisplay *mdisplay = meta_plugin_get_display (meta_ipc_get_plugin (ipc));
  MetaWaylandCompositor *wl =
    meta_context_get_wayland_compositor (meta_display_get_context (mdisplay));
  const char *display = wl ? meta_wayland_get_wayland_display_name (wl) : NULL;
  g_autofree char *name = NULL;

  if (!display || !*display)
    display = g_getenv ("WAYLAND_DISPLAY");

  if (override && *override)
    return g_strdup (override);

  name = g_strdup_printf ("mutterland-%s.sock", display && *display ? display : "wayland-0");
  return g_build_filename (runtime, name, NULL);
}

/* Make the variable visible to what we did not spawn: systemd user services
 * and D-Bus-activated apps (what niri does for NIRI_SOCKET). Fire and forget;
 * the tool is absent on some systems, which is fine. */
static void
import_environment (void)
{
  char *argv[] = { (char *) "dbus-update-activation-environment",
                   (char *) "--systemd", (char *) "MUTTERLAND_SOCKET", NULL };
  g_autoptr (GError) error = NULL;

  if (!g_spawn_async (NULL, argv, NULL,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                      G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, NULL, &error))
    g_message ("IPC: not importing MUTTERLAND_SOCKET into the session: %s",
               error->message);
}

MetaIpcSocket *
meta_ipc_socket_new (MetaIpc  *ipc,
                     gboolean  import_env)
{
  MetaIpcSocket *self = g_new0 (MetaIpcSocket, 1);
  g_autoptr (GError) error = NULL;
  g_autoptr (GSocketAddress) address = NULL;
  struct stat st;

  self->ipc = ipc;
  self->path = socket_path (ipc);
  self->clients = g_ptr_array_new ();

  /* A stale socket from a crashed instance is replaced; a live one belongs
   * to another instance and is left alone. Anything that isn't a socket is
   * never touched. */
  if (g_lstat (self->path, &st) == 0)
    {
      g_autoptr (GSocketClient) probe = g_socket_client_new ();
      g_autoptr (GSocketAddress) existing = g_unix_socket_address_new (self->path);
      g_autoptr (GSocketConnection) live = NULL;

      if (!S_ISSOCK (st.st_mode))
        live = NULL;
      else if ((live = g_socket_client_connect (probe, G_SOCKET_CONNECTABLE (existing),
                                                NULL, NULL)))
        {
          g_warning ("IPC: %s is in use by another instance; socket transport disabled",
                     self->path);
          g_ptr_array_unref (self->clients);
          g_free (self->path);
          g_free (self);
          return NULL;
        }
      else if (S_ISSOCK (st.st_mode))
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
      g_ptr_array_unref (self->clients);
      g_free (self->path);
      g_free (self);
      return NULL;
    }

  g_chmod (self->path, 0600);
  g_signal_connect (self->service, "incoming", G_CALLBACK (on_incoming), self);
  g_socket_service_start (self->service);
  self->listener_id = meta_ipc_add_listener (ipc, on_event, self);

  /* Clients we launch find us without guessing the name. */
  g_setenv ("MUTTERLAND_SOCKET", self->path, TRUE);
  g_message ("IPC: socket %s", self->path);

  /* Not for tests or nested runs: MUTTER_IPC_SOCKET means "private". */
  if (import_env && !g_getenv ("MUTTER_IPC_SOCKET"))
    import_environment ();
  return self;
}

void
meta_ipc_socket_free (MetaIpcSocket *self)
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
  g_unsetenv ("MUTTERLAND_SOCKET");
  g_ptr_array_unref (self->clients);
  g_free (self->path);
  g_free (self);
}
