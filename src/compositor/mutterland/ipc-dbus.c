/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/ipc-dbus.h"

#define DEFAULT_BUS_NAME "org.mutterland.Compositor"
#define OBJECT_PATH "/org/mutterland/Compositor"
#define INTERFACE_NAME "org.mutterland.Compositor1"

/* Keep in sync with agents/IPC.md §3.4 and the method table in ipc-core.c. */
static const char introspection_xml[] =
  "<node>"
  "  <interface name='" INTERFACE_NAME "'>"
  "    <method name='GetState'>"
  "      <arg type='t' name='serial' direction='out'/>"
  "      <arg type='aa{sv}' name='windows' direction='out'/>"
  "      <arg type='aa{sv}' name='workspaces' direction='out'/>"
  "      <arg type='aa{sv}' name='outputs' direction='out'/>"
  "    </method>"
  "    <method name='Dispatch'>"
  "      <arg type='s' name='command' direction='in'/>"
  "    </method>"
  "    <method name='FocusWindow'>"
  "      <arg type='t' name='id' direction='in'/>"
  "    </method>"
  "    <method name='CloseWindow'>"
  "      <arg type='t' name='id' direction='in'/>"
  "    </method>"
  "    <method name='QuitApp'>"
  "      <arg type='s' name='app_id' direction='in'/>"
  "    </method>"
  "    <method name='SwitchWorkspace'>"
  "      <arg type='s' name='output' direction='in'/>"
  "      <arg type='u' name='index' direction='in'/>"
  "    </method>"
  "    <method name='MoveWindowToWorkspace'>"
  "      <arg type='t' name='id' direction='in'/>"
  "      <arg type='s' name='output' direction='in'/>"
  "      <arg type='u' name='index' direction='in'/>"
  "      <arg type='b' name='follow' direction='in'/>"
  "    </method>"
  "    <method name='SetWindowGeometry'>"
  "      <arg type='t' name='id' direction='in'/>"
  "      <arg type='(iiii)' name='rect' direction='in'/>"
  "    </method>"
  "    <method name='SetWindowFloating'>"
  "      <arg type='t' name='id' direction='in'/>"
  "      <arg type='b' name='floating' direction='in'/>"
  "    </method>"
  "    <method name='ReloadConfig'/>"
  "    <signal name='ConfigReloaded'>"
  "      <arg type='t' name='serial'/>"
  "      <arg type='b' name='ok'/>"
  "    </signal>"
  "    <signal name='WindowOpened'>"
  "      <arg type='t' name='serial'/>"
  "      <arg type='a{sv}' name='window'/>"
  "    </signal>"
  "    <signal name='WindowChanged'>"
  "      <arg type='t' name='serial'/>"
  "      <arg type='t' name='id'/>"
  "      <arg type='a{sv}' name='changed'/>"
  "    </signal>"
  "    <signal name='WindowClosed'>"
  "      <arg type='t' name='serial'/>"
  "      <arg type='t' name='id'/>"
  "    </signal>"
  "    <signal name='FocusChanged'>"
  "      <arg type='t' name='serial'/>"
  "      <arg type='t' name='id'/>"
  "    </signal>"
  "    <signal name='WorkspaceChanged'>"
  "      <arg type='t' name='serial'/>"
  "      <arg type='a{sv}' name='workspace'/>"
  "    </signal>"
  "    <signal name='OutputsChanged'>"
  "      <arg type='t' name='serial'/>"
  "      <arg type='aa{sv}' name='outputs'/>"
  "    </signal>"
  "    <property name='Version' type='u' access='read'/>"
  "    <property name='Serial' type='t' access='read'/>"
  "    <property name='Features' type='as' access='read'/>"
  "    <property name='ExecAllowed' type='b' access='read'/>"
  "    <property name='Locked' type='b' access='read'/>"
  "  </interface>"
  "</node>";

static const GDBusErrorEntry error_entries[] = {
  { META_IPC_ERROR_NOT_FOUND,    "org.mutterland.Error.NotFound" },
  { META_IPC_ERROR_INVALID_ARGS, "org.mutterland.Error.InvalidArgs" },
  { META_IPC_ERROR_DISABLED,     "org.mutterland.Error.Disabled" },
  { META_IPC_ERROR_NOT_FLOATING, "org.mutterland.Error.NotFloating" },
  { META_IPC_ERROR_DENIED,       "org.mutterland.Error.Denied" },
  { META_IPC_ERROR_FAILED,       "org.mutterland.Error.Failed" },
};

struct _MetaIpcDbus
{
  MetaIpc *ipc;
  GDBusNodeInfo *node_info;
  guint owner_id;
  guint registration_id;
  guint listener_id;
  GDBusConnection *connection; /* NULL until the bus is acquired */
};

