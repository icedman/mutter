/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/ipc-core.h"

#include <json-glib/json-glib.h>
#include <string.h>

#include "backends/meta-logical-monitor-private.h"
#include "backends/meta-monitor-manager-private.h"
#include "backends/meta-monitor-private.h"
#include "compositor/mutterland/commands.h"
#include "compositor/mutterland/session-lock.h"
#include "compositor/mutterland/ipc-dbus.h"
#include "compositor/mutterland/ipc-i3.h"
#include "compositor/mutterland/ipc-niri.h"
#include "compositor/mutterland/ipc-socket.h"
#include "compositor/mutterland/ipc-wayland.h"
#include "compositor/mutterland/layout-manager.h"
#include "compositor/mutterland/plugin-config.h"
#include "compositor/mutterland/plugin-events.h"
#include "meta/display.h"
#include "meta/meta-backend.h"
#include "meta/meta-context.h"
#include "meta/meta-idle-monitor.h"
#include "meta/meta-logical-monitor.h"
#include "meta/meta-monitor.h"
#include "meta/meta-monitor-manager.h"
#include "meta/meta-workspace-manager.h"
#include "meta/window.h"
#include "meta/workspace.h"

#define GONE_KEY "mutterland-ipc-gone"

G_DEFINE_QUARK (meta-ipc-error-quark, meta_ipc_error)

typedef struct
{
  guint id;
  MetaIpcEventFunc func;
  gpointer user_data;
} Sink;

/* What clients can see, as of one serial. Values are sunk GVariants. */
typedef struct
{
  GHashTable *windows;     /* guint64* -> a{sv} */
  GHashTable *workspaces;  /* "output/index" -> a{sv} */
  GVariant   *outputs;     /* aa{sv} */
  guint64     focus;       /* window id, 0 = none */
} Snapshot;

struct _MetaIpc
{
  MetaPlugin *plugin;
  MetaDisplay *display;
  MetaMonitorManager *monitor_manager;
  MetaWorkspaceManager *workspace_manager;

  gboolean allow_exec;

  guint64 serial;
  Snapshot snap;
  guint flush_id;

  GPtrArray *sinks;
  guint next_sink_id;

  guint events_id;
  gulong created_id;
  gulong focus_id;
  gulong workareas_id;
  gulong monitors_id;
  gulong ws_active_id;
  gulong ws_added_id;
  gulong ws_removed_id;

  MetaIpcDbus *dbus;
  MetaIpcSocket *socket;
  MetaIpcI3 *i3;
  MetaIpcNiri *niri;
  MetaIpcToplevelList *toplevels;
  MetaIpcWorkspaces *workspaces;
  MetaIpcWlrToplevels *wlr_toplevels;
  gboolean want_wayland;
  gboolean want_i3;
  gboolean want_niri;
  guint wake_id;          /* input watch while blanked */
  gboolean import_env;
};

/* --- window predicates and lookup -------------------------------------- */

/* Same notion as the layout system: a normal, top-level, listed window. */
static gboolean
is_toplevel (MetaWindow *window)
{
  if (g_object_get_data (G_OBJECT (window), GONE_KEY))
    return FALSE;

  return meta_window_get_window_type (window) == META_WINDOW_NORMAL &&
         !meta_window_is_override_redirect (window) &&
         !meta_window_get_transient_for (window) &&
         !meta_window_is_skip_taskbar (window);
}

static int
compare_windows_by_id (gconstpointer a,
                       gconstpointer b)
{
  uint64_t ia = meta_window_get_id ((MetaWindow *) a);
  uint64_t ib = meta_window_get_id ((MetaWindow *) b);

  return ia < ib ? -1 : ia > ib;
}

/* Sorted by id, so state and events are deterministic. */
static GList *
list_toplevels (MetaIpc *self)
{
  GList *all = meta_display_list_all_windows (self->display);
  GList *out = NULL, *l;

  for (l = all; l; l = l->next)
    {
      if (is_toplevel (l->data))
        out = g_list_prepend (out, l->data);
    }
  g_list_free (all);

  return g_list_sort (out, compare_windows_by_id);
}

static MetaWindow *
lookup_window (MetaIpc  *self,
               guint64   id,
               GError  **error)
{
  g_autoptr (GList) windows = list_toplevels (self);
  GList *l;

  for (l = windows; l; l = l->next)
    {
      if (meta_window_get_id (l->data) == id)
        return l->data;
    }

  g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_NOT_FOUND,
               "No window with id %" G_GUINT64_FORMAT, id);
  return NULL;
}

/* --- snapshot ---------------------------------------------------------- */

static void
snapshot_init (Snapshot *s)
{
  s->windows = g_hash_table_new_full (g_int64_hash, g_int64_equal,
                                      g_free, (GDestroyNotify) g_variant_unref);
  s->workspaces = g_hash_table_new_full (g_str_hash, g_str_equal,
                                         g_free, (GDestroyNotify) g_variant_unref);
  s->outputs = NULL;
  s->focus = 0;
}

static void
snapshot_clear (Snapshot *s)
{
  g_clear_pointer (&s->windows, g_hash_table_unref);
  g_clear_pointer (&s->workspaces, g_hash_table_unref);
  g_clear_pointer (&s->outputs, g_variant_unref);
}

static GVariant *
rect_variant (const MtkRectangle *r)
{
  return g_variant_new ("(iiii)", r->x, r->y, r->width, r->height);
}

static char *
output_id (int monitor)
{
  return g_strdup_printf ("%d", monitor + 1);
}

static char *
workspace_key (const char *output,
               guint       index)
{
  return g_strdup_printf ("%s/%u", output, index);
}

