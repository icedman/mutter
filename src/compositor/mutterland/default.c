/* -*- mode: C; c-file-style: "gnu"; indent-tabs-mode: nil; -*- */

/*
 * Copyright (c) 2008 Intel Corp.
 *
 * Author: Tomas Frydrych <tf@linux.intel.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://www.gnu.org/licenses/>.
 */

#include "config.h"

#include <math.h>

#include "meta/display.h"

#include <glib/gi18n-lib.h>
#include <gmodule.h>
#include <string.h>

#include "clutter/clutter.h"
#include "meta/meta-backend.h"
#include "meta/meta-background-actor.h"
#include "meta/meta-background-content.h"
#include "meta/meta-background-group.h"
#include "meta/meta-workspace-manager.h"
#include "meta/meta-context.h"
#include "meta/meta-monitor-manager.h"
#include "meta/meta-plugin.h"
#include "meta/util.h"
#include "meta/window.h"

#include "compositor/mutterland/gestures.h"
#include "compositor/mutterland/autostart.h"
#include "compositor/mutterland/background-effect.h"
#include "compositor/mutterland/data-control.h"
#include "compositor/mutterland/decoration-reload.h"
#include "compositor/mutterland/gamma-control.h"
#include "compositor/mutterland/output-power.h"
#include "compositor/mutterland/introspect.h"
#include "compositor/mutterland/screencopy.h"
#include "compositor/mutterland/output-management.h"
#include "compositor/mutterland/ipc-core.h"
#include "compositor/mutterland/keybindings.h"
#include "compositor/mutterland/layer-shell.h"
#include "compositor/mutterland/wallpaper.h"
#include "compositor/mutterland/window-behavior.h"
#include "compositor/mutterland/window-border.h"
#include "compositor/mutterland/layout-anim.h"
#include "compositor/mutterland/layout-manager.h"
#include "compositor/mutterland/workspace-grab.h"
#include "compositor/mutterland/session-lock.h"
#include "compositor/mutterland/titlebar.h"
#include "compositor/mutterland/xdg-decoration.h"
#include "compositor/mutterland/idle-notify.h"

typedef enum
{
  ANIMATION_DESTROY,
  ANIMATION_MINIMIZE,
  ANIMATION_MAP,
  ANIMATION_SIZE_CHANGE,
  ANIMATION_SWITCH,
} Animation;

static unsigned int animation_durations[] = {
  150, /* destroy */
  250, /* minimize */
  150, /* map */
  250, /* size_change */
  500, /* switch */
};

#define ACTOR_DATA_KEY "MCCP-Default-actor-data"
#define DISPLAY_TILE_PREVIEW_DATA_KEY "MCCP-Default-display-tile-preview-data"

#define META_TYPE_DEFAULT_PLUGIN            (meta_default_plugin_get_type ())
#define META_DEFAULT_PLUGIN(obj)            (G_TYPE_CHECK_INSTANCE_CAST ((obj), META_TYPE_DEFAULT_PLUGIN, MetaDefaultPlugin))
#define META_DEFAULT_PLUGIN_CLASS(klass)    (G_TYPE_CHECK_CLASS_CAST ((klass),  META_TYPE_DEFAULT_PLUGIN, MetaDefaultPluginClass))
#define META_IS_DEFAULT_PLUGIN(obj)         (G_TYPE_CHECK_INSTANCE_TYPE ((obj), META_DEFAULT_PLUGIN_TYPE))
#define META_IS_DEFAULT_PLUGIN_CLASS(klass) (G_TYPE_CHECK_CLASS_TYPE ((klass),  META_TYPE_DEFAULT_PLUGIN))
#define META_DEFAULT_PLUGIN_GET_CLASS(obj)  (G_TYPE_INSTANCE_GET_CLASS ((obj),  META_TYPE_DEFAULT_PLUGIN, MetaDefaultPluginClass))

typedef struct _MetaDefaultPlugin        MetaDefaultPlugin;
typedef struct _MetaDefaultPluginClass   MetaDefaultPluginClass;
typedef struct _MetaDefaultPluginPrivate MetaDefaultPluginPrivate;

struct _MetaDefaultPlugin
{
  MetaPlugin parent;

  MetaDefaultPluginPrivate *priv;
};

struct _MetaDefaultPluginClass
{
  MetaPluginClass parent_class;
};

static GQuark actor_data_quark = 0;
static GQuark display_tile_preview_data_quark = 0;

static void start      (MetaPlugin      *plugin);
static void minimize   (MetaPlugin      *plugin,
                        MetaWindowActor *actor);
static void map        (MetaPlugin      *plugin,
                        MetaWindowActor *actor);
static void size_change (MetaPlugin      *plugin,
                         MetaWindowActor *actor,
                         MetaSizeChange   which_change,
                         MtkRectangle    *old_frame_rect,
                         MtkRectangle    *old_buffer_rect);
static void size_changed (MetaPlugin      *plugin,
                          MetaWindowActor *actor);
static void destroy    (MetaPlugin      *plugin,
                        MetaWindowActor *actor);

static void switch_workspace (MetaPlugin          *plugin,
                              gint                 from,
                              gint                 to,
                              MetaMotionDirection  direction);

static void kill_window_effects   (MetaPlugin      *plugin,
                                   MetaWindowActor *actor);
static void kill_switch_workspace (MetaPlugin      *plugin);

static void show_tile_preview (MetaPlugin   *plugin,
                               MetaWindow   *window,
                               MtkRectangle *tile_rect,
                               int           tile_monitor_number);
static void hide_tile_preview (MetaPlugin      *plugin);

/*
 * Plugin private data that we store in the .plugin_private member.
 */
struct _MetaDefaultPluginPrivate
{
  /* Valid only when switch_workspace effect is in progress */
  ClutterTimeline       *tml_switch_workspace1;
  ClutterTimeline       *tml_switch_workspace2;
  ClutterActor          *desktop1;
  ClutterActor          *desktop2;

  /* Interactive (gesture driven) workspace switch: panels for the previous,
   * current and next workspace. */
  ClutterActor          *grab_panels[3];
  ClutterTimeline       *tml_grab[3];
  gboolean               grab_active;
  gboolean               grab_committing;
  gboolean               grab_completes_switch;
  float                  grab_offset;

  ClutterActor          *background_group;

  MetaKeymapDescription *keymap_description;

  MetaLayerShell *layer_shell;
  MetaWallpaper *wallpaper;
  MetaKeybindings *keybindings;
  MetaGestures *gestures;
  MetaLayoutManager *layout;
  MetaIpc *ipc;
  MetaAutostart *autostart;
  MetaXdgDecoration *xdg_decoration;
  MetaTitlebar *titlebar;
  MetaIdleNotify *idle_notify;
  MetaOutputManagement *output_management;
  MetaGammaControl *gamma_control;
  MetaOutputPower *output_power;
  MetaScreencopy *screencopy;
  MetaIntrospect *introspect;
  MetaDataControl *data_control;
  MetaBackgroundEffect *background_effect;
  MetaSessionLock *session_lock;
  MetaBorderStyle border_style;
  MetaDecorationReload *decoration_reload;
};

