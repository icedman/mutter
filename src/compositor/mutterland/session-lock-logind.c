/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * logind integration for ext-session-lock (agents/SESSION-LOCK.md §3.5):
 *
 *  - Session.SetLockedHint follows the lock state.
 *  - Session.Lock (loginctl lock-session) starts the configured locker.
 *    Session.Unlock is deliberately ignored: only the lock client can
 *    unlock, a dead locker never unlocks the session.
 *  - Before sleep a delay inhibitor is held; on PrepareForSleep(true) the
 *    locker is started and the inhibitor is released once the lock is
 *    in place.
 *
 * The locker command comes from $MUTTER_SESSION_LOCK_COMMAND or
 * "session_lock": { "command": "swaylock" } in the plugin config (parsed
 * like a shell command line, no shell). Without one only the locked hint is
 * maintained.
 */

#include "config.h"

#include "compositor/mutterland/session-lock-private.h"

#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <json-glib/json-glib.h>
#include <unistd.h>

#include "compositor/mutterland/plugin-config.h"
#include "meta/display.h"
#include "meta/meta-context.h"
#include "meta/meta-wayland-compositor.h"
#include "wayland/meta-wayland.h"

#define LOGIND_NAME "org.freedesktop.login1"
#define LOGIND_MANAGER_PATH "/org/freedesktop/login1"
#define LOGIND_MANAGER_IFACE "org.freedesktop.login1.Manager"
#define LOGIND_SESSION_IFACE "org.freedesktop.login1.Session"

struct _MetaSessionLockLogind
{
  MetaSessionLock *lock;
  MetaPlugin *plugin;
  GStrv locker_argv;
  GPid locker_pid;
  guint locker_watch_id;

  GCancellable *cancellable;
  GDBusConnection *connection;
  char *session_path;
  guint sleep_sub_id;
  guint lock_sub_id;

  int inhibit_fd;
  gboolean inhibit_pending;
  gboolean sleeping;
  gboolean locked;
};

static GStrv
load_locker_argv (void)
{
  const char *env = g_getenv ("MUTTER_SESSION_LOCK_COMMAND");
  g_autofree char *command = NULL;
  g_autoptr (GError) error = NULL;
  GStrv argv = NULL;

  if (env && *env)
    {
      command = g_strdup (env);
    }
  else
    {
      g_autoptr (JsonParser) parser = meta_plugin_config_load ();
      JsonObject *root, *section;

      if (parser)
        {
          root = json_node_get_object (json_parser_get_root (parser));
          if (json_object_has_member (root, "session_lock") &&
              JSON_NODE_HOLDS_OBJECT (json_object_get_member (root, "session_lock")))
            {
              section = json_object_get_object_member (root, "session_lock");
              command = g_strdup (json_object_get_string_member_with_default (section,
                                                                              "command",
                                                                              NULL));
            }
        }
    }

  if (!command || !*command)
    return NULL;

  if (!g_shell_parse_argv (command, NULL, &argv, &error))
    {
      g_warning ("session lock: invalid locker command '%s': %s",
                 command, error->message);
      return NULL;
    }

  return argv;
}

static void
on_locker_exited (GPid     pid,
                  int      status,
                  gpointer user_data)
{
  MetaSessionLockLogind *self = user_data;

  g_spawn_close_pid (pid);
  self->locker_pid = 0;
  self->locker_watch_id = 0;
}