static GVariant *
build_window (MetaIpc    *self,
              MetaWindow *window,
              guint64     focus_id)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();
  GVariantBuilder b;
  MtkRectangle rect;
  g_autofree char *output = NULL;
  gboolean urgent = FALSE, minimized = FALSE;
  gboolean has_floating = FALSE, floating = FALSE;
  guint workspace;
  int mon, ws;
  gboolean managed = FALSE;

  if (layout)
    {
      gboolean ufloat, umin;

      managed = meta_layout_manager_get_window_info (layout, window, &mon, &ws,
                                                     &ufloat, &umin);
      if (managed)
        {
          has_floating = TRUE;
          floating = ufloat ||
                     meta_layout_manager_get_mode (layout, mon, ws) ==
                     META_LAYOUT_MODE_FLOATING;
          minimized = umin;
        }
    }

  if (!managed)
    {
      MetaWorkspace *mws = meta_window_get_workspace (window);

      if (!mws)
        mws = meta_workspace_manager_get_active_workspace (self->workspace_manager);
      mon = MAX (meta_window_get_monitor (window), 0);
      ws = mws ? meta_workspace_index (mws) : 0;
      g_object_get (window, "minimized", &minimized, NULL);
    }

  output = output_id (mon);
  workspace = ws + 1;
  g_object_get (window, "urgent", &urgent, NULL);
  meta_window_get_frame_rect (window, &rect);

  g_variant_builder_init (&b, G_VARIANT_TYPE ("a{sv}"));
  g_variant_builder_add (&b, "{sv}", "id",
                         g_variant_new_uint64 (meta_window_get_id (window)));
  g_variant_builder_add (&b, "{sv}", "title",
                         g_variant_new_string (meta_window_get_title (window) ?
                                               meta_window_get_title (window) : ""));
  g_variant_builder_add (&b, "{sv}", "app_id",
                         g_variant_new_string (meta_window_get_wm_class (window) ?
                                               meta_window_get_wm_class (window) : ""));
  g_variant_builder_add (&b, "{sv}", "pid",
                         g_variant_new_uint32 (MAX (meta_window_get_pid (window), 0)));
  g_variant_builder_add (&b, "{sv}", "output", g_variant_new_string (output));
  g_variant_builder_add (&b, "{sv}", "workspace", g_variant_new_uint32 (workspace));
  g_variant_builder_add (&b, "{sv}", "focused",
                         g_variant_new_boolean (meta_window_get_id (window) == focus_id));
  if (has_floating)
    g_variant_builder_add (&b, "{sv}", "floating", g_variant_new_boolean (floating));
  g_variant_builder_add (&b, "{sv}", "fullscreen",
                         g_variant_new_boolean (meta_window_is_fullscreen (window)));
  g_variant_builder_add (&b, "{sv}", "maximized",
                         g_variant_new_boolean (meta_window_is_maximized (window)));
  g_variant_builder_add (&b, "{sv}", "urgent", g_variant_new_boolean (urgent));
  g_variant_builder_add (&b, "{sv}", "minimized", g_variant_new_boolean (minimized));
  g_variant_builder_add (&b, "{sv}", "geometry", rect_variant (&rect));
  if (managed)
    {
      int column = 0, row = 0;

      /* Always present once managed: a client merging WindowChanged must see
       * them go back to 0 when the window leaves the tree. */
      meta_layout_manager_get_window_position (layout, window, &column, &row);
      g_variant_builder_add (&b, "{sv}", "column", g_variant_new_uint32 (column));
      g_variant_builder_add (&b, "{sv}", "row", g_variant_new_uint32 (row));
    }

  return g_variant_builder_end (&b);
}

static GVariant *
build_workspace (const char *output,
                 guint       index,
                 gboolean    active,
                 const char *mode,
                 gboolean    focused)
{
  GVariantBuilder b;

  g_variant_builder_init (&b, G_VARIANT_TYPE ("a{sv}"));
  g_variant_builder_add (&b, "{sv}", "output", g_variant_new_string (output));
  g_variant_builder_add (&b, "{sv}", "index", g_variant_new_uint32 (index));
  g_variant_builder_add (&b, "{sv}", "active", g_variant_new_boolean (active));
  g_variant_builder_add (&b, "{sv}", "mode", g_variant_new_string (mode));
  g_variant_builder_add (&b, "{sv}", "focused", g_variant_new_boolean (focused));
  return g_variant_builder_end (&b);
}

/* Connector name of the monitor shown as logical monitor @m (what clients see
 * as the wl_output name), or NULL. */
static const char *
output_connector (MetaIpc *self,
                  int      m)
{
  GList *l;

  for (l = meta_monitor_manager_get_logical_monitors (self->monitor_manager); l; l = l->next)
    {
      GList *monitors = meta_logical_monitor_get_monitors (l->data);

      if (meta_logical_monitor_get_number (l->data) == m && monitors)
        return meta_monitor_get_connector (monitors->data);
    }

  return NULL;
}

/* What a display settings or bar client wants to know about the monitor
 * behind logical monitor @m, beyond its rectangle. */
static void
add_output_details (MetaIpc         *self,
                    GVariantBuilder *b,
                    int              m)
{
  GList *l;

  for (l = meta_monitor_manager_get_logical_monitors (self->monitor_manager); l; l = l->next)
    {
      MetaLogicalMonitor *logical = l->data;
      GList *monitors = meta_logical_monitor_get_monitors (logical);
      MetaMonitor *monitor;
      MetaMonitorMode *mode;
      const char *make, *model, *serial;
      int width_mm = 0, height_mm = 0;

      if (meta_logical_monitor_get_number (logical) != m || !monitors)
        continue;

      monitor = monitors->data;
      make = meta_monitor_get_vendor (monitor);
      model = meta_monitor_get_product (monitor);
      serial = meta_monitor_get_serial (monitor);
      meta_monitor_get_physical_dimensions (monitor, &width_mm, &height_mm);

      g_variant_builder_add (b, "{sv}", "scale",
                             g_variant_new_double (meta_logical_monitor_get_scale (logical)));
      g_variant_builder_add (b, "{sv}", "transform",
                             g_variant_new_uint32 (meta_logical_monitor_get_transform (logical)));
      g_variant_builder_add (b, "{sv}", "make", g_variant_new_string (make ? make : ""));
      g_variant_builder_add (b, "{sv}", "model", g_variant_new_string (model ? model : ""));
      g_variant_builder_add (b, "{sv}", "serial", g_variant_new_string (serial ? serial : ""));
      g_variant_builder_add (b, "{sv}", "physical_size",
                             g_variant_new ("(ii)", width_mm, height_mm));

      mode = meta_monitor_get_current_mode (monitor);
      if (mode)
        {
          int width, height;

          meta_monitor_mode_get_resolution (mode, &width, &height);
          g_variant_builder_add (b, "{sv}", "mode",
                                 g_variant_new ("(iid)", width, height,
                                                (double) meta_monitor_mode_get_refresh_rate (mode)));
        }
      return;
    }
}