static gboolean
keybinding_filter (MetaPlugin     *plugin,
                   MetaKeyBinding *binding)
{
  /* While locked no compositor keybinding fires; the key goes on to the
   * lock surface instead. */
  return meta_session_lock_is_active ();
}

META_PLUGIN_DECLARE_WITH_CODE (MetaDefaultPlugin, meta_default_plugin,
                               G_ADD_PRIVATE_DYNAMIC (MetaDefaultPlugin));

/*
 * Per actor private data we attach to each actor.
 */
typedef struct _ActorPrivate
{
  ClutterActor *orig_parent;

  ClutterTimeline *tml_minimize;
  ClutterTimeline *tml_destroy;
  ClutterTimeline *tml_map;
  ClutterTimeline *tml_size_changed;

  MtkRectangle old_buffer_rect;
  ClutterActor *actor_clone;
  guint size_guard_id;      /* thaws a frozen actor whose size-changed never came */
} ActorPrivate;

/* callback data for when animations complete */
typedef struct
{
  ClutterActor *actor;
  MetaPlugin *plugin;
} EffectCompleteData;


typedef struct _DisplayTilePreview
{
  ClutterActor   *actor;

  MtkRectangle   tile_rect;
} DisplayTilePreview;

static void
meta_default_plugin_finalize (GObject *object)
{
  MetaDefaultPluginPrivate *priv = META_DEFAULT_PLUGIN (object)->priv;

  g_clear_pointer (&priv->autostart, meta_autostart_free);
  g_clear_pointer (&priv->decoration_reload, meta_decoration_reload_free);
  g_clear_pointer (&priv->ipc, meta_ipc_free);
  g_clear_pointer (&priv->layer_shell, meta_layer_shell_free);
  g_clear_pointer (&priv->gestures, meta_gestures_free);
  g_clear_pointer (&priv->layout, meta_layout_manager_free);
  g_clear_pointer (&priv->keybindings, meta_keybindings_free);
  g_clear_pointer (&priv->wallpaper, meta_wallpaper_free);
  g_clear_pointer (&priv->session_lock, meta_session_lock_free);
  g_clear_pointer (&priv->background_effect, meta_background_effect_free);
  g_clear_pointer (&priv->data_control, meta_data_control_free);
  g_clear_pointer (&priv->screencopy, meta_screencopy_free);
  g_clear_pointer (&priv->introspect, meta_introspect_free);
  g_clear_pointer (&priv->gamma_control, meta_gamma_control_free);
  g_clear_pointer (&priv->output_power, meta_output_power_free);
  g_clear_pointer (&priv->output_management, meta_output_management_free);
  g_clear_pointer (&priv->idle_notify, meta_idle_notify_free);
  g_clear_pointer (&priv->xdg_decoration, meta_xdg_decoration_free);
  g_clear_pointer (&priv->titlebar, meta_titlebar_free);
  g_clear_pointer (&priv->keymap_description, meta_keymap_description_unref);

  G_OBJECT_CLASS (meta_default_plugin_parent_class)->finalize (object);
}

static void
meta_default_plugin_class_init (MetaDefaultPluginClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  MetaPluginClass *plugin_class  = META_PLUGIN_CLASS (klass);

  object_class->finalize = meta_default_plugin_finalize;

  plugin_class->start            = start;
  plugin_class->map              = map;
  plugin_class->minimize         = minimize;
  plugin_class->size_change      = size_change;
  plugin_class->size_changed     = size_changed;
  plugin_class->destroy          = destroy;
  plugin_class->switch_workspace = switch_workspace;
  plugin_class->show_tile_preview = show_tile_preview;
  plugin_class->hide_tile_preview = hide_tile_preview;
  plugin_class->kill_window_effects   = kill_window_effects;
  plugin_class->kill_switch_workspace = kill_switch_workspace;
  plugin_class->keybinding_filter = keybinding_filter;
}

static void
meta_default_plugin_init (MetaDefaultPlugin *self)
{
  MetaDefaultPluginPrivate *priv;

  self->priv = priv = meta_default_plugin_get_instance_private (self);
}

/*
 * Actor private data accessor
 */
static void
free_actor_private (gpointer data)
{
  if (G_LIKELY (data != NULL))
    {
      ActorPrivate *apriv = data;

      g_clear_handle_id (&apriv->size_guard_id, g_source_remove);
      g_free (data);
    }
}

static ActorPrivate *
get_actor_private (MetaWindowActor *actor)
{
  ActorPrivate *priv = g_object_get_qdata (G_OBJECT (actor), actor_data_quark);

  if (G_UNLIKELY (actor_data_quark == 0))
    actor_data_quark = g_quark_from_static_string (ACTOR_DATA_KEY);

  if (G_UNLIKELY (!priv))
    {
      priv = g_new0 (ActorPrivate, 1);

      g_object_set_qdata_full (G_OBJECT (actor),
                               actor_data_quark, priv,
                               free_actor_private);
    }

  return priv;
}

static gboolean
is_animations_disabled (void)
{
  return !layout_anim_enabled ();
}

static unsigned int
get_animation_duration (Animation animation)
{
  if (is_animations_disabled ())
    return 0;

  if (animation == ANIMATION_MAP && layout_anim_spring_enabled ())
    return layout_anim_spring_duration ();

  return animation_durations[animation];
}

static ClutterTimeline *
actor_animate (ClutterActor         *actor,
               ClutterAnimationMode  mode,
               Animation             animation,
               const gchar          *first_property,
               ...)
{
  va_list args;
  ClutterTransition *transition;

  clutter_actor_save_easing_state (actor);
  clutter_actor_set_easing_mode (actor, mode);
  clutter_actor_set_easing_duration (actor, get_animation_duration (animation));

  va_start (args, first_property);
  g_object_set_valist (G_OBJECT (actor), first_property, args);
  va_end (args);

  transition = clutter_actor_get_transition (actor, first_property);

  clutter_actor_restore_easing_state (actor);

  return CLUTTER_TIMELINE (transition);
}

static void
on_switch_workspace_effect_stopped (ClutterTimeline *timeline,
                                    gboolean         is_finished,
                                    gpointer         data)
{
  MetaPlugin               *plugin  = META_PLUGIN (data);
  MetaDefaultPluginPrivate *priv = META_DEFAULT_PLUGIN (plugin)->priv;
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaCompositor *compositor = meta_display_get_compositor (display);
  GList *l = meta_compositor_get_window_actors (compositor);

  while (l)
    {
      ClutterActor *a = l->data;
      MetaWindowActor *window_actor = META_WINDOW_ACTOR (a);
      ActorPrivate *apriv = get_actor_private (window_actor);

      if (apriv->orig_parent)
        {
          g_object_ref (a);
          clutter_actor_remove_child (clutter_actor_get_parent (a), a);
          clutter_actor_add_child (apriv->orig_parent, a);
          g_object_unref (a);
          apriv->orig_parent = NULL;
        }

      l = l->next;
    }

  clutter_actor_destroy (priv->desktop1);
  clutter_actor_destroy (priv->desktop2);

  priv->tml_switch_workspace1 = NULL;
  priv->tml_switch_workspace2 = NULL;
  priv->desktop1 = NULL;
  priv->desktop2 = NULL;

  meta_plugin_switch_workspace_completed (plugin);
}

