/*
 * org.gnome.Shell.Introspect for the default plugin. See introspect.h.
 */

#include "config.h"

#include <gio/gio.h>
#include <string.h>

#include "compositor/mutterland/introspect.h"
#include "meta/display.h"
#include "meta/window.h"

#define BUS_NAME "org.gnome.Shell.Introspect"
#define OBJECT_PATH "/org/gnome/Shell/Introspect"
#define INTERFACE_NAME "org.gnome.Shell.Introspect"
#define INTROSPECT_VERSION 3
#define SEAT "seat0"
#define EMIT_DELAY_MS 50

static const char introspection_xml[] =
  "<node>"
  "  <interface name='org.gnome.Shell.Introspect'>"
  "    <signal name='RunningApplicationsChanged'/>"
  "    <signal name='WindowsChanged'/>"
  "    <method name='GetRunningApplications'>"
  "      <arg name='apps' direction='out' type='a{sa{sv}}'/>"
  "    </method>"
  "    <method name='GetWindows'>"
  "      <arg name='windows' direction='out' type='a{ta{sv}}'/>"
  "    </method>"
  "    <property name='AnimationsEnabled' type='b' access='read'/>"
  "    <property name='ScreenSize' type='(ii)' access='read'/>"
  "    <property name='version' type='u' access='read'/>"
  "  </interface>"
  "</node>";

/* Only the portal backends may enumerate windows. */
static const char *allowed_names[] = {
  "org.freedesktop.impl.portal.desktop.gnome",
  "org.freedesktop.impl.portal.desktop.gtk",
  NULL
};

struct _MetaIntrospect
{
  MetaDisplay *display;
  GDBusNodeInfo *node_info;
  GDBusConnection *connection; /* NULL until the bus is acquired */
  guint owner_id;
  guint registration_id;
  guint emit_id;
  gulong created_id;
  gulong focus_id;
};

static gboolean
is_eligible (MetaWindow *window)
{
  switch (meta_window_get_window_type (window))
    {
    case META_WINDOW_NORMAL:
    case META_WINDOW_DIALOG:
    case META_WINDOW_MODAL_DIALOG:
    case META_WINDOW_UTILITY:
      return TRUE;
    default:
      return FALSE;
    }
}

/* gnome-shell reports desktop file ids ("org.gnome.Nautilus.desktop"). */
static char *
get_app_id (MetaWindow *window)
{
  const char *id = meta_window_get_gtk_application_id (window);

  if (!id || !*id)
    id = meta_window_get_wm_class (window);
  if (!id || !*id)
    return NULL;

  if (g_str_has_suffix (id, ".desktop"))
    return g_strdup (id);

  return g_strconcat (id, ".desktop", NULL);
}

static gboolean
is_caller_allowed (MetaIntrospect *self,
                   const char     *sender)
{
  int i;

  if (g_strcmp0 (g_getenv ("MUTTERLAND_INTROSPECT_UNSAFE"), "1") == 0)
    return TRUE;

  for (i = 0; allowed_names[i]; i++)
    {
      g_autoptr (GVariant) reply = NULL;
      const char *owner;

      reply = g_dbus_connection_call_sync (self->connection,
                                           "org.freedesktop.DBus",
                                           "/org/freedesktop/DBus",
                                           "org.freedesktop.DBus",
                                           "GetNameOwner",
                                           g_variant_new ("(s)", allowed_names[i]),
                                           G_VARIANT_TYPE ("(s)"),
                                           G_DBUS_CALL_FLAGS_NONE,
                                           -1, NULL, NULL);
      if (!reply)
        continue;

      g_variant_get (reply, "(&s)", &owner);
      if (g_strcmp0 (owner, sender) == 0)
        return TRUE;
    }

  return FALSE;
}