static void
snapshot_take (MetaIpc  *self,
               Snapshot *s)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();
  MetaWindow *focus = meta_display_get_focus_window (self->display);
  g_autoptr (GList) windows = list_toplevels (self);
  GVariantBuilder outputs;
  int n_monitors = MAX (meta_display_get_n_monitors (self->display), 0);
  int focused_monitor;
  GList *l;
  int m, i;

  snapshot_init (s);
  s->focus = (focus && is_toplevel (focus)) ? meta_window_get_id (focus) : 0;

  for (l = windows; l; l = l->next)
    {
      GVariant *dict = g_variant_ref_sink (build_window (self, l->data, s->focus));
      guint64 id = meta_window_get_id (l->data);

      g_hash_table_insert (s->windows, g_memdup2 (&id, sizeof id), dict);
    }

  if (layout)
    {
      int n_ws = meta_layout_manager_get_n_workspaces (layout);

      focused_monitor = meta_layout_manager_focused_monitor (layout);

      for (m = 0; m < meta_layout_manager_get_n_monitors (layout); m++)
        {
          g_autofree char *output = output_id (m);
          int active = meta_layout_manager_get_active_workspace (layout, m);

          for (i = 0; i < n_ws; i++)
            {
              g_autofree char *key = workspace_key (output, i + 1);
              gboolean is_active = i == active;
              MetaLayoutMode mode = meta_layout_manager_get_mode (layout, m, i);
              GVariant *dict =
                build_workspace (output, i + 1, is_active,
                                 meta_layout_mode_name (mode),
                                 is_active && m == focused_monitor);

              g_hash_table_insert (s->workspaces, g_steal_pointer (&key),
                                   g_variant_ref_sink (dict));
            }
        }
    }
  else
    {
      int n_ws = meta_workspace_manager_get_n_workspaces (self->workspace_manager);
      MetaWorkspace *active =
        meta_workspace_manager_get_active_workspace (self->workspace_manager);

      focused_monitor = meta_display_get_current_monitor (self->display);

      for (i = 0; i < n_ws; i++)
        {
          g_autofree char *key = workspace_key ("", i + 1);
          gboolean is_active = active && meta_workspace_index (active) == i;
          GVariant *dict = build_workspace ("", i + 1, is_active, "floating",
                                            is_active);

          g_hash_table_insert (s->workspaces, g_steal_pointer (&key),
                               g_variant_ref_sink (dict));
        }
    }

  g_variant_builder_init (&outputs, G_VARIANT_TYPE ("aa{sv}"));
  for (m = 0; m < n_monitors; m++)
    {
      g_autofree char *output = output_id (m);
      GVariantBuilder b;
      MtkRectangle geometry, work;
      int active_ws;

      meta_display_get_monitor_geometry (self->display, m, &geometry);
      if (layout)
        {
          active_ws = meta_layout_manager_get_active_workspace (layout, m) + 1;
          if (!meta_layout_manager_get_work_area (layout, m, &work))
            work = geometry;
        }
      else
        {
          MetaWorkspace *active =
            meta_workspace_manager_get_active_workspace (self->workspace_manager);

          active_ws = active ? meta_workspace_index (active) + 1 : 1;
          if (active)
            meta_workspace_get_work_area_for_monitor (active, m, &work);
          else
            work = geometry;
        }

      g_variant_builder_init (&b, G_VARIANT_TYPE ("a{sv}"));
      g_variant_builder_add (&b, "{sv}", "id", g_variant_new_string (output));
      g_variant_builder_add (&b, "{sv}", "index", g_variant_new_uint32 (m + 1));
      g_variant_builder_add (&b, "{sv}", "name",
                             g_variant_new_string (output_connector (self, m) ? output_connector (self, m) : output));
      g_variant_builder_add (&b, "{sv}", "geometry", rect_variant (&geometry));
      g_variant_builder_add (&b, "{sv}", "work_area", rect_variant (&work));
      g_variant_builder_add (&b, "{sv}", "active_workspace",
                             g_variant_new_uint32 (MAX (active_ws, 1)));
      g_variant_builder_add (&b, "{sv}", "focused",
                             g_variant_new_boolean (m == focused_monitor));
      add_output_details (self, &b, m);
      g_variant_builder_add_value (&outputs, g_variant_builder_end (&b));
    }
  s->outputs = g_variant_ref_sink (g_variant_builder_end (&outputs));
}

/* --- events ------------------------------------------------------------ */

static void
notify_sinks (MetaIpc    *self,
              const char *name,
              GVariant   *params)
{
  guint i;

  g_variant_ref_sink (params);
  for (i = 0; i < self->sinks->len; i++)
    {
      Sink *sink = g_ptr_array_index (self->sinks, i);

      sink->func (self, name, params, sink->user_data);
    }
  g_variant_unref (params);
}

/* New or changed keys of @new relative to @old, or NULL if none. Floating. */
static GVariant *
dict_diff (GVariant *old,
           GVariant *new)
{
  GVariantBuilder b;
  GVariantIter iter;
  const char *key;
  GVariant *value;
  gboolean any = FALSE;

  g_variant_builder_init (&b, G_VARIANT_TYPE ("a{sv}"));
  g_variant_iter_init (&iter, new);
  while (g_variant_iter_next (&iter, "{&sv}", &key, &value))
    {
      g_autoptr (GVariant) previous = g_variant_lookup_value (old, key, NULL);

      if (!previous || !g_variant_equal (previous, value))
        {
          g_variant_builder_add (&b, "{sv}", key, value);
          any = TRUE;
        }
      g_variant_unref (value);
    }

  if (!any)
    {
      g_variant_builder_clear (&b);
      return NULL;
    }
  return g_variant_builder_end (&b);
}

static int
compare_u64 (gconstpointer a,
             gconstpointer b)
{
  guint64 x = *(const guint64 *) a, y = *(const guint64 *) b;

  return x < y ? -1 : x > y;
}