static void
init_keymap (MetaDefaultPlugin *self,
             MetaBackend       *backend)
{
  MetaDefaultPluginPrivate *priv = self->priv;
  g_autoptr (GError) error = NULL;
  g_autoptr (GDBusProxy) proxy = NULL;
  g_autoptr (GVariant) result = NULL;
  g_autoptr (GVariant) props = NULL;
  g_autofree char *x11_layout = NULL;
  g_autofree char *x11_options = NULL;
  g_autofree char *x11_variant = NULL;
  g_autofree char *x11_model = NULL;
  g_autoptr (MetaKeymapDescription) keymap_description = NULL;

  proxy = g_dbus_proxy_new_for_bus_sync (G_BUS_TYPE_SYSTEM,
                                         (G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES |
                                          G_DBUS_PROXY_FLAGS_DO_NOT_CONNECT_SIGNALS),
                                         NULL,
                                         "org.freedesktop.locale1",
                                         "/org/freedesktop/locale1",
                                         "org.freedesktop.DBus.Properties",
                                         NULL,
                                         &error);
  if (!proxy)
    {
      g_warning ("Failed to acquire org.freedesktop.locale1 proxy: %s",
                 error->message);
      return;
    }

  result = g_dbus_proxy_call_sync (proxy,
                                   "GetAll",
                                   g_variant_new ("(s)",
                                                  "org.freedesktop.locale1"),
                                   G_DBUS_CALL_FLAGS_NONE,
                                   100,
                                   NULL,
                                   &error);
  if (!result)
    {
      g_warning ("Failed to retrieve locale properties: %s", error->message);
      return;
    }

  props = g_variant_get_child_value (result, 0);
  if (!props)
    {
      g_warning ("No locale properties found");
      return;
    }

  if (!g_variant_lookup (props, "X11Layout", "s", &x11_layout))
    x11_layout = g_strdup ("us");

  if (!g_variant_lookup (props, "X11Options", "s", &x11_options))
    x11_options = g_strdup ("");

  if (!g_variant_lookup (props, "X11Variant", "s", &x11_variant))
    x11_variant = g_strdup ("");

  if (!g_variant_lookup (props, "X11Model", "s", &x11_model))
    x11_model = g_strdup ("");

  keymap_description = meta_keymap_description_new_from_rules (x11_model,
                                                               x11_layout,
                                                               x11_variant,
                                                               x11_options,
                                                               NULL, NULL);

  meta_backend_set_keymap_async (backend,
                                 keymap_description, 0,
                                 NULL, NULL, NULL);


  priv->keymap_description = meta_keymap_description_ref (keymap_description);
}

static void
prepare_shutdown (MetaBackend       *backend,
                  MetaDefaultPlugin *plugin)
{
  kill_switch_workspace (META_PLUGIN (plugin));
}

static MetaKeymapDescription *
on_reset_keymap_description (MetaBackend       *backend,
                             MetaDefaultPlugin *self)
{
  MetaDefaultPluginPrivate *priv = self->priv;

  if (priv->keymap_description)
    return meta_keymap_description_ref (priv->keymap_description);
  else
    return NULL;
}

/*
 * When run as a managed session (MUTTERLAND_SESSION=1, set by
 * mutterland.service), publish the compositor's environment to systemd and
 * D-Bus activation so that portals and other activated services see the right
 * WAYLAND_DISPLAY/DISPLAY/XDG_CURRENT_DESKTOP. Mutter itself only pushes these
 * to org.gnome.SessionManager, which does not exist here. Not done for nested
 * or test runs, which would otherwise clobber the real session's environment.
 */
static void
import_session_environment (gboolean import_sockets)
{
  /* Import the environment, wait until mutter owns the bus names that portal
   * backends probe at startup (they decide once whether the display server is
   * usable), then tell systemd (Type=notify) that the session is ready. */
  static const char script[] =
    "dbus-update-activation-environment --systemd WAYLAND_DISPLAY DISPLAY "
    "XAUTHORITY XDG_CURRENT_DESKTOP XDG_SESSION_TYPE XDG_SESSION_DESKTOP; "
    /* The IPC sockets too, before ready: services of
     * graphical-session.target (a shell) start right after it. */
    "if [ \"$1\" = sockets ]; then "
    "for v in MUTTERLAND_SOCKET SWAYSOCK I3SOCK NIRI_SOCKET; do "
    "eval \"[ -n \\\"\\${$v-}\\\" ]\" && dbus-update-activation-environment --systemd $v; "
    "done; fi; "
    "for name in org.gnome.Mutter.ServiceChannel org.gnome.Mutter.ScreenCast; do "
    "i=0; while [ $i -lt 100 ] && ! busctl --user status $name >/dev/null 2>&1; "
    "do sleep 0.1; i=$((i+1)); done; done; "
    "[ -n \"$NOTIFY_SOCKET\" ] && systemd-notify --ready; true";
  const char *argv[] = { "/bin/sh", "-c", script, "sh",
                         import_sockets ? "sockets" : "", NULL };
  g_autoptr (GError) error = NULL;

  if (g_strcmp0 (g_getenv ("MUTTERLAND_SESSION"), "1") != 0)
    return;

  if (!g_spawn_async (NULL, (char **) argv, NULL,
                      G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL, NULL, &error))
    g_warning ("Failed to import session environment: %s", error->message);
}

static void
start (MetaPlugin *plugin)
{
  MetaDefaultPlugin *self = META_DEFAULT_PLUGIN (plugin);
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaContext *context = meta_display_get_context (display);
  MetaBackend *backend = meta_context_get_backend (context);
  MetaCompositor *compositor = meta_display_get_compositor (display);

  self->priv->background_group = meta_background_group_new ();
  clutter_actor_insert_child_below (meta_compositor_get_window_group (compositor),
                                    self->priv->background_group, NULL);

  self->priv->wallpaper = meta_wallpaper_new (plugin,
                                              self->priv->background_group);

  g_signal_connect (backend, "reset-keymap-description",
                    G_CALLBACK (on_reset_keymap_description), self);

  g_signal_connect (backend, "prepare-shutdown",
                    G_CALLBACK (prepare_shutdown),
                    self);

  init_keymap (self, backend);

  self->priv->layer_shell = meta_layer_shell_new (plugin);
  self->priv->titlebar = meta_titlebar_new (plugin);
  self->priv->xdg_decoration = meta_xdg_decoration_new (plugin);
  self->priv->idle_notify = meta_idle_notify_new (plugin);
  self->priv->output_management = meta_output_management_new (plugin);
  self->priv->gamma_control = meta_gamma_control_new (plugin);
  self->priv->output_power = meta_output_power_new (plugin);
  self->priv->screencopy = meta_screencopy_new (plugin);
  self->priv->introspect = meta_introspect_new (plugin);
  self->priv->data_control = meta_data_control_new (plugin);
  self->priv->background_effect = meta_background_effect_new (plugin);
  self->priv->session_lock = meta_session_lock_new (plugin);
  meta_border_style_load (&self->priv->border_style);
  meta_window_behavior_load ();
  self->priv->decoration_reload =
    meta_decoration_reload_new (plugin, self->priv->titlebar,
                                &self->priv->border_style);
  self->priv->keybindings = meta_keybindings_new (plugin);
  self->priv->gestures = meta_gestures_new (plugin);
  self->priv->layout = meta_layout_manager_new (plugin);
  self->priv->ipc = meta_ipc_new (plugin);
  import_session_environment (self->priv->ipc &&
                              meta_ipc_get_import_env (self->priv->ipc));
  self->priv->autostart = meta_autostart_new (plugin);

  clutter_actor_show (meta_backend_get_stage (backend));
}