static void
spawn_locker (MetaSessionLockLogind *self)
{
  MetaContext *context;
  MetaWaylandCompositor *wl;
  g_autoptr (GError) error = NULL;
  g_auto (GStrv) envp = NULL;
  const char *name;

  /* Nothing to do if already locked or a locker is already starting. */
  if (!self->locker_argv || self->locker_pid != 0 ||
      meta_session_lock_is_locked (self->lock))
    return;

  context = meta_display_get_context (meta_plugin_get_display (self->plugin));
  wl = meta_context_get_wayland_compositor (context);
  name = wl ? meta_wayland_get_wayland_display_name (wl) : NULL;
  envp = g_get_environ ();
  if (name && *name)
    envp = g_environ_setenv (envp, "WAYLAND_DISPLAY", name, TRUE);

  if (!g_spawn_async (NULL, self->locker_argv, envp,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD |
                      G_SPAWN_CLOEXEC_PIPES | G_SPAWN_STDIN_FROM_DEV_NULL,
                      NULL, NULL, &self->locker_pid, &error))
    {
      g_warning ("session lock: failed to run '%s': %s",
                 self->locker_argv[0], error->message);
      self->locker_pid = 0;
      return;
    }

  self->locker_watch_id = g_child_watch_add (self->locker_pid,
                                             on_locker_exited, self);
}

/* ---- Sleep delay inhibitor -------------------------------------------- */

static void
release_inhibitor (MetaSessionLockLogind *self)
{
  if (self->inhibit_fd >= 0)
    {
      close (self->inhibit_fd);
      self->inhibit_fd = -1;
    }
}

static void
on_inhibit_reply (GObject      *source,
                  GAsyncResult *result,
                  gpointer      user_data)
{
  MetaSessionLockLogind *self;
  g_autoptr (GError) error = NULL;
  g_autoptr (GUnixFDList) fd_list = NULL;
  g_autoptr (GVariant) reply = NULL;
  int index;

  reply = g_dbus_connection_call_with_unix_fd_list_finish (G_DBUS_CONNECTION (source),
                                                           &fd_list, result,
                                                           &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = user_data;
  self->inhibit_pending = FALSE;

  if (!reply)
    {
      g_warning ("session lock: sleep inhibitor failed: %s", error->message);
      return;
    }

  g_variant_get (reply, "(h)", &index);
  self->inhibit_fd = g_unix_fd_list_get (fd_list, index, &error);
  if (self->inhibit_fd < 0)
    {
      g_warning ("session lock: sleep inhibitor fd: %s", error->message);
      return;
    }

  /* Went to sleep or got locked while the call was in flight. */
  if (self->locked && self->sleeping)
    release_inhibitor (self);
}

static void
take_inhibitor (MetaSessionLockLogind *self)
{
  if (!self->locker_argv || !self->connection ||
      self->inhibit_fd >= 0 || self->inhibit_pending)
    return;

  self->inhibit_pending = TRUE;
  g_dbus_connection_call_with_unix_fd_list (self->connection,
                                            LOGIND_NAME, LOGIND_MANAGER_PATH,
                                            LOGIND_MANAGER_IFACE, "Inhibit",
                                            g_variant_new ("(ssss)", "sleep",
                                                           "Mutter session lock",
                                                           "Lock the screen before sleep",
                                                           "delay"),
                                            G_VARIANT_TYPE ("(h)"),
                                            G_DBUS_CALL_FLAGS_NONE, -1,
                                            NULL, self->cancellable,
                                            on_inhibit_reply, self);
}

static void
on_prepare_for_sleep (GDBusConnection *connection,
                      const char      *sender,
                      const char      *path,
                      const char      *iface,
                      const char      *signal,
                      GVariant        *parameters,
                      gpointer         user_data)
{
  MetaSessionLockLogind *self = user_data;
  gboolean start;

  g_variant_get (parameters, "(b)", &start);
  self->sleeping = start;

  if (start)
    {
      if (self->locked)
        release_inhibitor (self);
      else
        spawn_locker (self); /* the inhibitor goes once "locked" is sent */
    }
  else
    {
      take_inhibitor (self);
    }
}

static void
on_session_lock_signal (GDBusConnection *connection,
                        const char      *sender,
                        const char      *path,
                        const char      *iface,
                        const char      *signal,
                        GVariant        *parameters,
                        gpointer         user_data)
{
  spawn_locker (user_data);
}

/* ---- Setup ------------------------------------------------------------- */

static void
on_session_path (GObject      *source,
                 GAsyncResult *result,
                 gpointer      user_data)
{
  MetaSessionLockLogind *self;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) reply = NULL;
  const char *path;

  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result,
                                         &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = user_data;
  if (!reply)
    {
      g_warning ("session lock: cannot find the logind session: %s",
                 error->message);
      return;
    }

  g_variant_get (reply, "(&o)", &path);
  self->session_path = g_strdup (path);

  self->lock_sub_id =
    g_dbus_connection_signal_subscribe (self->connection, LOGIND_NAME,
                                        LOGIND_SESSION_IFACE, "Lock",
                                        self->session_path, NULL,
                                        G_DBUS_SIGNAL_FLAGS_NONE,
                                        on_session_lock_signal, self, NULL);

  /* A lock that happened before the session path was known. */
  if (self->locked)
    meta_session_lock_logind_set_locked (self, TRUE);
}