static GPtrArray *
sorted_keys (GHashTable *table,
             GCompareFunc cmp)
{
  GPtrArray *keys = g_ptr_array_new ();
  GHashTableIter iter;
  gpointer key;

  g_hash_table_iter_init (&iter, table);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    g_ptr_array_add (keys, key);
  g_ptr_array_sort (keys, (GCompareFunc) cmp);
  return keys;
}

static int
compare_key_u64 (gconstpointer a,
                 gconstpointer b)
{
  return compare_u64 (*(gpointer *) a, *(gpointer *) b);
}

static int
compare_key_str (gconstpointer a,
                 gconstpointer b)
{
  return g_strcmp0 (*(gpointer *) a, *(gpointer *) b);
}

static void
diff_and_emit (MetaIpc  *self,
               Snapshot *new)
{
  Snapshot *old = &self->snap;
  g_autoptr (GPtrArray) wkeys = sorted_keys (new->workspaces, compare_key_str);
  g_autoptr (GPtrArray) okeys = sorted_keys (old->workspaces, compare_key_str);
  g_autoptr (GPtrArray) nids = sorted_keys (new->windows, compare_key_u64);
  g_autoptr (GPtrArray) oids = sorted_keys (old->windows, compare_key_u64);
  guint i;

  /* Order: outputs, added/changed workspaces, opened/changed windows, focus,
   * closed windows, removed workspaces. References only ever point from
   * windows to outputs/workspaces (never back), so a client has heard of
   * everything an event names, and a workspace outlives its windows. */
  if (!old->outputs || !g_variant_equal (old->outputs, new->outputs))
    notify_sinks (self, "OutputsChanged",
                  g_variant_new ("(t@aa{sv})", ++self->serial, new->outputs));

  for (i = 0; i < wkeys->len; i++)
    {
      const char *key = g_ptr_array_index (wkeys, i);
      GVariant *dict = g_hash_table_lookup (new->workspaces, key);
      GVariant *previous = g_hash_table_lookup (old->workspaces, key);

      if (!previous || !g_variant_equal (previous, dict))
        notify_sinks (self, "WorkspaceChanged",
                      g_variant_new ("(t@a{sv})", ++self->serial, dict));
    }

  for (i = 0; i < nids->len; i++)
    {
      guint64 id = *(guint64 *) g_ptr_array_index (nids, i);
      GVariant *dict = g_hash_table_lookup (new->windows, &id);
      GVariant *previous = g_hash_table_lookup (old->windows, &id);

      if (!previous)
        {
          notify_sinks (self, "WindowOpened",
                        g_variant_new ("(t@a{sv})", ++self->serial, dict));
        }
      else
        {
          GVariant *changed = dict_diff (previous, dict);

          if (changed)
            notify_sinks (self, "WindowChanged",
                          g_variant_new ("(tt@a{sv})", ++self->serial, id, changed));
        }
    }

  if (old->focus != new->focus)
    notify_sinks (self, "FocusChanged",
                  g_variant_new ("(tt)", ++self->serial, new->focus));

  for (i = 0; i < oids->len; i++)
    {
      guint64 id = *(guint64 *) g_ptr_array_index (oids, i);

      if (!g_hash_table_contains (new->windows, &id))
        notify_sinks (self, "WindowClosed",
                      g_variant_new ("(tt)", ++self->serial, id));
    }

  for (i = 0; i < okeys->len; i++)
    {
      const char *key = g_ptr_array_index (okeys, i);
      GVariant *previous = g_hash_table_lookup (old->workspaces, key);
      GVariantBuilder b;
      const char *output = "";
      guint index = 0;

      if (g_hash_table_contains (new->workspaces, key))
        continue;

      g_variant_lookup (previous, "output", "&s", &output);
      g_variant_lookup (previous, "index", "u", &index);
      g_variant_builder_init (&b, G_VARIANT_TYPE ("a{sv}"));
      g_variant_builder_add (&b, "{sv}", "output", g_variant_new_string (output));
      g_variant_builder_add (&b, "{sv}", "index", g_variant_new_uint32 (index));
      g_variant_builder_add (&b, "{sv}", "removed", g_variant_new_boolean (TRUE));
      notify_sinks (self, "WorkspaceChanged",
                    g_variant_new ("(ta{sv})", ++self->serial, &b));
    }
}

/* Recomputes the snapshot and emits what changed, with consecutive serials.
 * Everything that changes state only marks us dirty; this is the single place
 * events are produced, which makes them coalesced and mutually consistent. */
static void
flush (MetaIpc *self)
{
  Snapshot new;

  g_clear_handle_id (&self->flush_id, g_source_remove);

  snapshot_take (self, &new);
  diff_and_emit (self, &new);
  snapshot_clear (&self->snap);
  self->snap = new;
}

static gboolean
flush_idle (gpointer user_data)
{
  MetaIpc *self = user_data;

  self->flush_id = 0;
  flush (self);
  return G_SOURCE_REMOVE;
}

static void
mark_dirty (MetaIpc *self)
{
  if (!self->flush_id)
    self->flush_id = g_idle_add_full (G_PRIORITY_DEFAULT_IDLE, flush_idle, self, NULL);
}

static void
on_window_changed (gpointer unused,
                   gpointer self)
{
  mark_dirty (self);
}

static void
on_window_notify (MetaWindow *window,
                  GParamSpec *pspec,
                  MetaIpc    *self)
{
  mark_dirty (self);
}

static void
on_window_unmanaged (MetaWindow *window,
                     MetaIpc    *self)
{
  g_object_set_data (G_OBJECT (window), GONE_KEY, GINT_TO_POINTER (1));
  mark_dirty (self);
}

static void
watch_window (MetaIpc    *self,
              MetaWindow *window)
{
  /* Only what we serialise (focus comes from the display). */
  static const char *const props[] = {
    "notify::title", "notify::wm-class", "notify::fullscreen",
    "notify::maximized-horizontally", "notify::maximized-vertically",
    "notify::minimized", "notify::urgent", "notify::skip-taskbar",
    "notify::window-type", "notify::main-monitor",
  };
  int i;

  for (i = 0; i < G_N_ELEMENTS (props); i++)
    g_signal_connect (window, props[i], G_CALLBACK (on_window_notify), self);
  g_signal_connect (window, "workspace-changed", G_CALLBACK (on_window_changed), self);
  g_signal_connect (window, "position-changed", G_CALLBACK (on_window_changed), self);
  g_signal_connect (window, "size-changed", G_CALLBACK (on_window_changed), self);
  g_signal_connect (window, "unmanaged", G_CALLBACK (on_window_unmanaged), self);
}