/*
 * Interactive workspace switch (touchpad gestures). The previous, current and
 * next workspaces are placed in three panels one screen apart and the panels
 * are translated while the gesture runs. On commit the compositor's regular
 * switch_workspace() is called by meta_workspace_activate() and finishes the
 * slide; on cancel the panels animate back.
 */
#define GRAB_PANELS 3

static void
grab_release (MetaPlugin *plugin)
{
  MetaDefaultPluginPrivate *priv = META_DEFAULT_PLUGIN (plugin)->priv;
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaCompositor *compositor = meta_display_get_compositor (display);
  MetaWorkspaceManager *wm = meta_display_get_workspace_manager (display);
  MetaWorkspace *active = meta_workspace_manager_get_active_workspace (wm);
  GList *l;
  int i;

  if (!priv->grab_active)
    return;

  for (l = meta_compositor_get_window_actors (compositor); l; l = l->next)
    {
      MetaWindowActor *window_actor = l->data;
      ActorPrivate *apriv = get_actor_private (window_actor);
      ClutterActor *a = CLUTTER_ACTOR (window_actor);
      MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
      MetaWorkspace *workspace = meta_window_get_workspace (window);

      if (apriv->orig_parent)
        {
          g_object_ref (a);
          clutter_actor_remove_child (clutter_actor_get_parent (a), a);
          clutter_actor_add_child (apriv->orig_parent, a);
          g_object_unref (a);
          apriv->orig_parent = NULL;
        }

      if (!workspace || meta_window_is_on_all_workspaces (window))
        continue;

      if (workspace == active && !meta_window_is_hidden (window))
        clutter_actor_show (a);
      else
        clutter_actor_hide (a);
    }

  for (i = 0; i < GRAB_PANELS; i++)
    {
      g_clear_pointer (&priv->grab_panels[i], clutter_actor_destroy);
      priv->tml_grab[i] = NULL;
    }

  priv->grab_active = FALSE;
  priv->grab_offset = 0;
}

static void
on_grab_animation_stopped (ClutterTimeline *timeline,
                           gboolean         is_finished,
                           gpointer         data)
{
  MetaPlugin *plugin = META_PLUGIN (data);
  MetaDefaultPluginPrivate *priv = META_DEFAULT_PLUGIN (plugin)->priv;
  gboolean completes = priv->grab_completes_switch;

  priv->grab_completes_switch = FALSE;
  grab_release (plugin);

  if (completes)
    meta_plugin_switch_workspace_completed (plugin);
}

/* direction: -1 previous, 1 next, 0 back to the current workspace. */
static void
grab_run (MetaPlugin *plugin,
          int         direction,
          gboolean    completes_switch)
{
  MetaDefaultPluginPrivate *priv = META_DEFAULT_PLUGIN (plugin)->priv;
  MetaDisplay *display = meta_plugin_get_display (plugin);
  int width, height, i;
  float final_offset, remaining;
  unsigned int duration;

  meta_display_get_size (display, &width, &height);

  final_offset = -direction * (float) width;
  remaining = fabsf (final_offset - priv->grab_offset) / (float) width;
  duration = CLAMP ((unsigned int) (remaining * get_animation_duration (ANIMATION_SWITCH)),
                    100, 350);

  priv->grab_completes_switch = completes_switch;

  for (i = 0; i < GRAB_PANELS; i++)
    {
      ClutterActor *panel = priv->grab_panels[i];
      ClutterTransition *transition;

      clutter_actor_save_easing_state (panel);
      clutter_actor_set_easing_mode (panel, CLUTTER_EASE_OUT_QUAD);
      clutter_actor_set_easing_duration (panel, duration);
      clutter_actor_set_translation (panel,
                                     (i - 1) * (float) width + final_offset,
                                     0, 0);
      transition = clutter_actor_get_transition (panel, "translation-x");
      clutter_actor_restore_easing_state (panel);

      priv->tml_grab[i] = transition ? CLUTTER_TIMELINE (transition) : NULL;
    }

  if (priv->tml_grab[1])
    g_signal_connect (priv->tml_grab[1], "stopped",
                      G_CALLBACK (on_grab_animation_stopped), plugin);
  else
    on_grab_animation_stopped (NULL, TRUE, plugin);
}

gboolean
meta_default_plugin_grab_is_vertical (MetaPlugin *plugin)
{
  MetaDefaultPluginPrivate *priv = META_DEFAULT_PLUGIN (plugin)->priv;

  return priv->layout && meta_layout_manager_grab_is_vertical (priv->layout);
}

gboolean
meta_default_plugin_grab_begin (MetaPlugin *plugin)
{
  MetaDefaultPluginPrivate *priv = META_DEFAULT_PLUGIN (plugin)->priv;
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaCompositor *compositor = meta_display_get_compositor (display);
  MetaWorkspaceManager *wm = meta_display_get_workspace_manager (display);
  ClutterActor *stage = CLUTTER_ACTOR (meta_compositor_get_stage (compositor));
  int current = meta_workspace_manager_get_active_workspace_index (wm);
  int width, height, i;
  GList *l;

  /* Virtual workspaces slide on their own. */
  if (priv->layout)
    return meta_layout_manager_grab_begin (priv->layout);

  if (priv->grab_active || priv->tml_switch_workspace1)
    return FALSE;

  meta_display_get_size (display, &width, &height);

  for (i = 0; i < GRAB_PANELS; i++)
    {
      ClutterActor *panel = clutter_actor_new ();

      clutter_actor_set_accessible_name (panel, "Workspace gesture panel");
      clutter_actor_set_size (panel, width, height);
      clutter_actor_set_translation (panel, (i - 1) * (float) width, 0, 0);
      clutter_actor_add_child (stage, panel);
      priv->grab_panels[i] = panel;
    }

  for (l = g_list_last (meta_compositor_get_window_actors (compositor));
       l;
       l = l->prev)
    {
      MetaWindowActor *window_actor = l->data;
      ActorPrivate *apriv = get_actor_private (window_actor);
      ClutterActor *actor = CLUTTER_ACTOR (window_actor);
      MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
      MetaWorkspace *workspace = meta_window_get_workspace (window);
      int delta;

      apriv->orig_parent = NULL;

      if (!workspace)
        {
          clutter_actor_hide (actor);
          continue;
        }

      if (meta_window_is_on_all_workspaces (window))
        continue;

      delta = meta_workspace_index (workspace) - current;
      if (delta < -1 || delta > 1)
        {
          clutter_actor_hide (actor);
          continue;
        }

      if (meta_window_is_hidden (window))
        continue;

      apriv->orig_parent = clutter_actor_get_parent (actor);
      clutter_actor_show (actor);

      g_object_ref (actor);
      clutter_actor_remove_child (apriv->orig_parent, actor);
      clutter_actor_add_child (priv->grab_panels[delta + 1], actor);
      clutter_actor_set_child_below_sibling (priv->grab_panels[delta + 1],
                                             actor, NULL);
      g_object_unref (actor);
    }

  priv->grab_active = TRUE;
  priv->grab_offset = 0;
  return TRUE;
}