static void
on_bus (GObject      *source,
        GAsyncResult *result,
        gpointer      user_data)
{
  MetaSessionLockLogind *self;
  g_autoptr (GError) error = NULL;
  GDBusConnection *connection;

  connection = g_bus_get_finish (result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = user_data;
  if (!connection)
    {
      g_warning ("session lock: no system bus: %s", error->message);
      return;
    }

  self->connection = connection;
  self->sleep_sub_id =
    g_dbus_connection_signal_subscribe (connection, LOGIND_NAME,
                                        LOGIND_MANAGER_IFACE,
                                        "PrepareForSleep",
                                        LOGIND_MANAGER_PATH, NULL,
                                        G_DBUS_SIGNAL_FLAGS_NONE,
                                        on_prepare_for_sleep, self, NULL);

  g_dbus_connection_call (connection, LOGIND_NAME, LOGIND_MANAGER_PATH,
                          LOGIND_MANAGER_IFACE, "GetSessionByPID",
                          g_variant_new ("(u)", (guint32) getpid ()),
                          G_VARIANT_TYPE ("(o)"), G_DBUS_CALL_FLAGS_NONE, -1,
                          self->cancellable, on_session_path, self);

  take_inhibitor (self);
}

void
meta_session_lock_logind_set_locked (MetaSessionLockLogind *self,
                                     gboolean               locked)
{
  if (!self)
    return;

  self->locked = locked;

  if (locked && self->sleeping)
    release_inhibitor (self);

  if (!self->connection || !self->session_path)
    return;

  g_dbus_connection_call (self->connection, LOGIND_NAME, self->session_path,
                          LOGIND_SESSION_IFACE, "SetLockedHint",
                          g_variant_new ("(b)", locked), NULL,
                          G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

MetaSessionLockLogind *
meta_session_lock_logind_new (MetaSessionLock *lock,
                              MetaPlugin      *plugin)
{
  MetaSessionLockLogind *self = g_new0 (MetaSessionLockLogind, 1);

  self->lock = lock;
  self->plugin = plugin;
  self->inhibit_fd = -1;
  self->locker_argv = load_locker_argv ();
  self->cancellable = g_cancellable_new ();

  g_bus_get (G_BUS_TYPE_SYSTEM, self->cancellable, on_bus, self);
  return self;
}

void
meta_session_lock_logind_free (MetaSessionLockLogind *self)
{
  if (!self)
    return;

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);

  if (self->connection)
    {
      if (self->sleep_sub_id)
        g_dbus_connection_signal_unsubscribe (self->connection, self->sleep_sub_id);
      if (self->lock_sub_id)
        g_dbus_connection_signal_unsubscribe (self->connection, self->lock_sub_id);
    }
  g_clear_object (&self->connection);

  release_inhibitor (self);
  if (self->locker_watch_id)
    g_source_remove (self->locker_watch_id);
  g_clear_pointer (&self->locker_argv, g_strfreev);
  g_clear_pointer (&self->session_path, g_free);
  g_free (self);
}
