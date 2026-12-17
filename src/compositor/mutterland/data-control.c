/*
 * ext-data-control-v1 for the default plugin (clipboard managers).
 *
 * Built on MetaSelection, which already arbitrates clipboard and
 * primary between X11 and Wayland data devices:
 *
 *  - owner-changed -> every bound device gets a fresh offer.
 *  - offer.receive -> meta_selection_transfer_async() into the fd.
 *  - set_selection -> a MetaSelectionSource that asks the client to
 *    write into a pipe through source.send.
 *
 * Any client that binds this global can read the clipboard at any time,
 * so it is off unless "protocols.data_control" is enabled.
 */

#include "config.h"

#include "compositor/mutterland/data-control.h"

#include <gio/gunixinputstream.h>
#include <gio/gunixoutputstream.h>
#include <glib-unix.h>
#include <unistd.h>
#include <wayland-server.h>

#include "compositor/mutterland/plugin-config.h"
#include "meta/display.h"
#include "meta/meta-context.h"
#include "meta/meta-selection.h"
#include "meta/meta-wayland-compositor.h"
#include "ext-data-control-v1-server-protocol.h"

struct _MetaDataControl
{
  MetaSelection *selection;
  struct wl_global *global;
  gulong owner_changed_id;
  GCancellable *cancellable;
  GList *devices;
  int refs;
  gboolean dead;
};

static MetaDataControl *
control_ref (MetaDataControl *self)
{
  self->refs++;
  return self;
}

static void
control_unref (MetaDataControl *self)
{
  if (--self->refs > 0)
    return;

  g_object_unref (self->selection);
  g_object_unref (self->cancellable);
  g_free (self);
}

/* ---- selection source backed by a data-control source -------------- */

#define META_TYPE_SELECTION_SOURCE_DATA_CONTROL \
  (meta_selection_source_data_control_get_type ())
G_DECLARE_FINAL_TYPE (MetaSelectionSourceDataControl,
                      meta_selection_source_data_control,
                      META, SELECTION_SOURCE_DATA_CONTROL,
                      MetaSelectionSource)

struct _MetaSelectionSourceDataControl
{
  MetaSelectionSource parent;
  struct wl_resource *resource;   /* NULL once the client dropped it */
  GList *mimetypes;
};

G_DEFINE_FINAL_TYPE (MetaSelectionSourceDataControl,
                     meta_selection_source_data_control,
                     META_TYPE_SELECTION_SOURCE)

static void
sdc_finalize (GObject *object)
{
  MetaSelectionSourceDataControl *s =
    META_SELECTION_SOURCE_DATA_CONTROL (object);

  g_list_free_full (s->mimetypes, g_free);
  G_OBJECT_CLASS (meta_selection_source_data_control_parent_class)->finalize (object);
}

static GList *
sdc_get_mimetypes (MetaSelectionSource *source)
{
  MetaSelectionSourceDataControl *s =
    META_SELECTION_SOURCE_DATA_CONTROL (source);

  return g_list_copy_deep (s->mimetypes, (GCopyFunc) g_strdup, NULL);
}

static void
sdc_read_async (MetaSelectionSource *source,
                const char          *mimetype,
                GCancellable        *cancellable,
                GAsyncReadyCallback  callback,
                gpointer             user_data)
{
  MetaSelectionSourceDataControl *s =
    META_SELECTION_SOURCE_DATA_CONTROL (source);
  g_autoptr (GTask) task = NULL;
  int fds[2];

  task = g_task_new (source, cancellable, callback, user_data);
  g_task_set_source_tag (task, sdc_read_async);

  if (!s->resource)
    {
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_CLOSED,
                               "data-control source is gone");
      return;
    }

  if (!g_unix_open_pipe (fds, FD_CLOEXEC, NULL))
    {
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_FAILED,
                               "Could not open pipe");
      return;
    }

  g_unix_set_fd_nonblocking (fds[0], TRUE, NULL);
  ext_data_control_source_v1_send_send (s->resource, mimetype, fds[1]);
  close (fds[1]);

  g_task_return_pointer (task, g_unix_input_stream_new (fds[0], TRUE),
                         g_object_unref);
}