void
meta_default_plugin_grab_update (MetaPlugin *plugin,
                                 float       offset)
{
  MetaDefaultPluginPrivate *priv = META_DEFAULT_PLUGIN (plugin)->priv;
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaWorkspaceManager *wm = meta_display_get_workspace_manager (display);
  int current = meta_workspace_manager_get_active_workspace_index (wm);
  int n = meta_workspace_manager_get_n_workspaces (wm);
  int width, height, i;

  if (priv->layout)
    {
      meta_layout_manager_grab_update (priv->layout, offset);
      return;
    }

  if (!priv->grab_active || priv->tml_grab[1])
    return;

  /* Rubber band where there is no workspace to go to. */
  if ((offset > 0 && current == 0) || (offset < 0 && current == n - 1))
    offset *= 0.25f;

  meta_display_get_size (display, &width, &height);
  priv->grab_offset = offset;

  for (i = 0; i < GRAB_PANELS; i++)
    clutter_actor_set_translation (priv->grab_panels[i],
                                   (i - 1) * (float) width + offset, 0, 0);
}

void
meta_default_plugin_grab_end (MetaPlugin *plugin,
                              int         direction,
                              float       velocity)
{
  MetaDefaultPluginPrivate *priv = META_DEFAULT_PLUGIN (plugin)->priv;
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaWorkspaceManager *wm = meta_display_get_workspace_manager (display);
  MetaWorkspace *target = NULL;

  if (priv->layout)
    {
      meta_layout_manager_grab_end (priv->layout, direction, velocity);
      return;
    }

  if (!priv->grab_active || priv->tml_grab[1])
    return;

  if (direction != 0)
    target = meta_workspace_manager_get_workspace_by_index (
      wm, meta_workspace_manager_get_active_workspace_index (wm) + direction);

  if (!target)
    {
      grab_run (plugin, 0, FALSE);
      return;
    }

  priv->grab_committing = TRUE;
  meta_workspace_activate (target, meta_display_get_last_user_time (display));
  priv->grab_committing = FALSE;

  /* switch_workspace() was not called (or bailed out): don't leave the
   * windows stuck in the panels. */
  if (priv->grab_active && !priv->tml_grab[1])
    grab_release (plugin);
}

static void
switch_workspace (MetaPlugin *plugin,
                  gint from, gint to,
                  MetaMotionDirection direction)
{
  MetaDisplay *display;
  MetaCompositor *compositor;
  MetaDefaultPluginPrivate *priv = META_DEFAULT_PLUGIN (plugin)->priv;
  GList        *l;
  ClutterActor *stage;
  ClutterActor *workspace1, *workspace2;
  int           screen_width, screen_height;

  if (priv->grab_active)
    {
      if (priv->grab_committing && from != to)
        {
          grab_run (plugin, to > from ? 1 : -1, TRUE);
          return;
        }

      /* Someone else switched workspace under an unfinished gesture. */
      grab_release (plugin);
    }

  if (from == to)
    {
      meta_plugin_switch_workspace_completed (plugin);
      return;
    }

  display = meta_plugin_get_display (plugin);
  compositor = meta_display_get_compositor (display);
  stage = CLUTTER_ACTOR (meta_compositor_get_stage (compositor));

  meta_display_get_size (display,
                         &screen_width,
                         &screen_height);

  workspace1 = clutter_actor_new ();
  clutter_actor_set_accessible_name (workspace1, "Workspace 1");
  workspace2 = clutter_actor_new ();
  clutter_actor_set_accessible_name (workspace2, "Workspace 2");

  clutter_actor_set_pivot_point (workspace1, 1.0, 1.0);
  clutter_actor_set_size (workspace1,
                          screen_width,
                          screen_height);
  clutter_actor_set_size (workspace2,
                          screen_width,
                          screen_height);

  clutter_actor_set_scale (workspace1, 0.0, 0.0);

  clutter_actor_add_child (stage, workspace1);
  clutter_actor_add_child (stage, workspace2);

  for (l = g_list_last (meta_compositor_get_window_actors (compositor));
       l;
       l = l->prev)
    {
      MetaWindowActor *window_actor = l->data;
      ActorPrivate    *apriv	    = get_actor_private (window_actor);
      ClutterActor    *actor	    = CLUTTER_ACTOR (window_actor);
      MetaWindow      *window;
      MetaWorkspace   *workspace;
      gint             workspace_idx;

      window = meta_window_actor_get_meta_window (window_actor);
      workspace = meta_window_get_workspace (window);

      if (!workspace)
        {
          /* unmanaging window */
          clutter_actor_hide (actor);
          apriv->orig_parent = NULL;
          continue;
        }

      if (meta_window_is_on_all_workspaces (window))
        {
          /* Sticky window */
          apriv->orig_parent = NULL;
          continue;
        }

        workspace_idx = meta_workspace_index (workspace);

        if (workspace_idx == to || workspace_idx == from)
          {
            ClutterActor *parent = workspace_idx == to ? workspace1
                                                       : workspace2;
            apriv->orig_parent = clutter_actor_get_parent (actor);

            g_object_ref (actor);
            clutter_actor_remove_child (clutter_actor_get_parent (actor),
                                        actor);
            clutter_actor_add_child (parent, actor);
            clutter_actor_set_child_below_sibling (parent, actor, NULL);
            g_object_unref (actor);
            continue;
          }

        /* Window on some other desktop */
        clutter_actor_hide (actor);
        apriv->orig_parent = NULL;
    }

  priv->desktop1 = workspace1;
  priv->desktop2 = workspace2;

  priv->tml_switch_workspace1 = actor_animate (workspace1, CLUTTER_EASE_IN_SINE,
                                               ANIMATION_SWITCH,
                                               "scale-x", 1.0,
                                               "scale-y", 1.0,
                                               NULL);
  g_signal_connect (priv->tml_switch_workspace1,
                    "stopped",
                    G_CALLBACK (on_switch_workspace_effect_stopped),
                    plugin);

  priv->tml_switch_workspace2 = actor_animate (workspace2, CLUTTER_EASE_IN_SINE,
                                               ANIMATION_SWITCH,
                                               "scale-x", 0.0,
                                               "scale-y", 0.0,
                                               NULL);
}