static void
handle_method_call (GDBusConnection       *connection,
                    const char            *sender,
                    const char            *object_path,
                    const char            *interface_name,
                    const char            *method_name,
                    GVariant              *parameters,
                    GDBusMethodInvocation *invocation,
                    gpointer               user_data)
{
  MetaIpcDbus *self = user_data;
  g_autoptr (GError) error = NULL;
  GVariant *result;

  result = meta_ipc_call (self->ipc, method_name, parameters, &error);
  if (!result)
    {
      g_dbus_method_invocation_return_gerror (invocation, error);
      return;
    }

  g_dbus_method_invocation_return_value (invocation, result);
}

static GVariant *
handle_get_property (GDBusConnection  *connection,
                     const char       *sender,
                     const char       *object_path,
                     const char       *interface_name,
                     const char       *property_name,
                     GError          **error,
                     gpointer          user_data)
{
  MetaIpcDbus *self = user_data;
  GVariant *value = meta_ipc_get_property (self->ipc, property_name);

  if (!value)
    g_set_error (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
                 "No property '%s'", property_name);
  return value;
}

static const GDBusInterfaceVTable vtable = {
  .method_call = handle_method_call,
  .get_property = handle_get_property,
};

static void
on_event (MetaIpc    *ipc,
          const char *name,
          GVariant   *params,
          gpointer    user_data)
{
  MetaIpcDbus *self = user_data;
  g_autoptr (GError) error = NULL;

  if (!self->connection)
    return;

  /* emit_signal consumes a floating ref; @params is owned by the core. */
  if (!g_dbus_connection_emit_signal (self->connection, NULL, OBJECT_PATH,
                                      INTERFACE_NAME, name,
                                      g_variant_ref (params), &error))
    g_warning ("IPC: failed to emit %s: %s", name, error->message);
}

static void
on_bus_acquired (GDBusConnection *connection,
                 const char      *name,
                 gpointer         user_data)
{
  MetaIpcDbus *self = user_data;
  g_autoptr (GError) error = NULL;

  self->registration_id =
    g_dbus_connection_register_object (connection, OBJECT_PATH,
                                       self->node_info->interfaces[0],
                                       &vtable, self, NULL, &error);
  if (!self->registration_id)
    {
      g_warning ("IPC: failed to export %s: %s", OBJECT_PATH, error->message);
      return;
    }

  self->connection = connection;
}

static void
on_name_acquired (GDBusConnection *connection,
                  const char      *name,
                  gpointer         user_data)
{
  g_message ("IPC: D-Bus name %s acquired", name);
}

static void
on_name_lost (GDBusConnection *connection,
              const char      *name,
              gpointer         user_data)
{
  /* Another instance (e.g. the host session) owns it, or no bus: not fatal. */
  g_message ("IPC: D-Bus name %s not available, transport idle", name);
}

MetaIpcDbus *
meta_ipc_dbus_new (MetaIpc *ipc)
{
  static gsize quark_volatile = 0;
  MetaIpcDbus *self = g_new0 (MetaIpcDbus, 1);
  const char *name = g_getenv ("MUTTER_IPC_DBUS_NAME");
  g_autoptr (GError) error = NULL;

  /* Same string as G_DEFINE_QUARK in ipc-core.c, so this maps
   * META_IPC_ERROR codes to org.mutterland.Error.* names. */
  g_dbus_error_register_error_domain ("meta-ipc-error-quark", &quark_volatile,
                                      error_entries, G_N_ELEMENTS (error_entries));

  self->ipc = ipc;
  self->node_info = g_dbus_node_info_new_for_xml (introspection_xml, &error);
  if (!self->node_info)
    {
      g_warning ("IPC: bad introspection data: %s", error->message);
      g_free (self);
      return NULL;
    }

  self->listener_id = meta_ipc_add_listener (ipc, on_event, self);
  self->owner_id = g_bus_own_name (G_BUS_TYPE_SESSION,
                                   name && *name ? name : DEFAULT_BUS_NAME,
                                   G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,
                                   on_bus_acquired, on_name_acquired,
                                   on_name_lost, self, NULL);
  return self;
}

void
meta_ipc_dbus_free (MetaIpcDbus *self)
{
  if (!self)
    return;

  meta_ipc_remove_listener (self->ipc, self->listener_id);
  g_bus_unown_name (self->owner_id);
  if (self->registration_id && self->connection)
    g_dbus_connection_unregister_object (self->connection, self->registration_id);
  g_dbus_node_info_unref (self->node_info);
  g_free (self);
}