static void
on_window_created (MetaDisplay *display,
                   MetaWindow  *window,
                   MetaIpc     *self)
{
  watch_window (self, window);
  mark_dirty (self);
}

static void
on_plugin_event (MetaPluginEventType type,
                 gpointer            user_data)
{
  mark_dirty (user_data);
}

/* --- methods ------------------------------------------------------------ */

static GVariant *
method_get_state (MetaIpc  *self,
                  GVariant *params,
                  GError  **error)
{
  GVariantBuilder windows, workspaces;
  g_autoptr (GPtrArray) ids = NULL;
  g_autoptr (GPtrArray) keys = NULL;
  guint i;

  /* Flush first: the snapshot we hand out must be exactly the state the last
   * emitted serial describes, so a client can discard queued signals with
   * serial <= ours without missing or double-applying anything. */
  flush (self);

  ids = sorted_keys (self->snap.windows, compare_key_u64);
  keys = sorted_keys (self->snap.workspaces, compare_key_str);

  g_variant_builder_init (&windows, G_VARIANT_TYPE ("aa{sv}"));
  for (i = 0; i < ids->len; i++)
    g_variant_builder_add_value (&windows,
                                 g_hash_table_lookup (self->snap.windows,
                                                      g_ptr_array_index (ids, i)));

  g_variant_builder_init (&workspaces, G_VARIANT_TYPE ("aa{sv}"));
  for (i = 0; i < keys->len; i++)
    g_variant_builder_add_value (&workspaces,
                                 g_hash_table_lookup (self->snap.workspaces,
                                                      g_ptr_array_index (keys, i)));

  return g_variant_new ("(t@aa{sv}@aa{sv}@aa{sv})", self->serial,
                        g_variant_builder_end (&windows),
                        g_variant_builder_end (&workspaces),
                        self->snap.outputs);
}

static GVariant *
method_dispatch (MetaIpc  *self,
                 GVariant *params,
                 GError  **error)
{
  const char *command;

  g_variant_get (params, "(&s)", &command);

  switch (meta_commands_dispatch_full (self->plugin, command,
                                       self->allow_exec ? 0 :
                                       META_COMMAND_FLAG_NO_EXEC))
    {
    case META_COMMAND_OK:
      return g_variant_new ("()");
    case META_COMMAND_DENIED:
      g_set_error_literal (error, META_IPC_ERROR, META_IPC_ERROR_DENIED,
                           "'exec' over IPC is disabled (ipc.allow_exec)");
      return NULL;
    case META_COMMAND_INVALID:
    case META_COMMAND_UNKNOWN:
      g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_INVALID_ARGS,
                   "Unknown or invalid command '%s'", command);
      return NULL;
    case META_COMMAND_FAILED:
    default:
      g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_FAILED,
                   "Command '%s' could not be carried out", command);
      return NULL;
    }
}

static GVariant *
method_focus_window (MetaIpc  *self,
                     GVariant *params,
                     GError  **error)
{
  guint64 id;
  MetaWindow *window;

  g_variant_get (params, "(t)", &id);
  window = lookup_window (self, id, error);
  if (!window)
    return NULL;

  meta_window_activate (window,
                        meta_display_get_current_time_roundtrip (self->display));
  return g_variant_new ("()");
}

static GVariant *
method_close_window (MetaIpc  *self,
                     GVariant *params,
                     GError  **error)
{
  guint64 id;
  MetaWindow *window;

  g_variant_get (params, "(t)", &id);
  window = lookup_window (self, id, error);
  if (!window)
    return NULL;

  meta_window_delete (window,
                      meta_display_get_current_time_roundtrip (self->display));
  return g_variant_new ("()");
}

static GVariant *
method_quit_app (MetaIpc  *self,
                 GVariant *params,
                 GError  **error)
{
  g_autoptr (GList) windows = list_toplevels (self);
  const char *app_id;
  guint32 time = meta_display_get_current_time_roundtrip (self->display);
  int n = 0;
  GList *l;

  g_variant_get (params, "(&s)", &app_id);

  for (l = windows; l; l = l->next)
    {
      if (g_strcmp0 (meta_window_get_wm_class (l->data), app_id) == 0)
        {
          meta_window_delete (l->data, time);
          n++;
        }
    }

  if (n == 0)
    {
      g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_NOT_FOUND,
                   "No window with app id '%s'", app_id);
      return NULL;
    }
  return g_variant_new ("()");
}

static gboolean read_config (MetaIpc *self, gboolean *want_dbus, gboolean *want_socket);

/* "" -> -1 (unspecified), "N" -> N-1. Returns FALSE if malformed or beyond
 * the monitor count. */
static gboolean
parse_output (MetaIpc     *self,
              const char  *output,
              int         *monitor,
              GError     **error)
{
  char *end = NULL;
  long n;

  *monitor = -1;
  if (*output == '\0')
    return TRUE;

  n = strtol (output, &end, 10);
  if (*end != '\0' || n < 1 ||
      n > meta_display_get_n_monitors (self->display))
    {
      g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_NOT_FOUND,
                   "No output '%s'", output);
      return FALSE;
    }

  *monitor = (int) n - 1;
  return TRUE;
}