/*
 * Minimize effect completion callback; this function restores actor state, and
 * calls the manager callback function.
 */
static void
on_minimize_effect_stopped (ClutterTimeline    *timeline,
                            gboolean            is_finished,
                            EffectCompleteData *data)
{
  /*
   * Must reverse the effect of the effect; must hide it first to ensure
   * that the restoration will not be visible.
   */
  MetaPlugin *plugin = data->plugin;
  ActorPrivate *apriv;
  MetaWindowActor *window_actor = META_WINDOW_ACTOR (data->actor);

  apriv = get_actor_private (META_WINDOW_ACTOR (data->actor));
  apriv->tml_minimize = NULL;

  clutter_actor_hide (data->actor);

  /* FIXME - we shouldn't assume the original scale, it should be saved
   * at the start of the effect */
  clutter_actor_set_scale (data->actor, 1.0, 1.0);

  /* Now notify the manager that we are done with this effect */
  meta_plugin_minimize_completed (plugin, window_actor);

  g_free (data);
}

/*
 * Simple minimize handler: it applies a scale effect (which must be reversed on
 * completion).
 */
static void
minimize (MetaPlugin *plugin, MetaWindowActor *window_actor)
{
  MetaWindowType type;
  MtkRectangle icon_geometry;
  MetaWindow *meta_window = meta_window_actor_get_meta_window (window_actor);
  ClutterTimeline *timeline = NULL;
  ClutterActor *actor  = CLUTTER_ACTOR (window_actor);


  /* Windows hidden by the layout system (inactive virtual workspace). */
  if (meta_layout_manager_skip_animation (meta_window))
    {
      meta_plugin_minimize_completed (plugin, window_actor);
      return;
    }

  type = meta_window_get_window_type (meta_window);

  if (!meta_window_get_icon_geometry(meta_window, &icon_geometry))
    {
      icon_geometry.x = 0;
      icon_geometry.y = 0;
    }

  if (type == META_WINDOW_NORMAL)
    {
      timeline = actor_animate (actor,
                                CLUTTER_EASE_IN_SINE,
                                ANIMATION_MINIMIZE,
                                "scale-x", 0.0,
                                "scale-y", 0.0,
                                "x", (double)icon_geometry.x,
                                "y", (double)icon_geometry.y,
                                NULL);
    }

  if (timeline)
    {
      EffectCompleteData *data = g_new0 (EffectCompleteData, 1);
      ActorPrivate *apriv = get_actor_private (window_actor);

      apriv->tml_minimize = timeline;
      data->plugin = plugin;
      data->actor = actor;
      g_signal_connect (apriv->tml_minimize, "stopped",
                        G_CALLBACK (on_minimize_effect_stopped),
                        data);
    }
  else
    meta_plugin_minimize_completed (plugin, window_actor);
}

#define SIZE_GUARD_MS 400

static gboolean
size_guard_cb (gpointer data)
{
  MetaWindowActor *window_actor = data;
  MetaPlugin *plugin = g_object_get_data (G_OBJECT (window_actor), "ml-plugin");
  ActorPrivate *apriv = get_actor_private (window_actor);

  apriv->size_guard_id = 0;

  if (apriv->actor_clone && !clutter_actor_get_parent (apriv->actor_clone))
    {
      g_debug ("size-changed never arrived, thawing window actor");
      g_clear_pointer (&apriv->actor_clone, clutter_actor_destroy);
      meta_window_actor_thaw (window_actor);
      meta_plugin_size_change_completed (plugin, window_actor);
    }

  return G_SOURCE_REMOVE;
}

static void
size_change (MetaPlugin      *plugin,
             MetaWindowActor *window_actor,
             MetaSizeChange   which_change,
             MtkRectangle    *old_frame_rect,
             MtkRectangle    *old_buffer_rect)
{
  MetaWindow *meta_window = meta_window_actor_get_meta_window (window_actor);
  ActorPrivate *apriv = get_actor_private (window_actor);
  g_autoptr (ClutterContent) actor_content = NULL;
  g_autoptr (ClutterActor) actor_clone = NULL;
  MetaWindowType type;

  type = meta_window_get_window_type (meta_window);
  if (type != META_WINDOW_NORMAL)
    {
      meta_plugin_size_change_completed (plugin, window_actor);
      return;
    }

  if (mtk_rectangle_is_empty (old_frame_rect))
    {
      meta_plugin_size_change_completed (plugin, window_actor);
      return;
    }

  apriv = get_actor_private (window_actor);

  /* A previous size change has not played out yet (tiling can resize a window
   * twice in quick succession). Freezing again would leak the first clone and
   * leave the actor frozen for good, as size_changed() thaws only once. */
  if (apriv->actor_clone || apriv->tml_size_changed)
    {
      meta_plugin_size_change_completed (plugin, window_actor);
      return;
    }

  actor_content = meta_window_actor_paint_to_content (window_actor, NULL, NULL);
  actor_clone = clutter_actor_new ();
  clutter_actor_set_content (actor_clone, actor_content);
  clutter_actor_set_offscreen_redirect (actor_clone, CLUTTER_OFFSCREEN_REDIRECT_ALWAYS);
  clutter_actor_set_position (actor_clone,
                              old_buffer_rect->x,
                              old_buffer_rect->y);
  clutter_actor_set_size (actor_clone,
                          old_buffer_rect->width,
                          old_buffer_rect->height);
  meta_window_actor_freeze (window_actor);

  apriv->old_buffer_rect = *old_buffer_rect;
  apriv->actor_clone = g_steal_pointer (&actor_clone);

  /* The actor stays frozen (blank, only the border visible) until
   * size_changed() runs. If the client never ends up changing size (it ignored
   * or pre-empted the configure) that never happens, so bail out. */
  g_clear_handle_id (&apriv->size_guard_id, g_source_remove);
  g_object_ref (window_actor);
  apriv->size_guard_id = g_timeout_add_full (G_PRIORITY_DEFAULT, SIZE_GUARD_MS,
                                             size_guard_cb, window_actor,
                                             g_object_unref);
  g_object_set_data (G_OBJECT (window_actor), "ml-plugin", plugin);
}

static void
on_size_changed_effect_stopped (ClutterTimeline    *timeline,
                                gboolean            is_finished,
                                EffectCompleteData *data)
{
  MetaPlugin *plugin = data->plugin;
  MetaWindowActor *window_actor = META_WINDOW_ACTOR (data->actor);
  ActorPrivate *apriv = get_actor_private (window_actor);

  apriv->tml_size_changed = NULL;
  g_clear_pointer (&apriv->actor_clone, clutter_actor_destroy);

  meta_plugin_size_change_completed (plugin, window_actor);
  g_free (data);
}