static GInputStream *
sdc_read_finish (MetaSelectionSource  *source,
                 GAsyncResult         *result,
                 GError              **error)
{
  g_return_val_if_fail (g_task_is_valid (result, source), NULL);
  return g_task_propagate_pointer (G_TASK (result), error);
}

static void
sdc_deactivated (MetaSelectionSource *source)
{
  MetaSelectionSourceDataControl *s =
    META_SELECTION_SOURCE_DATA_CONTROL (source);

  if (s->resource)
    ext_data_control_source_v1_send_cancelled (s->resource);
}

static void
meta_selection_source_data_control_class_init (MetaSelectionSourceDataControlClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  MetaSelectionSourceClass *source_class = META_SELECTION_SOURCE_CLASS (klass);

  object_class->finalize = sdc_finalize;
  source_class->get_mimetypes = sdc_get_mimetypes;
  source_class->read_async = sdc_read_async;
  source_class->read_finish = sdc_read_finish;
  source_class->deactivated = sdc_deactivated;
}

static void
meta_selection_source_data_control_init (MetaSelectionSourceDataControl *s)
{
}

/* ---- protocol objects ---------------------------------------------- */

typedef struct
{
  MetaDataControl *self;
  struct wl_resource *resource;
} Device;

typedef struct
{
  MetaDataControl *self;
  MetaSelectionType type;
} Offer;

typedef struct
{
  MetaDataControl *self;
  MetaSelectionSourceDataControl *source;
  gboolean used;
} Source;

/* offer */