static GVariant *
method_switch_workspace (MetaIpc  *self,
                         GVariant *params,
                         GError  **error)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();
  const char *output;
  guint index;
  int monitor;

  g_variant_get (params, "(&su)", &output, &index);
  if (!parse_output (self, output, &monitor, error))
    return NULL;

  if (index < 1)
    {
      g_set_error_literal (error, META_IPC_ERROR, META_IPC_ERROR_INVALID_ARGS,
                           "Workspace index is 1-based");
      return NULL;
    }

  if (layout)
    {
      if (monitor < 0)
        monitor = meta_layout_manager_focused_monitor (layout);
      if (!meta_layout_manager_workspace_on (layout, monitor, index - 1))
        {
          g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_NOT_FOUND,
                       "No workspace %u on output %d", index, monitor + 1);
          return NULL;
        }
    }
  else
    {
      MetaWorkspaceManager *wm = meta_display_get_workspace_manager (self->display);
      MetaWorkspace *ws = meta_workspace_manager_get_workspace_by_index (wm, index - 1);

      if (!ws)
        {
          g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_NOT_FOUND,
                       "No workspace %u", index);
          return NULL;
        }
      meta_workspace_activate (ws, meta_display_get_current_time_roundtrip (self->display));
    }

  return g_variant_new ("()");
}

static GVariant *
method_move_window_to_workspace (MetaIpc  *self,
                                 GVariant *params,
                                 GError  **error)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();
  MetaWindow *window;
  const char *output;
  guint64 id;
  guint index;
  gboolean follow;
  int monitor;

  g_variant_get (params, "(t&sub)", &id, &output, &index, &follow);
  window = lookup_window (self, id, error);
  if (!window || !parse_output (self, output, &monitor, error))
    return NULL;

  if (index < 1)
    {
      g_set_error_literal (error, META_IPC_ERROR, META_IPC_ERROR_INVALID_ARGS,
                           "Workspace index is 1-based");
      return NULL;
    }

  if (layout)
    {
      if (!meta_layout_manager_move_window_to (layout, window, monitor,
                                               index - 1, follow))
        {
          g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_NOT_FOUND,
                       "Window %" G_GUINT64_FORMAT " cannot go to workspace %u of output '%s'",
                       id, index, output);
          return NULL;
        }
    }
  else
    {
      MetaWorkspaceManager *wm = meta_display_get_workspace_manager (self->display);
      MetaWorkspace *ws = meta_workspace_manager_get_workspace_by_index (wm, index - 1);

      if (!ws)
        {
          g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_NOT_FOUND,
                       "No workspace %u", index);
          return NULL;
        }
      meta_window_change_workspace (window, ws);
      if (follow)
        meta_workspace_activate (ws, meta_display_get_current_time_roundtrip (self->display));
    }

  return g_variant_new ("()");
}

static GVariant *
method_set_window_geometry (MetaIpc  *self,
                            GVariant *params,
                            GError  **error)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();
  MetaWindow *window;
  guint64 id;
  int x, y, w, h;
  gboolean floating;

  g_variant_get (params, "(t(iiii))", &id, &x, &y, &w, &h);
  window = lookup_window (self, id, error);
  if (!window)
    return NULL;

  if (w < 1 || h < 1)
    {
      g_set_error_literal (error, META_IPC_ERROR, META_IPC_ERROR_INVALID_ARGS,
                           "Width and height must be positive");
      return NULL;
    }

  /* The tiler would undo the change on its next pass. */
  if (layout &&
      meta_layout_manager_get_window_info (layout, window, NULL, NULL, &floating, NULL) &&
      !floating)
    {
      g_set_error_literal (error, META_IPC_ERROR, META_IPC_ERROR_NOT_FLOATING,
                           "Window is tiled; make it floating first");
      return NULL;
    }

  if (meta_window_is_fullscreen (window))
    meta_window_unmake_fullscreen (window);
  meta_window_unmaximize (window);
  meta_window_move_resize_frame (window, TRUE, x, y, w, h);
  return g_variant_new ("()");
}

static GVariant *
method_set_window_floating (MetaIpc  *self,
                            GVariant *params,
                            GError  **error)
{
  MetaLayoutManager *layout = meta_layout_manager_get ();
  MetaWindow *window;
  guint64 id;
  gboolean floating;

  g_variant_get (params, "(tb)", &id, &floating);
  window = lookup_window (self, id, error);
  if (!window)
    return NULL;

  if (!layout)
    {
      g_set_error_literal (error, META_IPC_ERROR, META_IPC_ERROR_DISABLED,
                           "The layout system is not enabled");
      return NULL;
    }

  if (!meta_layout_manager_set_window_floating (layout, window, floating))
    {
      g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_FAILED,
                   "Window %" G_GUINT64_FORMAT " is not managed by the layout", id);
      return NULL;
    }
  return g_variant_new ("()");
}

static GVariant *
method_reload_config (MetaIpc  *self,
                      GVariant *params,
                      GError  **error)
{
  gboolean ok = read_config (self, NULL, NULL);

  /* Everything that can re-read its configuration listens for this. */
  meta_plugin_events_emit (META_PLUGIN_EVENT_CONFIG_RELOADED);
  flush (self);
  notify_sinks (self, "ConfigReloaded",
                g_variant_new ("(tb)", ++self->serial, ok));
  return g_variant_new ("()");
}

static void
on_user_active (MetaIdleMonitor *monitor,
                guint            watch_id,
                gpointer         user_data)
{
  MetaIpc *self = user_data;

  self->wake_id = 0;
  meta_monitor_manager_set_power_save_mode (self->monitor_manager,
                                            META_POWER_SAVE_ON);
}

static GVariant *
method_set_monitor_power (MetaIpc  *self,
                          GVariant *params,
                          GError  **error)
{
  MetaBackend *backend =
    meta_context_get_backend (meta_display_get_context (self->display));
  MetaIdleMonitor *idle = meta_backend_get_core_idle_monitor (backend);
  gboolean on;

  g_variant_get (params, "(b)", &on);

  if (self->wake_id)
    meta_idle_monitor_remove_watch (idle, self->wake_id);
  self->wake_id = 0;

  meta_monitor_manager_set_power_save_mode (self->monitor_manager,
                                            on ? META_POWER_SAVE_ON :
                                                 META_POWER_SAVE_OFF);
  /* Never leave the user in front of a black screen: input wakes it. */
  if (!on)
    self->wake_id = meta_idle_monitor_add_user_active_watch (idle, on_user_active,
                                                             self, NULL);
  return g_variant_new ("()");
}

static GVariant *
method_quit (MetaIpc  *self,
             GVariant *params,
             GError  **error)
{
  meta_context_terminate (meta_display_get_context (self->display));
  return g_variant_new ("()");
}