static void
size_changed (MetaPlugin      *plugin,
              MetaWindowActor *window_actor)
{
  MetaDisplay *display = meta_plugin_get_display (plugin);
  MetaCompositor *compositor = meta_display_get_compositor (display);
  ClutterActor *stage = CLUTTER_ACTOR (meta_compositor_get_stage (compositor));
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  ActorPrivate *apriv = get_actor_private (window_actor);
  MtkRectangle rect;
  MetaWindow *window;
  float scale_x;
  float scale_y;

  if (!apriv->actor_clone)
    return;

  if (clutter_actor_get_parent (apriv->actor_clone))
    return;

  g_clear_handle_id (&apriv->size_guard_id, g_source_remove);
  clutter_actor_add_child (stage, apriv->actor_clone);
  meta_window_actor_thaw (window_actor);

  window = meta_window_actor_get_meta_window (window_actor);
  meta_window_get_buffer_rect (window, &rect);

  actor_animate (apriv->actor_clone,
                 CLUTTER_EASE_OUT_QUAD,
                 ANIMATION_SIZE_CHANGE,
                 "x", (float) rect.x,
                 "y", (float) rect.y,
                 "width", (float) rect.width,
                 "height", (float) rect.height,
                 "opacity", 0,
                 NULL);

  scale_x = (float) rect.width / apriv->old_buffer_rect.width;
  scale_y = (float) rect.height / apriv->old_buffer_rect.height;
  clutter_actor_set_pivot_point (actor, 0.0, 0.0);
  clutter_actor_set_translation (actor,
                                 -rect.x + apriv->old_buffer_rect.x,
                                 -rect.y + apriv->old_buffer_rect.y,
                                 0.0);
  clutter_actor_set_scale (actor,
                           1.0 / scale_x,
                           1.0 / scale_y);

  apriv->tml_size_changed = actor_animate (actor,
                                           CLUTTER_EASE_OUT_QUAD,
                                           ANIMATION_SIZE_CHANGE,
                                           "scale-x", 1.0,
                                           "scale-y", 1.0,
                                           "translation-x", 0.0f,
                                           "translation-y", 0.0f,
                                           NULL);
  if (apriv->tml_size_changed)
    {
      EffectCompleteData *data;

      data = g_new0 (EffectCompleteData, 1);
      data->actor = actor;
      data->plugin = plugin;

      g_signal_connect (apriv->tml_size_changed, "stopped",
                        G_CALLBACK (on_size_changed_effect_stopped),
                        data);
    }
  else
    {
      g_clear_pointer (&apriv->actor_clone, clutter_actor_destroy);
      meta_plugin_size_change_completed (plugin, window_actor);
    }
}

static void
on_map_effect_stopped (ClutterTimeline    *timeline,
                       gboolean            is_finished,
                       EffectCompleteData *data)
{
  /*
   * Must reverse the effect of the effect.
   */
  MetaPlugin *plugin = data->plugin;
  MetaWindowActor  *window_actor = META_WINDOW_ACTOR (data->actor);
  ActorPrivate  *apriv = get_actor_private (window_actor);

  apriv->tml_map = NULL;

  /* Now notify the manager that we are done with this effect */
  meta_plugin_map_completed (plugin, window_actor);

  g_free (data);
}

static void
map_effect_start (MetaPlugin      *plugin,
                  MetaWindowActor *window_actor)
{
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  EffectCompleteData *data = g_new0 (EffectCompleteData, 1);
  ActorPrivate *apriv = get_actor_private (window_actor);

  layout_anim_spring_allow (TRUE);
  apriv->tml_map = actor_animate (actor,
                                  CLUTTER_EASE_OUT_QUAD,
                                  ANIMATION_MAP,
                                  "opacity", 255,
                                  "scale-x", 1.0,
                                  "scale-y", 1.0,
                                  NULL);
  layout_anim_apply_spring (actor, "scale-x");
  layout_anim_apply_spring (actor, "scale-y");
  layout_anim_spring_allow (FALSE);
  if (apriv->tml_map)
    {
      data->actor = actor;
      data->plugin = plugin;
      g_signal_connect (apriv->tml_map, "stopped",
                        G_CALLBACK (on_map_effect_stopped),
                        data);
    }
  else
    {
      g_free (data);
      meta_plugin_map_completed (plugin, window_actor);
    }
}

#define MAP_WAIT_MS 120

typedef struct
{
  MetaPlugin *plugin;
  GWeakRef actor;
  MetaWindow *window;
  gulong size_id, pos_id;
  guint timeout_id;
  gboolean done;
} MapWait;

static void
map_wait_finish (MapWait *w)
{
  MetaWindowActor *actor;

  if (w->done)
    return;
  w->done = TRUE;

  actor = g_weak_ref_get (&w->actor);
  if (actor)
    {
      if (w->size_id)
        g_signal_handler_disconnect (w->window, w->size_id);
      if (w->pos_id)
        g_signal_handler_disconnect (w->window, w->pos_id);
      map_effect_start (w->plugin, actor);
      g_object_unref (actor);
    }
  w->size_id = w->pos_id = 0;
}

static void
on_map_wait_geometry (MetaWindow *window,
                      MapWait    *w)
{
  /* Let the client's first frame at the new size reach the screen. */
  map_wait_finish (w);
}

static gboolean
on_map_wait_timeout (MapWait *w)
{
  w->timeout_id = 0;
  map_wait_finish (w);
  g_weak_ref_clear (&w->actor);
  g_free (w);
  return G_SOURCE_REMOVE;
}

static void
map_wait_start (MetaPlugin      *plugin,
                MetaWindowActor *window_actor)
{
  MapWait *w = g_new0 (MapWait, 1);

  w->plugin = plugin;
  w->window = meta_window_actor_get_meta_window (window_actor);
  g_weak_ref_init (&w->actor, window_actor);
  w->size_id = g_signal_connect (w->window, "size-changed",
                                 G_CALLBACK (on_map_wait_geometry), w);
  w->pos_id = g_signal_connect (w->window, "position-changed",
                                G_CALLBACK (on_map_wait_geometry), w);
  w->timeout_id = g_timeout_add (MAP_WAIT_MS, (GSourceFunc) on_map_wait_timeout, w);
}

/*
 * Simple map handler: it applies a scale effect which must be reversed on
 * completion).
 */
static void
map (MetaPlugin *plugin, MetaWindowActor *window_actor)
{
  MetaDefaultPluginPrivate *priv = META_DEFAULT_PLUGIN (plugin)->priv;
  MetaWindowType type;
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  MetaWindow *meta_window = meta_window_actor_get_meta_window (window_actor);

  type = meta_window_get_window_type (meta_window);

  /* Before the border: the blur effect must be first in the effect list. */
  meta_background_effect_window_mapped (priv->background_effect, meta_window);
  /* Before the border, so that it sees the bar. */
  meta_titlebar_window_mapped (window_actor);
  meta_window_border_attach (window_actor, &priv->border_style);

  if (priv->layout)
    meta_layout_manager_window_mapped (priv->layout, meta_window);

  if (type == META_WINDOW_NORMAL)
    {
      clutter_actor_set_pivot_point (actor, 0.5, 0.5);
      clutter_actor_set_opacity (actor, 0);
      clutter_actor_set_scale (actor, 0.9, 0.9);
      clutter_actor_show (actor);

      /* A window the layout is about to place is invisible until the client
       * has taken its new size, so neither the old-size buffer nor the
       * border shows up at the initial position. */
      if (priv->layout &&
          meta_layout_manager_window_awaiting_placement (priv->layout, meta_window))
        map_wait_start (plugin, window_actor);
      else
        map_effect_start (plugin, window_actor);
    }
  else
    meta_plugin_map_completed (plugin, window_actor);
}