static void
on_transfer_done (GObject      *object,
                  GAsyncResult *result,
                  gpointer      user_data)
{
  g_autoptr (GError) error = NULL;

  if (!meta_selection_transfer_finish (META_SELECTION (object), result, &error) &&
      !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    g_debug ("data-control: transfer failed: %s", error->message);
}

static void
offer_receive (struct wl_client   *client,
               struct wl_resource *resource,
               const char         *mime_type,
               int32_t             fd)
{
  Offer *offer = wl_resource_get_user_data (resource);
  g_autoptr (GOutputStream) stream = NULL;

  if (offer->self->dead)
    {
      close (fd);
      return;
    }

  stream = g_unix_output_stream_new (fd, TRUE);
  meta_selection_transfer_async (offer->self->selection, offer->type,
                                 mime_type, -1, stream,
                                 offer->self->cancellable,
                                 on_transfer_done, NULL);
}

static void
offer_destroy (struct wl_client   *client,
               struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct ext_data_control_offer_v1_interface offer_impl = {
  offer_receive,
  offer_destroy,
};

static void
offer_resource_destroyed (struct wl_resource *resource)
{
  Offer *offer = wl_resource_get_user_data (resource);

  control_unref (offer->self);
  g_free (offer);
}

static void
device_send_selection (Device            *device,
                       MetaSelectionType  type)
{
  GList *mimetypes, *l;
  struct wl_client *client = wl_resource_get_client (device->resource);
  struct wl_resource *offer_resource;
  Offer *offer;

  mimetypes = meta_selection_get_mimetypes (device->self->selection, type);
  if (!mimetypes)
    {
      if (type == META_SELECTION_PRIMARY)
        ext_data_control_device_v1_send_primary_selection (device->resource, NULL);
      else
        ext_data_control_device_v1_send_selection (device->resource, NULL);
      return;
    }

  offer = g_new0 (Offer, 1);
  offer->self = control_ref (device->self);
  offer->type = type;
  offer_resource =
    wl_resource_create (client, &ext_data_control_offer_v1_interface,
                        wl_resource_get_version (device->resource), 0);
  if (!offer_resource)
    {
      control_unref (offer->self);
      g_free (offer);
      g_list_free_full (mimetypes, g_free);
      wl_client_post_no_memory (client);
      return;
    }
  wl_resource_set_implementation (offer_resource, &offer_impl, offer,
                                  offer_resource_destroyed);

  ext_data_control_device_v1_send_data_offer (device->resource, offer_resource);
  for (l = mimetypes; l; l = l->next)
    ext_data_control_offer_v1_send_offer (offer_resource, l->data);
  g_list_free_full (mimetypes, g_free);

  if (type == META_SELECTION_PRIMARY)
    ext_data_control_device_v1_send_primary_selection (device->resource,
                                                       offer_resource);
  else
    ext_data_control_device_v1_send_selection (device->resource,
                                               offer_resource);
}

/* source */

static void
source_offer (struct wl_client   *client,
              struct wl_resource *resource,
              const char         *mime_type)
{
  Source *source = wl_resource_get_user_data (resource);

  if (source->used)
    {
      wl_resource_post_error (resource,
                              EXT_DATA_CONTROL_SOURCE_V1_ERROR_INVALID_OFFER,
                              "offer after set_selection");
      return;
    }

  if (!g_list_find_custom (source->source->mimetypes, mime_type,
                           (GCompareFunc) g_strcmp0))
    source->source->mimetypes =
      g_list_append (source->source->mimetypes, g_strdup (mime_type));
}

static void
source_destroy (struct wl_client   *client,
                struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct ext_data_control_source_v1_interface source_impl = {
  source_offer,
  source_destroy,
};

static void
source_resource_destroyed (struct wl_resource *resource)
{
  Source *source = wl_resource_get_user_data (resource);
  MetaSelectionSourceDataControl *s = source->source;
  MetaDataControl *self = source->self;

  s->resource = NULL;
  /* If this source owns a selection, release it. No-op otherwise. */
  if (!self->dead)
    {
      meta_selection_unset_owner (self->selection, META_SELECTION_CLIPBOARD,
                                  META_SELECTION_SOURCE (s));
      meta_selection_unset_owner (self->selection, META_SELECTION_PRIMARY,
                                  META_SELECTION_SOURCE (s));
    }
  g_object_unref (s);
  control_unref (self);
  g_free (source);
}

/* device */

static void
device_set (struct wl_client   *client,
            struct wl_resource *resource,
            struct wl_resource *source_resource,
            MetaSelectionType   type)
{
  Device *device = wl_resource_get_user_data (resource);
  MetaDataControl *self = device->self;
  g_autoptr (MetaSelectionSource) empty = NULL;

  if (self->dead)
    return;

  if (source_resource)
    {
      Source *source = wl_resource_get_user_data (source_resource);

      if (source->used)
        {
          wl_resource_post_error (resource,
                                  EXT_DATA_CONTROL_DEVICE_V1_ERROR_USED_SOURCE,
                                  "source already used");
          return;
        }
      source->used = TRUE;
      meta_selection_set_owner (self->selection, type,
                                META_SELECTION_SOURCE (source->source));
      return;
    }

  /* A null source clears the selection: install an empty owner. */
  empty = g_object_new (META_TYPE_SELECTION_SOURCE_DATA_CONTROL, NULL);
  meta_selection_set_owner (self->selection, type, empty);
}

static void
device_set_selection (struct wl_client   *client,
                      struct wl_resource *resource,
                      struct wl_resource *source)
{
  device_set (client, resource, source, META_SELECTION_CLIPBOARD);
}

static void
device_set_primary_selection (struct wl_client   *client,
                              struct wl_resource *resource,
                              struct wl_resource *source)
{
  device_set (client, resource, source, META_SELECTION_PRIMARY);
}

static void
device_destroy (struct wl_client   *client,
                struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct ext_data_control_device_v1_interface device_impl = {
  device_set_selection,
  device_destroy,
  device_set_primary_selection,
};

static void
device_resource_destroyed (struct wl_resource *resource)
{
  Device *device = wl_resource_get_user_data (resource);

  if (!device->self->dead)
    device->self->devices = g_list_remove (device->self->devices, device);
  control_unref (device->self);
  g_free (device);
}

/* manager */

static void
manager_create_data_source (struct wl_client   *client,
                            struct wl_resource *manager_resource,
                            uint32_t            id)
{
  MetaDataControl *self = wl_resource_get_user_data (manager_resource);
  Source *source;

  source = g_new0 (Source, 1);
  source->self = control_ref (self);
  source->source = g_object_new (META_TYPE_SELECTION_SOURCE_DATA_CONTROL, NULL);
  source->source->resource =
    wl_resource_create (client, &ext_data_control_source_v1_interface,
                        wl_resource_get_version (manager_resource), id);
  if (!source->source->resource)
    {
      g_object_unref (source->source);
      control_unref (self);
      g_free (source);
      wl_client_post_no_memory (client);
      return;
    }
  wl_resource_set_implementation (source->source->resource, &source_impl,
                                  source, source_resource_destroyed);
}

static void
manager_get_data_device (struct wl_client   *client,
                         struct wl_resource *manager_resource,
                         uint32_t            id,
                         struct wl_resource *seat)
{
  MetaDataControl *self = wl_resource_get_user_data (manager_resource);
  Device *device;

  device = g_new0 (Device, 1);
  device->self = control_ref (self);
  device->resource =
    wl_resource_create (client, &ext_data_control_device_v1_interface,
                        wl_resource_get_version (manager_resource), id);
  if (!device->resource)
    {
      control_unref (self);
      g_free (device);
      wl_client_post_no_memory (client);
      return;
    }
  wl_resource_set_implementation (device->resource, &device_impl, device,
                                  device_resource_destroyed);
  self->devices = g_list_prepend (self->devices, device);

  device_send_selection (device, META_SELECTION_CLIPBOARD);
  device_send_selection (device, META_SELECTION_PRIMARY);
}

static void
manager_destroy (struct wl_client   *client,
                 struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static const struct ext_data_control_manager_v1_interface manager_impl = {
  manager_create_data_source,
  manager_get_data_device,
  manager_destroy,
};

static void
bind_manager (struct wl_client *client,
              void             *data,
              uint32_t          version,
              uint32_t          id)
{
  struct wl_resource *resource;

  resource = wl_resource_create (client, &ext_data_control_manager_v1_interface,
                                 MIN (version, 1), id);
  if (!resource)
    {
      wl_client_post_no_memory (client);
      return;
    }
  wl_resource_set_implementation (resource, &manager_impl, data, NULL);
}

static void
on_owner_changed (MetaSelection       *selection,
                  guint                type,
                  MetaSelectionSource *owner,
                  MetaDataControl     *self)
{
  GList *l;

  if (type != META_SELECTION_CLIPBOARD && type != META_SELECTION_PRIMARY)
    return;

  for (l = self->devices; l; l = l->next)
    device_send_selection (l->data, type);
}

MetaDataControl *
meta_data_control_new (MetaPlugin *plugin)
{
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaContext *context = meta_display_get_context (display);
  MetaWaylandCompositor *compositor =
    meta_context_get_wayland_compositor (context);
  MetaDataControl *self;

  if (!compositor ||
      !meta_plugin_config_protocol_enabled ("data_control", FALSE))
    return NULL;

  self = g_new0 (MetaDataControl, 1);
  self->refs = 1;
  self->selection = g_object_ref (meta_display_get_selection (display));
  self->cancellable = g_cancellable_new ();
  self->global =
    wl_global_create (meta_wayland_compositor_get_wayland_display (compositor),
                      &ext_data_control_manager_v1_interface,
                      1, self, bind_manager);
  if (!self->global)
    {
      control_unref (self);
      return NULL;
    }

  self->owner_changed_id =
    g_signal_connect (self->selection, "owner-changed",
                      G_CALLBACK (on_owner_changed), self);
  return self;
}

void
meta_data_control_free (MetaDataControl *self)
{
  if (!self)
    return;

  g_cancellable_cancel (self->cancellable);
  g_clear_signal_handler (&self->owner_changed_id, self->selection);
  wl_global_destroy (self->global);

  self->dead = TRUE;
  g_clear_pointer (&self->devices, g_list_free);
  control_unref (self);
}