typedef GVariant * (* MethodFunc) (MetaIpc *, GVariant *, GError **);

static const struct
{
  const char *name;
  const char *in;
  MethodFunc func;
} methods[] = {
  { "GetState",    "()",  method_get_state },
  { "Dispatch",    "(s)", method_dispatch },
  { "FocusWindow", "(t)", method_focus_window },
  { "CloseWindow", "(t)", method_close_window },
  { "QuitApp",     "(s)", method_quit_app },
  { "SwitchWorkspace",      "(su)",     method_switch_workspace },
  { "MoveWindowToWorkspace", "(tsub)",  method_move_window_to_workspace },
  { "SetWindowGeometry",    "(t(iiii))", method_set_window_geometry },
  { "SetWindowFloating",    "(tb)",     method_set_window_floating },
  { "ReloadConfig",         "()",       method_reload_config },
  /* Not in the D-Bus interface: for the sockets that emulate other
   * compositors (and the JSON socket). */
  { "SetMonitorPower",      "(b)",      method_set_monitor_power },
  { "Quit",                 "()",       method_quit },
};

gboolean
meta_ipc_get_import_env (MetaIpc *self)
{
  return self->import_env;
}

MetaPlugin *
meta_ipc_get_plugin (MetaIpc *self)
{
  return self->plugin;
}

const char *
meta_ipc_method_signature (const char *method)
{
  int i;

  for (i = 0; i < G_N_ELEMENTS (methods); i++)
    {
      if (g_str_equal (methods[i].name, method))
        return methods[i].in;
    }
  return NULL;
}

const char *
meta_ipc_error_name (const GError *error)
{
  static const char *const names[] = {
    "NotFound", "InvalidArgs", "Disabled", "NotFloating", "Denied", "Failed",
  };

  if (error && error->domain == META_IPC_ERROR &&
      error->code >= 0 && error->code < G_N_ELEMENTS (names))
    return names[error->code];
  return "Failed";
}

GVariant *
meta_ipc_call (MetaIpc     *self,
               const char  *method,
               GVariant    *params,
               GError     **error)
{
  g_autoptr (GVariant) empty = NULL;
  int i;

  /* While locked only read-only state may be queried, plus blanking: idle
   * daemons switch the screens off behind the lock screen. */
  if (meta_session_lock_is_active () && !g_str_equal (method, "GetState") &&
      !g_str_equal (method, "SetMonitorPower"))
    {
      g_set_error_literal (error, META_IPC_ERROR, META_IPC_ERROR_DENIED,
                           "The session is locked");
      return NULL;
    }

  for (i = 0; i < G_N_ELEMENTS (methods); i++)
    {
      if (!g_str_equal (methods[i].name, method))
        continue;

      if (!params)
        params = empty = g_variant_ref_sink (g_variant_new ("()"));

      if (!g_variant_is_of_type (params, G_VARIANT_TYPE (methods[i].in)))
        {
          g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_INVALID_ARGS,
                       "%s expects arguments of type %s", method, methods[i].in);
          return NULL;
        }

      return methods[i].func (self, params, error);
    }

  g_set_error (error, META_IPC_ERROR, META_IPC_ERROR_INVALID_ARGS,
               "Unknown method '%s'", method);
  return NULL;
}

GVariant *
meta_ipc_get_property (MetaIpc    *self,
                       const char *name)
{
  if (g_str_equal (name, "Version"))
    return g_variant_new_uint32 (META_IPC_VERSION);

  if (g_str_equal (name, "Serial"))
    {
      flush (self);
      return g_variant_new_uint64 (self->serial);
    }

  if (g_str_equal (name, "Locked"))
    return g_variant_new_boolean (meta_session_lock_is_active ());

  if (g_str_equal (name, "ExecAllowed"))
    return g_variant_new_boolean (self->allow_exec);

  if (g_str_equal (name, "Features"))
    {
      GVariantBuilder b;

      g_variant_builder_init (&b, G_VARIANT_TYPE ("as"));
      g_variant_builder_add (&b, "s", "state");
      g_variant_builder_add (&b, "s", "dispatch");
      if (meta_layout_manager_get ())
        g_variant_builder_add (&b, "s", "layout");
      if (self->allow_exec)
        g_variant_builder_add (&b, "s", "exec");
      return g_variant_builder_end (&b);
    }

  return NULL;
}

/* --- listeners / lifecycle ---------------------------------------------- */

guint
meta_ipc_add_listener (MetaIpc          *self,
                       MetaIpcEventFunc  func,
                       gpointer          user_data)
{
  Sink *sink = g_new0 (Sink, 1);

  sink->id = ++self->next_sink_id;
  sink->func = func;
  sink->user_data = user_data;
  g_ptr_array_add (self->sinks, sink);
  return sink->id;
}

void
meta_ipc_remove_listener (MetaIpc *self,
                          guint    id)
{
  guint i;

  for (i = 0; i < self->sinks->len; i++)
    {
      Sink *sink = g_ptr_array_index (self->sinks, i);

      if (sink->id == id)
        {
          g_ptr_array_remove_index (self->sinks, i);
          return;
        }
    }
}

/* NULL out parameters are fine (reload). Returns FALSE if there is no usable
 * config file; on reload the previous settings are then kept. */