static GVariant *
build_windows (MetaIntrospect *self)
{
  GVariantBuilder windows;
  GList *l, *list = meta_display_list_all_windows (self->display);

  g_variant_builder_init (&windows, G_VARIANT_TYPE ("a{ta{sv}}"));

  for (l = list; l; l = l->next)
    {
      MetaWindow *window = l->data;
      GVariantBuilder props;
      g_autofree char *app_id = NULL;
      const char *title, *wm_class;
      MtkRectangle rect;

      if (!is_eligible (window))
        continue;

      g_variant_builder_init (&props, G_VARIANT_TYPE_VARDICT);

      app_id = get_app_id (window);
      if (app_id)
        g_variant_builder_add (&props, "{sv}", "app-id",
                               g_variant_new_string (app_id));

      title = meta_window_get_title (window);
      if (title)
        g_variant_builder_add (&props, "{sv}", "title",
                               g_variant_new_string (title));

      wm_class = meta_window_get_wm_class (window);
      if (wm_class)
        g_variant_builder_add (&props, "{sv}", "wm-class",
                               g_variant_new_string (wm_class));

      meta_window_get_frame_rect (window, &rect);
      g_variant_builder_add (&props, "{sv}", "client-type",
                             g_variant_new_uint32 (meta_window_get_client_type (window)));
      g_variant_builder_add (&props, "{sv}", "is-hidden",
                             g_variant_new_boolean (meta_window_is_hidden (window)));
      g_variant_builder_add (&props, "{sv}", "has-focus",
                             g_variant_new_boolean (meta_window_has_focus (window)));
      g_variant_builder_add (&props, "{sv}", "width",
                             g_variant_new_uint32 (rect.width));
      g_variant_builder_add (&props, "{sv}", "height",
                             g_variant_new_uint32 (rect.height));

      g_variant_builder_add (&windows, "{ta{sv}}",
                             meta_window_get_id (window), &props);
    }

  g_list_free (list);
  return g_variant_builder_end (&windows);
}

static GVariant *
build_running_apps (MetaIntrospect *self)
{
  g_autoptr (GHashTable) apps = g_hash_table_new_full (g_str_hash, g_str_equal,
                                                       g_free, NULL);
  GVariantBuilder builder;
  GHashTableIter iter;
  gpointer key, value;
  GList *l, *list = meta_display_list_all_windows (self->display);

  for (l = list; l; l = l->next)
    {
      MetaWindow *window = l->data;
      g_autofree char *app_id = NULL;
      gboolean focused;

      if (!is_eligible (window))
        continue;

      app_id = get_app_id (window);
      if (!app_id)
        continue;

      focused = meta_window_has_focus (window) ||
                GPOINTER_TO_INT (g_hash_table_lookup (apps, app_id));
      g_hash_table_insert (apps, g_steal_pointer (&app_id),
                           GINT_TO_POINTER (focused));
    }
  g_list_free (list);

  g_variant_builder_init (&builder, G_VARIANT_TYPE ("a{sa{sv}}"));
  g_hash_table_iter_init (&iter, apps);
  while (g_hash_table_iter_next (&iter, &key, &value))
    {
      GVariantBuilder props;

      g_variant_builder_init (&props, G_VARIANT_TYPE_VARDICT);
      if (GPOINTER_TO_INT (value))
        {
          const char *seats[] = { SEAT, NULL };

          g_variant_builder_add (&props, "{sv}", "active-on-seats",
                                 g_variant_new_strv (seats, -1));
        }
      g_variant_builder_add (&builder, "{sa{sv}}", (const char *) key, &props);
    }

  return g_variant_builder_end (&builder);
}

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
  MetaIntrospect *self = user_data;

  if (!is_caller_allowed (self, sender))
    {
      g_dbus_method_invocation_return_error_literal (invocation, G_DBUS_ERROR,
                                                     G_DBUS_ERROR_ACCESS_DENIED,
                                                     "Permission denied");
      return;
    }

  if (g_str_equal (method_name, "GetWindows"))
    g_dbus_method_invocation_return_value (invocation,
                                           g_variant_new ("(@a{ta{sv}})",
                                                          build_windows (self)));
  else if (g_str_equal (method_name, "GetRunningApplications"))
    g_dbus_method_invocation_return_value (invocation,
                                           g_variant_new ("(@a{sa{sv}})",
                                                          build_running_apps (self)));
  else
    g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                           G_DBUS_ERROR_UNKNOWN_METHOD,
                                           "Unknown method %s", method_name);
}

static GVariant *
handle_get_property (GDBusConnection *connection,
                     const char      *sender,
                     const char      *object_path,
                     const char      *interface_name,
                     const char      *property_name,
                     GError         **error,
                     gpointer         user_data)
{
  MetaIntrospect *self = user_data;

  if (g_str_equal (property_name, "version"))
    return g_variant_new_uint32 (INTROSPECT_VERSION);

  /* gnome-shell turns animations off during casts; we have no such switch. */
  if (g_str_equal (property_name, "AnimationsEnabled"))
    return g_variant_new_boolean (FALSE);

  if (g_str_equal (property_name, "ScreenSize"))
    {
      int width, height;

      meta_display_get_size (self->display, &width, &height);
      return g_variant_new ("(ii)", width, height);
    }

  g_set_error (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
               "Unknown property %s", property_name);
  return NULL;
}