/*
 * Destroy effect completion callback; this is a simple effect that requires no
 * further action than notifying the manager that the effect is completed.
 */
static void
on_destroy_effect_stopped (ClutterTimeline    *timeline,
                           gboolean            is_finished,
                           EffectCompleteData *data)
{
  MetaPlugin *plugin = data->plugin;
  MetaWindowActor *window_actor = META_WINDOW_ACTOR (data->actor);
  ActorPrivate *apriv = get_actor_private (window_actor);

  apriv->tml_destroy = NULL;

  meta_plugin_destroy_completed (plugin, window_actor);
  g_free (data);
}

/*
 * Simple TV-out like effect.
 */
static void
destroy (MetaPlugin *plugin, MetaWindowActor *window_actor)
{
  MetaWindowType type;
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  MetaWindow *meta_window = meta_window_actor_get_meta_window (window_actor);
  ClutterTimeline *timeline = NULL;

  type = meta_window_get_window_type (meta_window);

  meta_window_border_detach (window_actor);

  if (type == META_WINDOW_NORMAL)
    {
      /* scale about the centre, whatever an earlier geometry animation left */
      clutter_actor_set_pivot_point (actor, 0.5, 0.5);
      layout_anim_spring_allow (TRUE);
      timeline = actor_animate (actor,
                                CLUTTER_EASE_OUT_QUAD,
                                ANIMATION_DESTROY,
                                "opacity", 0,
                                "scale-x", 0.9,
                                "scale-y", 0.9,
                                NULL);
      layout_anim_apply_spring (actor, "scale-x");
      layout_anim_apply_spring (actor, "scale-y");
      layout_anim_spring_allow (FALSE);
    }

  if (timeline)
    {
      EffectCompleteData *data = g_new0 (EffectCompleteData, 1);
      ActorPrivate *apriv = get_actor_private (window_actor);

      apriv->tml_destroy = timeline;
      data->plugin = plugin;
      data->actor = actor;
      g_signal_connect (apriv->tml_destroy, "stopped",
                        G_CALLBACK (on_destroy_effect_stopped),
                        data);
    }
  else
    meta_plugin_destroy_completed (plugin, window_actor);
}

/*
 * Tile preview private data accessor
 */
static void
free_display_tile_preview (DisplayTilePreview *preview)
{

  if (G_LIKELY (preview != NULL)) {
    clutter_actor_destroy (preview->actor);
    g_free (preview);
  }
}

static void
on_display_closing (MetaDisplay        *display,
                    DisplayTilePreview *preview)
{
  free_display_tile_preview (preview);
}

static DisplayTilePreview *
get_display_tile_preview (MetaDisplay *display)
{
  DisplayTilePreview *preview;
  MetaCompositor *compositor;

  if (!display_tile_preview_data_quark)
    {
      display_tile_preview_data_quark =
        g_quark_from_static_string (DISPLAY_TILE_PREVIEW_DATA_KEY);
    }

  preview = g_object_get_qdata (G_OBJECT (display),
                                display_tile_preview_data_quark);
  if (!preview)
    {
      preview = g_new0 (DisplayTilePreview, 1);

      preview->actor = clutter_actor_new ();
      clutter_actor_set_background_color (preview->actor, &COGL_COLOR_INIT (0, 0, 255, 255));
      clutter_actor_set_opacity (preview->actor, 100);

      compositor = meta_display_get_compositor (display);
      clutter_actor_add_child (meta_compositor_get_window_group (compositor), preview->actor);
      g_signal_connect (display,
                        "closing",
                        G_CALLBACK (on_display_closing),
                        preview);
      g_object_set_qdata (G_OBJECT (display),
                          display_tile_preview_data_quark,
                          preview);
    }

  return preview;
}

static void
show_tile_preview (MetaPlugin   *plugin,
                   MetaWindow   *window,
                   MtkRectangle *tile_rect,
                   int           tile_monitor_number)
{
  MetaDisplay *display = meta_plugin_get_display (plugin);
  DisplayTilePreview *preview = get_display_tile_preview (display);
  ClutterActor *window_actor;

  if (clutter_actor_is_visible (preview->actor)
      && preview->tile_rect.x == tile_rect->x
      && preview->tile_rect.y == tile_rect->y
      && preview->tile_rect.width == tile_rect->width
      && preview->tile_rect.height == tile_rect->height)
    return; /* nothing to do */

  clutter_actor_set_position (preview->actor, tile_rect->x, tile_rect->y);
  clutter_actor_set_size (preview->actor, tile_rect->width, tile_rect->height);

  clutter_actor_show (preview->actor);

  window_actor = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
  clutter_actor_set_child_below_sibling (clutter_actor_get_parent (preview->actor),
                                         preview->actor,
                                         window_actor);

  preview->tile_rect = *tile_rect;
}

static void
hide_tile_preview (MetaPlugin *plugin)
{
  MetaDisplay *display = meta_plugin_get_display (plugin);
  DisplayTilePreview *preview = get_display_tile_preview (display);

  clutter_actor_hide (preview->actor);
}

static void
finish_timeline (ClutterTimeline *timeline)
{
  g_object_ref (timeline);
  clutter_timeline_stop (timeline);
  g_object_unref (timeline);
}

static void
kill_switch_workspace (MetaPlugin *plugin)
{
  MetaDefaultPluginPrivate *priv = META_DEFAULT_PLUGIN (plugin)->priv;

  if (priv->grab_active)
    {
      g_autoptr (ClutterTimeline) tml = NULL;

      if (priv->tml_grab[1])
        tml = g_object_ref (priv->tml_grab[1]);

      if (tml)
        finish_timeline (tml);
      else
        grab_release (plugin);
      return;
    }

  if (priv->tml_switch_workspace1)
    {
      g_autoptr (ClutterTimeline) timeline1 = NULL;
      g_autoptr (ClutterTimeline) timeline2 = NULL;

      timeline1 = g_object_ref (priv->tml_switch_workspace1);
      timeline2 = g_object_ref (priv->tml_switch_workspace2);

      finish_timeline (timeline1);
      finish_timeline (timeline2);
    }
}

static void
kill_window_effects (MetaPlugin      *plugin,
                     MetaWindowActor *window_actor)
{
  ActorPrivate *apriv;

  apriv = get_actor_private (window_actor);

  if (apriv->tml_minimize)
    finish_timeline (apriv->tml_minimize);

  if (apriv->tml_map)
    finish_timeline (apriv->tml_map);

  if (apriv->tml_destroy)
    finish_timeline (apriv->tml_destroy);
}

/* The plugin defines static GTypes, some of which can outlive the plugin
 * instance, so its code must never be unmapped. */
G_MODULE_EXPORT const char *g_module_check_init (GModule *module);

const char *
g_module_check_init (GModule *module)
{
  g_module_make_resident (module);
  return NULL;
}