static gboolean
read_config (MetaIpc  *self,
             gboolean *want_dbus,
             gboolean *want_socket)
{
  g_autoptr (JsonParser) parser = meta_plugin_config_load ();
  JsonNode *root = parser ? json_parser_get_root (parser) : NULL;
  JsonObject *cfg = NULL;
  gboolean dbus_dummy, socket_dummy;

  if (!want_dbus)
    {
      /* Reload: keep what we have unless there is a usable file. */
      if (!root)
        return FALSE;
      want_dbus = &dbus_dummy;
      want_socket = &socket_dummy;
    }

  *want_dbus = TRUE;
  *want_socket = FALSE;
  self->allow_exec = FALSE;
  self->want_wayland = FALSE;
  self->want_i3 = FALSE;
  self->want_niri = FALSE;
  self->import_env = TRUE;

  if (root && JSON_NODE_HOLDS_OBJECT (root) &&
      json_object_has_member (json_node_get_object (root), "ipc"))
    {
      JsonNode *node = json_object_get_member (json_node_get_object (root), "ipc");

      if (JSON_NODE_HOLDS_OBJECT (node))
        cfg = json_node_get_object (node);
      else
        g_warning ("'ipc' must be an object");
    }

  if (!cfg)
    return root != NULL;

  *want_dbus = json_object_get_boolean_member_with_default (cfg, "dbus", TRUE);
  *want_socket = json_object_get_boolean_member_with_default (cfg, "socket", FALSE);
  self->allow_exec = json_object_get_boolean_member_with_default (cfg, "allow_exec", FALSE);
  self->want_wayland = json_object_get_boolean_member_with_default (cfg, "wayland", FALSE);
  self->want_i3 = json_object_get_boolean_member_with_default (cfg, "i3", FALSE);
  self->want_niri = json_object_get_boolean_member_with_default (cfg, "niri", FALSE);
  self->import_env = json_object_get_boolean_member_with_default (cfg, "import_env", TRUE);
  return TRUE;
}

MetaIpc *
meta_ipc_new (MetaPlugin *plugin)
{
  MetaIpc *self;
  MetaContext *context;
  MetaBackend *backend;
  gboolean want_dbus, want_socket;
  GList *windows, *l;

  self = g_new0 (MetaIpc, 1);
  read_config (self, &want_dbus, &want_socket);

  if (!want_dbus && !want_socket && !self->want_wayland && !self->want_i3 &&
      !self->want_niri)
    {
      g_free (self);
      return NULL;
    }

  self->plugin = plugin;
  self->display = meta_plugin_get_display (plugin);
  context = meta_display_get_context (self->display);
  backend = meta_context_get_backend (context);
  self->monitor_manager = meta_backend_get_monitor_manager (backend);
  self->workspace_manager = meta_display_get_workspace_manager (self->display);
  self->sinks = g_ptr_array_new_with_free_func (g_free);

  /* Baseline: what exists now is not an event. */
  snapshot_take (self, &self->snap);

  self->created_id = g_signal_connect (self->display, "window-created",
                                      G_CALLBACK (on_window_created), self);
  self->focus_id = g_signal_connect_swapped (self->display, "notify::focus-window",
                                             G_CALLBACK (mark_dirty), self);
  self->workareas_id = g_signal_connect_swapped (self->display, "workareas-changed",
                                                 G_CALLBACK (mark_dirty), self);
  self->monitors_id = g_signal_connect_swapped (self->monitor_manager, "monitors-changed",
                                                G_CALLBACK (mark_dirty), self);
  self->ws_active_id = g_signal_connect_swapped (self->workspace_manager,
                                                 "active-workspace-changed",
                                                 G_CALLBACK (mark_dirty), self);
  self->ws_added_id = g_signal_connect_swapped (self->workspace_manager, "workspace-added",
                                                G_CALLBACK (mark_dirty), self);
  self->ws_removed_id = g_signal_connect_swapped (self->workspace_manager, "workspace-removed",
                                                  G_CALLBACK (mark_dirty), self);
  self->events_id = meta_plugin_events_connect (on_plugin_event, self);

  windows = meta_display_list_all_windows (self->display);
  for (l = windows; l; l = l->next)
    watch_window (self, l->data);
  g_list_free (windows);

  if (want_dbus)
    self->dbus = meta_ipc_dbus_new (self);
  if (want_socket)
    self->socket = meta_ipc_socket_new (self, self->import_env);

  if (self->want_i3)
    self->i3 = meta_ipc_i3_new (self, self->import_env);

  if (self->want_niri)
    self->niri = meta_ipc_niri_new (self, self->import_env);

  if (self->want_wayland)
    {
      self->toplevels = meta_ipc_toplevel_list_new (self);
      self->workspaces = meta_ipc_workspaces_new (self);
      self->wlr_toplevels = meta_ipc_wlr_toplevels_new (self);
    }

  want_socket = self->socket != NULL;
  g_message ("IPC: enabled (%s%s%s%s%s)", want_dbus ? "D-Bus" : "",
             want_dbus && want_socket ? ", " : "", want_socket ? "socket" : "",
             (want_dbus || want_socket) && self->toplevels ? ", " : "",
             self->toplevels ? "Wayland" : "");
  if (self->allow_exec)
    g_message ("IPC: exec allowed");
  return self;
}

void
meta_ipc_free (MetaIpc *self)
{
  GList *windows, *l;

  if (!self)
    return;

  g_clear_pointer (&self->wlr_toplevels, meta_ipc_wlr_toplevels_free);
  g_clear_pointer (&self->workspaces, meta_ipc_workspaces_free);
  g_clear_pointer (&self->toplevels, meta_ipc_toplevel_list_free);
  g_clear_pointer (&self->niri, meta_ipc_niri_free);
  g_clear_pointer (&self->i3, meta_ipc_i3_free);
  if (self->wake_id)
    meta_idle_monitor_remove_watch (meta_backend_get_core_idle_monitor (
                                      meta_context_get_backend (meta_display_get_context (self->display))),
                                    self->wake_id);
  g_clear_pointer (&self->socket, meta_ipc_socket_free);
  g_clear_pointer (&self->dbus, meta_ipc_dbus_free);

  g_clear_handle_id (&self->flush_id, g_source_remove);
  meta_plugin_events_disconnect (self->events_id);
  g_clear_signal_handler (&self->created_id, self->display);
  g_clear_signal_handler (&self->focus_id, self->display);
  g_clear_signal_handler (&self->workareas_id, self->display);
  g_clear_signal_handler (&self->monitors_id, self->monitor_manager);
  g_clear_signal_handler (&self->ws_active_id, self->workspace_manager);
  g_clear_signal_handler (&self->ws_added_id, self->workspace_manager);
  g_clear_signal_handler (&self->ws_removed_id, self->workspace_manager);

  windows = meta_display_list_all_windows (self->display);
  for (l = windows; l; l = l->next)
    g_signal_handlers_disconnect_by_data (l->data, self);
  g_list_free (windows);

  snapshot_clear (&self->snap);
  g_clear_pointer (&self->sinks, g_ptr_array_unref);
  g_free (self);
}