static const GDBusInterfaceVTable vtable = {
  handle_method_call,
  handle_get_property,
  NULL,
};

static gboolean
emit_changed (gpointer user_data)
{
  MetaIntrospect *self = user_data;

  self->emit_id = 0;

  if (self->connection)
    {
      g_dbus_connection_emit_signal (self->connection, NULL, OBJECT_PATH,
                                     INTERFACE_NAME, "WindowsChanged",
                                     NULL, NULL);
      g_dbus_connection_emit_signal (self->connection, NULL, OBJECT_PATH,
                                     INTERFACE_NAME, "RunningApplicationsChanged",
                                     NULL, NULL);
    }

  return G_SOURCE_REMOVE;
}

static void
queue_changed (MetaIntrospect *self)
{
  if (!self->emit_id)
    self->emit_id = g_timeout_add (EMIT_DELAY_MS, emit_changed, self);
}

static void
on_window_changed (MetaWindow *window,
                   gpointer    user_data)
{
  queue_changed (user_data);
}

static void
on_window_notify (MetaWindow *window,
                  GParamSpec *pspec,
                  gpointer    user_data)
{
  queue_changed (user_data);
}

static void
on_window_created (MetaDisplay *display,
                   MetaWindow  *window,
                   gpointer     user_data)
{
  MetaIntrospect *self = user_data;

  g_signal_connect (window, "unmanaged", G_CALLBACK (on_window_changed), self);
  g_signal_connect (window, "notify::title", G_CALLBACK (on_window_notify), self);
  g_signal_connect (window, "notify::wm-class", G_CALLBACK (on_window_notify), self);
  queue_changed (self);
}

static void
on_focus_window (MetaDisplay *display,
                 GParamSpec  *pspec,
                 gpointer     user_data)
{
  queue_changed (user_data);
}

static void
on_bus_acquired (GDBusConnection *connection,
                 const char      *name,
                 gpointer         user_data)
{
  MetaIntrospect *self = user_data;
  g_autoptr (GError) error = NULL;

  self->registration_id =
    g_dbus_connection_register_object (connection, OBJECT_PATH,
                                       self->node_info->interfaces[0],
                                       &vtable, self, NULL, &error);
  if (!self->registration_id)
    {
      g_warning ("Introspect: failed to export %s: %s", OBJECT_PATH,
                 error->message);
      return;
    }

  self->connection = connection;
}

static void
on_name_lost (GDBusConnection *connection,
              const char      *name,
              gpointer         user_data)
{
  /* Another shell (e.g. a host gnome-shell when nested) owns it: not fatal. */
  g_message ("Introspect: D-Bus name %s not available", name);
}

MetaIntrospect *
meta_introspect_new (MetaPlugin *plugin)
{
  MetaIntrospect *self = g_new0 (MetaIntrospect, 1);
  g_autoptr (GError) error = NULL;

  self->display = meta_plugin_get_display (plugin);
  self->node_info = g_dbus_node_info_new_for_xml (introspection_xml, &error);
  if (!self->node_info)
    {
      g_warning ("Introspect: bad introspection data: %s", error->message);
      g_free (self);
      return NULL;
    }

  self->created_id = g_signal_connect (self->display, "window-created",
                                       G_CALLBACK (on_window_created), self);
  self->focus_id = g_signal_connect (self->display, "notify::focus-window",
                                     G_CALLBACK (on_focus_window), self);

  self->owner_id = g_bus_own_name (G_BUS_TYPE_SESSION, BUS_NAME,
                                   G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,
                                   on_bus_acquired, NULL, on_name_lost,
                                   self, NULL);
  return self;
}

void
meta_introspect_free (MetaIntrospect *self)
{
  GList *l, *list;

  if (!self)
    return;

  g_clear_handle_id (&self->emit_id, g_source_remove);
  g_clear_signal_handler (&self->created_id, self->display);
  g_clear_signal_handler (&self->focus_id, self->display);

  list = meta_display_list_all_windows (self->display);
  for (l = list; l; l = l->next)
    g_signal_handlers_disconnect_by_data (l->data, self);
  g_list_free (list);

  g_bus_unown_name (self->owner_id);
  if (self->registration_id && self->connection)
    g_dbus_connection_unregister_object (self->connection, self->registration_id);
  g_dbus_node_info_unref (self->node_info);
  g_free (self);
}
