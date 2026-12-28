/*
 * Copyright (C) 2026 Red Hat, Inc.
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

#include <gmodule.h>

#include "backends/meta-backend-private.h"
#include "compositor/compositor-private.h"
#include "compositor/meta-plugin-manager.h"
#include "core/display-private.h"
#include "meta/meta-workspace-manager.h"
#include "meta/window.h"
#include "meta/workspace.h"
#include "tests/meta-wayland-test-runner.h"
#include "tests/meta-test-utils.h"
#include "tests/meta-wayland-test-utils.h"

/*
 * The test context uses the test shell plugin, which doesn't implement
 * layer-shell. The protocol is implemented by the mutterland plugin, so load it
 * and instantiate only the layer-shell part of it on top of the test shell.
 */
/* The client is built next to this test, while the test runner looks for
 * clients in Mutter's own test directory; so give it the way from there. */
#define LAYER_SHELL_CLIENT \
  "../../compositor/mutterland/tests/wayland-test-clients/layer-shell"

typedef struct _MetaLayerShell MetaLayerShell;
typedef MetaLayerShell * (* LayerShellNewFunc) (MetaPlugin *plugin);
typedef void (* LayerShellFreeFunc) (MetaLayerShell *shell);

typedef struct _MetaXdgDecoration MetaXdgDecoration;
typedef MetaXdgDecoration * (* XdgDecorationNewFunc) (MetaPlugin *plugin);
typedef void (* XdgDecorationFreeFunc) (MetaXdgDecoration *decoration);

typedef struct _MetaGammaControl MetaGammaControl;
typedef MetaGammaControl * (* GammaControlNewFunc) (MetaPlugin *plugin);
typedef void (* GammaControlFreeFunc) (MetaGammaControl *gamma_control);

static MetaXdgDecoration *xdg_decoration;
static XdgDecorationFreeFunc xdg_decoration_free;
static MetaGammaControl *gamma_control;
static GammaControlFreeFunc gamma_control_free;
static MetaLayerShell *layer_shell;
static LayerShellFreeFunc layer_shell_free;
static LayerShellNewFunc layer_shell_new_func;

static void
on_before_tests (MetaContext *context)
{
  MetaDisplay *display = meta_context_get_display (context);
  MetaCompositor *compositor = meta_display_get_compositor (display);
  MetaPluginManager *plugin_manager =
    meta_compositor_get_plugin_manager (compositor);
  const char *plugin_path = g_getenv ("MUTTER_TEST_PLUGIN_PATH");
  GModule *module;
  LayerShellNewFunc layer_shell_new;
  GammaControlNewFunc gamma_control_new;
  XdgDecorationNewFunc xdg_decoration_new;

  g_assert_nonnull (plugin_path);
  module = g_module_open (plugin_path, G_MODULE_BIND_LAZY);
  g_assert_nonnull (module);
  g_module_make_resident (module);

  g_assert_true (g_module_symbol (module, "meta_layer_shell_new",
                                  (gpointer *) &layer_shell_new));
  g_assert_true (g_module_symbol (module, "meta_layer_shell_free",
                                  (gpointer *) &layer_shell_free));

  g_assert_true (g_module_symbol (module, "meta_gamma_control_new",
                                  (gpointer *) &gamma_control_new));
  g_assert_true (g_module_symbol (module, "meta_gamma_control_free",
                                  (gpointer *) &gamma_control_free));
  gamma_control =
    gamma_control_new (meta_plugin_manager_get_plugin (plugin_manager));
  g_assert_nonnull (gamma_control);

  g_assert_true (g_module_symbol (module, "meta_xdg_decoration_new",
                                  (gpointer *) &xdg_decoration_new));
  g_assert_true (g_module_symbol (module, "meta_xdg_decoration_free",
                                  (gpointer *) &xdg_decoration_free));
  xdg_decoration =
    xdg_decoration_new (meta_plugin_manager_get_plugin (plugin_manager));
  g_assert_nonnull (xdg_decoration);

  layer_shell_new_func = layer_shell_new;
  layer_shell =
    layer_shell_new (meta_plugin_manager_get_plugin (plugin_manager));
  g_assert_nonnull (layer_shell);
}

static void
on_after_tests (MetaContext *context)
{
  if (layer_shell)
    layer_shell_free (layer_shell);
  layer_shell = NULL;
  g_clear_pointer (&gamma_control, gamma_control_free);
  g_clear_pointer (&xdg_decoration, xdg_decoration_free);
}

static void
run_client_ok (const char *test_case)
{
  MetaWaylandTestClient *wayland_test_client;

  wayland_test_client =
    meta_wayland_test_client_new_with_args (test_context,
                                            LAYER_SHELL_CLIENT,
                                            test_case,
                                            NULL);
  meta_wayland_test_client_finish (wayland_test_client);
}

/*
 * The client asserts that it received the expected protocol error and exits
 * successfully; the compositor logs the client disconnect.
 */
static void
run_client_protocol_error (const char *test_case)
{
  MetaWaylandTestClient *wayland_test_client;

  wayland_test_client =
    meta_wayland_test_client_new_with_args (test_context,
                                            LAYER_SHELL_CLIENT,
                                            test_case,
                                            NULL);
  g_test_expect_message ("libmutter", G_LOG_LEVEL_WARNING,
                         "WL: error in client communication*");
  meta_wayland_test_client_finish (wayland_test_client);
  g_test_assert_expected_messages ();
}

static void
layer_shell_valid_lifecycle (void)
{
  run_client_ok ("valid-lifecycle");
}

static void
layer_shell_unmap_remap (void)
{
  run_client_ok ("unmap-remap");
}

static void
layer_shell_remap_without_configure (void)
{
  run_client_protocol_error ("remap-without-configure");
}

static void
layer_shell_buffer_before_configure (void)
{
  run_client_protocol_error ("buffer-before-configure");
}

static void
layer_shell_buffer_before_ack (void)
{
  run_client_protocol_error ("buffer-before-ack");
}

static void
layer_shell_unknown_ack_serial (void)
{
  run_client_protocol_error ("unknown-ack-serial");
}

static void
layer_shell_duplicate_ack_serial (void)
{
  run_client_protocol_error ("duplicate-ack-serial");
}

static void
layer_shell_already_constructed_buffer (void)
{
  run_client_protocol_error ("already-constructed-buffer");
}

static void
layer_shell_already_constructed_attached (void)
{
  run_client_protocol_error ("already-constructed-attached");
}

static void
layer_shell_already_constructed_empty_commit (void)
{
  run_client_protocol_error ("already-constructed-empty-commit");
}

static void
layer_shell_role_conflict (void)
{
  run_client_protocol_error ("role-conflict");
}

static void
layer_shell_decoration_after_empty_commit (void)
{
  run_client_ok ("decoration-after-empty-commit");
}

static void
layer_shell_decoration_buffer_attached (void)
{
  run_client_protocol_error ("decoration-buffer-attached");
}

static void
layer_shell_surface_reuse (void)
{
  run_client_ok ("surface-reuse");
}

static void
layer_shell_surface_reuse_mapped (void)
{
  run_client_protocol_error ("surface-reuse-mapped");
}

static void
layer_shell_gamma_before_outputs (void)
{
  run_client_ok ("gamma-before-outputs");
}

static void
layer_shell_invalid_layer (void)
{
  run_client_protocol_error ("invalid-layer");
}

static void
layer_shell_valid_stretch (void)
{
  run_client_ok ("valid-stretch");
}

static void
layer_shell_valid_width_stretch (void)
{
  run_client_ok ("valid-width-stretch");
}

static void
layer_shell_valid_keyboard_interactivity (void)
{
  run_client_ok ("valid-keyboard-interactivity");
}

static void
layer_shell_valid_exclusive_edge_corner (void)
{
  run_client_ok ("valid-exclusive-edge-corner");
}

static void
layer_shell_exclusive_edge_reset (void)
{
  run_client_ok ("exclusive-edge-reset");
}

static void
layer_shell_invalid_size_width (void)
{
  run_client_protocol_error ("invalid-size-width");
}

static void
layer_shell_invalid_size_height (void)
{
  run_client_protocol_error ("invalid-size-height");
}

static void
layer_shell_invalid_size_default (void)
{
  run_client_protocol_error ("invalid-size-default");
}

static void
layer_shell_invalid_size_after_map (void)
{
  run_client_protocol_error ("invalid-size-after-map");
}

static void
layer_shell_invalid_anchor (void)
{
  run_client_protocol_error ("invalid-anchor");
}

static void
layer_shell_invalid_keyboard_interactivity (void)
{
  run_client_protocol_error ("invalid-keyboard-interactivity");
}

static void
layer_shell_invalid_exclusive_edge_multiple (void)
{
  run_client_protocol_error ("invalid-exclusive-edge-multiple");
}

static void
layer_shell_invalid_exclusive_edge_bits (void)
{
  run_client_protocol_error ("invalid-exclusive-edge-bits");
}

static void
layer_shell_invalid_exclusive_edge_not_anchored (void)
{
  run_client_protocol_error ("invalid-exclusive-edge-not-anchored");
}

static void
layer_shell_invalid_layer_set (void)
{
  run_client_protocol_error ("invalid-layer-set");
}

/* Pending move/resize operations are processed before a frame; wait for two,
 * as one might already have been in flight. The stage might be idle, so make
 * sure there is something to paint. */
static void
wait_for_two_paints (MetaBackend *backend)
{
  ClutterStage *stage = CLUTTER_STAGE (meta_backend_get_stage (backend));

  clutter_actor_queue_redraw (CLUTTER_ACTOR (stage));
  meta_wait_for_paint (stage);
  clutter_actor_queue_redraw (CLUTTER_ACTOR (stage));
  meta_wait_for_paint (stage);
}

/* The windows of the layer surfaces must be exactly these rectangles. */
static void
assert_window_rects (const MtkRectangle *expected,
                     int                 n_expected)
{
  MetaDisplay *display = meta_context_get_display (test_context);
  g_autoptr (GSList) windows = NULL;
  GSList *l;
  int i;

  windows = meta_display_list_windows (display, META_LIST_DEFAULT);
  g_assert_cmpint (g_slist_length (windows), ==, n_expected);

  for (i = 0; i < n_expected; i++)
    {
      gboolean found = FALSE;

      for (l = windows; l; l = l->next)
        {
          MtkRectangle rect;

          meta_window_get_frame_rect (l->data, &rect);
          if (mtk_rectangle_equal (&rect, &expected[i]))
            {
              found = TRUE;
              break;
            }
        }

      if (!found)
        {
          g_autoptr (GString) actual = g_string_new (NULL);

          for (l = windows; l; l = l->next)
            {
              MtkRectangle rect;

              meta_window_get_frame_rect (l->data, &rect);
              g_string_append_printf (actual, " [%d,%d %dx%d]",
                                      rect.x, rect.y,
                                      rect.width, rect.height);
            }

          g_error ("No window with rectangle %d,%d %dx%d, have:%s",
                   expected[i].x, expected[i].y,
                   expected[i].width, expected[i].height,
                   actual->str);
        }
    }
}

typedef struct
{
  const MtkRectangle *rects;
  int n_rects;
} Expected;

#define EXPECT(...) \
  (&(Expected) { \
    (const MtkRectangle[]) { __VA_ARGS__ }, \
    G_N_ELEMENTS (((const MtkRectangle[]) { __VA_ARGS__ })) \
  })

/* Runs the client, checking the windows at each of its sync points. */
static void
run_geometry_client (const char      *test_case,
                     const Expected **checks,
                     int              n_checks)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  MetaWaylandTestClient *wayland_test_client;
  int i;

  wayland_test_client =
    meta_wayland_test_client_new_with_args (test_context,
                                            LAYER_SHELL_CLIENT,
                                            test_case,
                                            NULL);
  for (i = 0; i < n_checks; i++)
    {
      meta_wayland_test_driver_wait_for_sync_point (test_driver, i);
      wait_for_two_paints (backend);
      assert_window_rects (checks[i]->rects, checks[i]->n_rects);
      meta_wayland_test_driver_emit_sync_event (test_driver, i);
    }
  meta_wayland_test_client_finish (wayland_test_client);
}

static void
run_geometry_client_once (const char     *test_case,
                          const Expected *expected)
{
  run_geometry_client (test_case, &expected, 1);
}

static void
layer_shell_geometry_anchors (void)
{
  run_geometry_client_once ("geometry-anchors",
    EXPECT ({ 20, 10, 100, 50 },
            { 523, 415, 110, 60 },
            { 260, 205, 120, 70 },
            { 255, 3, 130, 40 }));
}

static void
layer_shell_geometry_stretch (void)
{
  run_geometry_client_once ("geometry-stretch",
    EXPECT ({ 20, 5, 610, 460 }));
}

static void
layer_shell_geometry_exclusive_top (void)
{
  run_geometry_client_once ("geometry-exclusive-top",
    EXPECT ({ 0, 0, 640, 30 },
            { 0, 30, 640, 450 }));
}

static void
layer_shell_geometry_exclusive_multiple (void)
{
  run_geometry_client_once ("geometry-exclusive-multiple",
    EXPECT ({ 0, 0, 640, 30 },
            { 0, 460, 640, 20 },
            { 0, 30, 40, 430 },
            { 40, 30, 600, 430 }));
}

static void
layer_shell_geometry_zone_minus_one (void)
{
  run_geometry_client_once ("geometry-zone-minus-one",
    EXPECT ({ 0, 0, 640, 30 },
            { 0, 0, 640, 480 },
            { 0, 30, 640, 450 }));
}

static void
layer_shell_geometry_exclusive_margin (void)
{
  run_geometry_client_once ("geometry-exclusive-margin",
    EXPECT ({ 0, 10, 640, 30 },
            { 0, 40, 640, 440 }));
}

static void
layer_shell_geometry_exclusive_any_layer (void)
{
  run_geometry_client_once ("geometry-exclusive-any-layer",
    EXPECT ({ 0, 0, 640, 30 },
            { 0, 30, 640, 450 }));
}

static void
run_releases_zone (const char *test_case,
                   int         n_windows_after)
{
  const Expected *checks[] = {
    EXPECT ({ 0, 0, 640, 30 },
            { 0, 30, 640, 450 }),
    NULL,
  };

  if (n_windows_after == 2)
    checks[1] = EXPECT ({ 0, 0, 640, 30 },
                        { 0, 0, 640, 480 });
  else
    checks[1] = EXPECT ({ 0, 0, 640, 480 });

  run_geometry_client (test_case, checks, G_N_ELEMENTS (checks));
}

static void
layer_shell_geometry_unmap_releases_zone (void)
{
  /* The unmapped panel keeps its window, but no longer reserves anything. */
  run_releases_zone ("geometry-unmap-releases-zone", 2);
}

static void
layer_shell_geometry_destroy_releases_zone (void)
{
  run_releases_zone ("geometry-destroy-releases-zone", 1);
}

/* Runs the client, checking the work area of the first monitor at each of
 * its sync points. */
static void
run_work_area_client (const char         *test_case,
                      const MtkRectangle *work_areas,
                      int                 n_checks)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  MetaDisplay *display = meta_context_get_display (test_context);
  MetaWorkspaceManager *workspace_manager =
    meta_display_get_workspace_manager (display);
  MetaWaylandTestClient *wayland_test_client;
  int i;

  wayland_test_client =
    meta_wayland_test_client_new_with_args (test_context,
                                            LAYER_SHELL_CLIENT,
                                            test_case,
                                            NULL);
  for (i = 0; i < n_checks; i++)
    {
      MetaWorkspace *workspace =
        meta_workspace_manager_get_active_workspace (workspace_manager);
      MtkRectangle area;

      meta_wayland_test_driver_wait_for_sync_point (test_driver, i);
      wait_for_two_paints (backend);

      meta_workspace_get_work_area_for_monitor (workspace, 0, &area);
      if (!mtk_rectangle_equal (&area, &work_areas[i]))
        g_error ("Work area %d,%d %dx%d, expected %d,%d %dx%d",
                 area.x, area.y, area.width, area.height,
                 work_areas[i].x, work_areas[i].y,
                 work_areas[i].width, work_areas[i].height);

      meta_wayland_test_driver_emit_sync_event (test_driver, i);
    }
  meta_wayland_test_client_finish (wayland_test_client);
}

#define WORK_AREA_TEST(name, case_name, ...) \
  static void \
  layer_shell_work_area_##name (void) \
  { \
    const MtkRectangle areas[] = { __VA_ARGS__ }; \
    run_work_area_client (case_name, areas, G_N_ELEMENTS (areas)); \
  }

WORK_AREA_TEST (top, "geometry-exclusive-top", { 0, 30, 640, 450 })
WORK_AREA_TEST (multiple, "geometry-exclusive-multiple", { 40, 30, 600, 430 })
WORK_AREA_TEST (right, "geometry-exclusive-right", { 0, 0, 600, 480 })
WORK_AREA_TEST (margin, "geometry-exclusive-margin", { 0, 40, 640, 440 })
WORK_AREA_TEST (zone_minus_one, "geometry-zone-minus-one", { 0, 30, 640, 450 })
WORK_AREA_TEST (unmap, "geometry-unmap-releases-zone",
                { 0, 30, 640, 450 }, { 0, 0, 640, 480 })
WORK_AREA_TEST (destroy, "geometry-destroy-releases-zone",
                { 0, 30, 640, 450 }, { 0, 0, 640, 480 })

WORK_AREA_TEST (surface_destroyed_first, "hardening-surface-destroyed-first",
                { 0, 30, 640, 450 }, { 0, 0, 640, 480 })
WORK_AREA_TEST (stress, "hardening-stress", { 0, 0, 640, 480 })

static void
layer_shell_hardening_abrupt_exit (void)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  MetaDisplay *display = meta_context_get_display (test_context);
  MetaWorkspaceManager *workspace_manager =
    meta_display_get_workspace_manager (display);
  MetaWorkspace *workspace;
  MtkRectangle area;
  const MtkRectangle full = { 0, 0, 640, 480 };

  run_work_area_client ("hardening-abrupt-exit",
                        &(MtkRectangle) { 0, 30, 640, 450 }, 1);
  wait_for_two_paints (backend);

  workspace = meta_workspace_manager_get_active_workspace (workspace_manager);
  meta_workspace_get_work_area_for_monitor (workspace, 0, &area);
  g_assert_true (mtk_rectangle_equal (&area, &full));
  g_assert_null (meta_display_get_focus_window (display));
}

/* The layer of the window with the given width must be @layer. */
static void
assert_window_layer (int            width,
                     MetaStackLayer layer)
{
  MetaDisplay *display = meta_context_get_display (test_context);
  g_autoptr (GSList) windows = NULL;
  GSList *l;

  windows = meta_display_list_windows (display, META_LIST_DEFAULT);
  for (l = windows; l; l = l->next)
    {
      MetaWindow *window = l->data;
      MtkRectangle rect;

      meta_window_get_frame_rect (window, &rect);
      if (rect.width != width)
        continue;

      g_assert_cmpint (meta_window_get_layer (window), ==, layer);
      g_assert_true (meta_window_is_on_all_workspaces (window));
      g_assert_true (meta_window_is_skip_taskbar (window));
      g_assert_false (meta_window_allows_move (window));
      g_assert_false (meta_window_allows_resize (window));
      return;
    }

  g_error ("No window of width %d", width);
}

static void
wait_and_check_layers (MetaWaylandTestClient *client,
                       int                    sync_point,
                       const int             *widths,
                       const MetaStackLayer  *layers,
                       int                    n)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  int i;

  meta_wayland_test_driver_wait_for_sync_point (test_driver, sync_point);
  wait_for_two_paints (backend);
  for (i = 0; i < n; i++)
    assert_window_layer (widths[i], layers[i]);
  meta_wayland_test_driver_emit_sync_event (test_driver, sync_point);
}

static void
layer_shell_stacking_layers (void)
{
  const int widths[] = { 10, 20, 30, 40 };
  const MetaStackLayer layers[] = {
    META_LAYER_DESKTOP, META_LAYER_BOTTOM, META_LAYER_TOP, META_LAYER_TOP + 1
  };
  MetaWaylandTestClient *client;

  client = meta_wayland_test_client_new_with_args (test_context, LAYER_SHELL_CLIENT,
                                                   "stacking-layers", NULL);
  wait_and_check_layers (client, 0, widths, layers, 4);
  meta_wayland_test_client_finish (client);
}

static void
layer_shell_stacking_set_layer (void)
{
  const int widths[] = { 20 };
  const MetaStackLayer before[] = { META_LAYER_BOTTOM };
  const MetaStackLayer after[] = { META_LAYER_TOP + 1 };
  MetaWaylandTestClient *client;

  client = meta_wayland_test_client_new_with_args (test_context, LAYER_SHELL_CLIENT,
                                                   "stacking-set-layer", NULL);
  wait_and_check_layers (client, 0, widths, before, 1);
  wait_and_check_layers (client, 1, widths, after, 1);
  meta_wayland_test_client_finish (client);
}

static MetaWindow *find_window_with_width (int width);

static MetaWindow *
find_normal_window (void)
{
  MetaDisplay *display = meta_context_get_display (test_context);
  g_autoptr (GSList) windows = NULL;
  GSList *l;

  windows = meta_display_list_windows (display, META_LIST_DEFAULT);
  for (l = windows; l; l = l->next)
    {
      if (meta_window_get_window_type (l->data) == META_WINDOW_NORMAL)
        return l->data;
    }

  g_error ("No normal window");
}

static void
wait_for_fullscreen_state (gboolean in_fullscreen)
{
  MetaDisplay *display = meta_context_get_display (test_context);

  while (meta_display_get_monitor_in_fullscreen (display, 0) != in_fullscreen)
    g_main_context_iteration (NULL, TRUE);
  wait_for_two_paints (meta_context_get_backend (test_context));
}

static void
assert_fullscreen_layers (MetaStackLayer top_layer)
{
  g_assert_cmpint (meta_window_get_layer (find_window_with_width (30)),
                   ==, top_layer);
  g_assert_cmpint (meta_window_get_layer (find_window_with_width (40)),
                   ==, META_LAYER_TOP + 1);
}

static void
layer_shell_stacking_fullscreen (void)
{
  MetaDisplay *display = meta_context_get_display (test_context);
  MetaBackend *backend = meta_context_get_backend (test_context);
  MetaWaylandTestClient *client;
  MetaWindow *window;

  client = meta_wayland_test_client_new_with_args (test_context, LAYER_SHELL_CLIENT,
                                                   "stacking-fullscreen", NULL);

  meta_wayland_test_driver_wait_for_sync_point (test_driver, 0);
  wait_for_two_paints (backend);
  window = find_normal_window ();
  assert_fullscreen_layers (META_LAYER_TOP);
  g_assert_true (meta_display_get_focus_window (display) ==
                 find_window_with_width (50));

  meta_window_make_fullscreen (window);
  wait_for_fullscreen_state (TRUE);
  assert_fullscreen_layers (META_LAYER_BOTTOM);
  g_assert_true (meta_display_get_focus_window (display) == window);
  meta_wayland_test_driver_emit_sync_event (test_driver, 0);

  meta_wayland_test_driver_wait_for_sync_point (test_driver, 1);
  wait_for_two_paints (backend);
  assert_fullscreen_layers (META_LAYER_BOTTOM);
  g_assert_true (meta_display_get_focus_window (display) == window);

  meta_window_unmake_fullscreen (window);
  wait_for_fullscreen_state (FALSE);
  assert_fullscreen_layers (META_LAYER_TOP);
  g_assert_true (meta_display_get_focus_window (display) ==
                 find_window_with_width (50));
  meta_wayland_test_driver_emit_sync_event (test_driver, 1);

  meta_wayland_test_client_finish (client);
}

/* @width is the width of the window that must have the focus, or 0 for none.
 * Also checks whether asking for focus on a window of that width works. */
static void
assert_focus (int width)
{
  MetaDisplay *display = meta_context_get_display (test_context);
  MetaWindow *focus = meta_display_get_focus_window (display);
  MtkRectangle rect;

  if (width == 0)
    {
      g_assert_null (focus);
      return;
    }

  g_assert_nonnull (focus);
  meta_window_get_frame_rect (focus, &rect);
  g_assert_cmpint (rect.width, ==, width);
}

/* Tries to focus the only window as a user click would. */
static MetaWindow *
find_window_with_width (int width)
{
  MetaDisplay *display = meta_context_get_display (test_context);
  g_autoptr (GSList) windows = NULL;
  GSList *l;

  windows = meta_display_list_windows (display, META_LIST_DEFAULT);
  for (l = windows; l; l = l->next)
    {
      MtkRectangle rect;

      meta_window_get_frame_rect (l->data, &rect);
      if (rect.width == width)
        return l->data;
    }

  g_error ("No window of width %d", width);
}

static void
run_focus_client (const char *test_case,
                  int         n_sync_points,
                  void      (*check) (int sync_point))
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  MetaWaylandTestClient *client;
  int i;

  client = meta_wayland_test_client_new_with_args (test_context, LAYER_SHELL_CLIENT,
                                                   test_case, NULL);
  for (i = 0; i < n_sync_points; i++)
    {
      meta_wayland_test_driver_wait_for_sync_point (test_driver, i);
      wait_for_two_paints (backend);
      check (i);
      meta_wayland_test_driver_emit_sync_event (test_driver, i);
    }
  meta_wayland_test_client_finish (client);
}

static void
check_focus_none (int sync_point)
{
  assert_focus (0);
  meta_window_focus (find_window_with_width (30),
                     meta_display_get_current_time_roundtrip (
                       meta_context_get_display (test_context)));
  assert_focus (0);
}

static void
check_focus_on_demand (int sync_point)
{
  assert_focus (0);
  meta_window_focus (find_window_with_width (30),
                     meta_display_get_current_time_roundtrip (
                       meta_context_get_display (test_context)));
  assert_focus (30);
}

static void
check_focus_exclusive (int sync_point)
{
  assert_focus (sync_point == 0 ? 30 : 0);
}

static void
check_focus_exclusive_bottom (int sync_point)
{
  assert_focus (0);
}

static void
check_focus_exclusive_priority (int sync_point)
{
  MetaDisplay *display = meta_context_get_display (test_context);

  assert_focus (40);

  /* Others can't steal the focus. */
  meta_window_focus (find_window_with_width (30),
                     meta_display_get_current_time_roundtrip (display));
  assert_focus (40);
}

static void
check_focus_change (int sync_point)
{
  assert_focus (sync_point == 1 ? 30 : 0);
}

#define FOCUS_TEST(name, case_name, n) \
  static void \
  layer_shell_##name (void) \
  { \
    run_focus_client (case_name, n, check_##name); \
  }

FOCUS_TEST (focus_none, "focus-none", 1)
FOCUS_TEST (focus_on_demand, "focus-on-demand", 1)
FOCUS_TEST (focus_exclusive, "focus-exclusive", 2)
FOCUS_TEST (focus_exclusive_bottom, "focus-exclusive-bottom", 1)
FOCUS_TEST (focus_exclusive_priority, "focus-exclusive-priority", 1)
FOCUS_TEST (focus_change, "focus-change", 3)

static void
layer_shell_popup_valid (void)
{
  run_geometry_client_once ("popup-valid",
    EXPECT ({ 0, 0, 100, 100 },
            { 10, 10, 20, 20 }));
}

static void
layer_shell_popup_parent_unmapped (void)
{
  const Expected *checks[] = {
    EXPECT ({ 0, 0, 100, 100 },
            { 10, 10, 20, 20 }),
    EXPECT ({ 0, 0, 100, 100 }),
  };

  run_geometry_client ("popup-parent-unmapped", checks, G_N_ELEMENTS (checks));
}

static void
layer_shell_popup_already_parented (void)
{
  run_client_protocol_error ("popup-already-parented");
}

static void
layer_shell_popup_grab_before_parent (void)
{
  run_client_ok ("popup-grab-before-parent");
}

static void
layer_shell_popup_grab_mapped (void)
{
  run_client_protocol_error ("popup-grab-mapped");
}

/* Recreates the shell under the given MUTTER_LAYER_SHELL policy and checks
 * a client doesn't see the global. Passing NULL restores the default. */
static void
run_with_policy (const char *policy)
{
  MetaDisplay *display = meta_context_get_display (test_context);
  MetaCompositor *compositor = meta_display_get_compositor (display);
  MetaPluginManager *plugin_manager =
    meta_compositor_get_plugin_manager (compositor);
  MetaPlugin *plugin = meta_plugin_manager_get_plugin (plugin_manager);

  layer_shell_free (layer_shell);
  if (policy)
    g_setenv ("MUTTER_LAYER_SHELL", policy, TRUE);
  else
    g_unsetenv ("MUTTER_LAYER_SHELL");
  layer_shell = layer_shell_new_func (plugin);
}

static void
layer_shell_policy_off (void)
{
  run_with_policy ("0");
  g_assert_null (layer_shell);
  run_client_ok ("global-hidden");
  run_with_policy (NULL);
  g_assert_nonnull (layer_shell);
}

static void
layer_shell_policy_restricted (void)
{
  run_with_policy ("restricted");
  g_assert_nonnull (layer_shell);
  run_client_ok ("global-hidden");
  run_with_policy (NULL);
  g_assert_nonnull (layer_shell);
}

static void
reload_monitors (void)
{
  MetaBackend *backend = meta_context_get_backend (test_context);

  meta_monitor_manager_reload (meta_backend_get_monitor_manager (backend));
}

static void
layer_shell_output_explicit (void)
{
  MetaVirtualMonitor *monitor;

  monitor = meta_create_test_monitor (test_context, 800, 600, 60.0);
  run_client_ok ("output-explicit");
  g_object_unref (monitor);
  reload_monitors ();
}

static void
layer_shell_output_default (void)
{
  MetaVirtualMonitor *monitor;

  monitor = meta_create_test_monitor (test_context, 800, 600, 60.0);
  run_client_ok ("output-default");
  g_object_unref (monitor);
  reload_monitors ();
}

static void
layer_shell_output_removed (void)
{
  MetaWaylandTestClient *wayland_test_client;
  MetaVirtualMonitor *monitor;

  monitor = meta_create_test_monitor (test_context, 800, 600, 60.0);
  wayland_test_client =
    meta_wayland_test_client_new_with_args (test_context,
                                            LAYER_SHELL_CLIENT,
                                            "output-removed",
                                            NULL);
  meta_wayland_test_driver_wait_for_sync_point (test_driver, 0);
  g_object_unref (monitor);
  reload_monitors ();
  meta_wayland_test_driver_emit_sync_event (test_driver, 0);
  meta_wayland_test_client_finish (wayland_test_client);
}

static void
layer_shell_output_already_removed (void)
{
  MetaWaylandTestClient *wayland_test_client;
  MetaVirtualMonitor *monitor;

  monitor = meta_create_test_monitor (test_context, 800, 600, 60.0);
  wayland_test_client =
    meta_wayland_test_client_new_with_args (test_context,
                                            LAYER_SHELL_CLIENT,
                                            "output-already-removed",
                                            NULL);
  meta_wayland_test_driver_wait_for_sync_point (test_driver, 0);
  g_object_unref (monitor);
  reload_monitors ();
  meta_wayland_test_driver_emit_sync_event (test_driver, 0);
  meta_wayland_test_client_finish (wayland_test_client);
}

static void
init_tests (void)
{
  MetaContext *context = test_context;

  g_signal_connect (context, "before-tests",
                    G_CALLBACK (on_before_tests), NULL);
  g_signal_connect (context, "after-tests",
                    G_CALLBACK (on_after_tests), NULL);

  g_test_add_func ("/wayland/layer-shell/valid-lifecycle",
                   layer_shell_valid_lifecycle);
  g_test_add_func ("/wayland/layer-shell/unmap-remap",
                   layer_shell_unmap_remap);
  g_test_add_func ("/wayland/layer-shell/remap-without-configure",
                   layer_shell_remap_without_configure);
  g_test_add_func ("/wayland/layer-shell/buffer-before-configure",
                   layer_shell_buffer_before_configure);
  g_test_add_func ("/wayland/layer-shell/buffer-before-ack",
                   layer_shell_buffer_before_ack);
  g_test_add_func ("/wayland/layer-shell/unknown-ack-serial",
                   layer_shell_unknown_ack_serial);
  g_test_add_func ("/wayland/layer-shell/duplicate-ack-serial",
                   layer_shell_duplicate_ack_serial);
  g_test_add_func ("/wayland/layer-shell/already-constructed-buffer",
                   layer_shell_already_constructed_buffer);
  g_test_add_func ("/wayland/layer-shell/already-constructed-attached",
                   layer_shell_already_constructed_attached);
  g_test_add_func ("/wayland/layer-shell/already-constructed-empty-commit",
                   layer_shell_already_constructed_empty_commit);
  g_test_add_func ("/wayland/layer-shell/role-conflict",
                   layer_shell_role_conflict);
  g_test_add_func ("/wayland/layer-shell/decoration/after-empty-commit",
                   layer_shell_decoration_after_empty_commit);
  g_test_add_func ("/wayland/layer-shell/decoration/buffer-attached",
                   layer_shell_decoration_buffer_attached);
  g_test_add_func ("/wayland/layer-shell/surface-reuse",
                   layer_shell_surface_reuse);
  g_test_add_func ("/wayland/layer-shell/gamma-before-outputs",
                   layer_shell_gamma_before_outputs);
  g_test_add_func ("/wayland/layer-shell/surface-reuse-mapped",
                   layer_shell_surface_reuse_mapped);
  g_test_add_func ("/wayland/layer-shell/invalid-layer",
                   layer_shell_invalid_layer);
  g_test_add_func ("/wayland/layer-shell/valid-stretch",
                   layer_shell_valid_stretch);
  g_test_add_func ("/wayland/layer-shell/valid-width-stretch",
                   layer_shell_valid_width_stretch);
  g_test_add_func ("/wayland/layer-shell/valid-keyboard-interactivity",
                   layer_shell_valid_keyboard_interactivity);
  g_test_add_func ("/wayland/layer-shell/valid-exclusive-edge-corner",
                   layer_shell_valid_exclusive_edge_corner);
  g_test_add_func ("/wayland/layer-shell/exclusive-edge-reset",
                   layer_shell_exclusive_edge_reset);
  g_test_add_func ("/wayland/layer-shell/invalid-size-width",
                   layer_shell_invalid_size_width);
  g_test_add_func ("/wayland/layer-shell/invalid-size-height",
                   layer_shell_invalid_size_height);
  g_test_add_func ("/wayland/layer-shell/invalid-size-default",
                   layer_shell_invalid_size_default);
  g_test_add_func ("/wayland/layer-shell/invalid-size-after-map",
                   layer_shell_invalid_size_after_map);
  g_test_add_func ("/wayland/layer-shell/invalid-anchor",
                   layer_shell_invalid_anchor);
  g_test_add_func ("/wayland/layer-shell/invalid-keyboard-interactivity",
                   layer_shell_invalid_keyboard_interactivity);
  g_test_add_func ("/wayland/layer-shell/invalid-exclusive-edge-multiple",
                   layer_shell_invalid_exclusive_edge_multiple);
  g_test_add_func ("/wayland/layer-shell/invalid-exclusive-edge-bits",
                   layer_shell_invalid_exclusive_edge_bits);
  g_test_add_func ("/wayland/layer-shell/invalid-exclusive-edge-not-anchored",
                   layer_shell_invalid_exclusive_edge_not_anchored);
  g_test_add_func ("/wayland/layer-shell/invalid-layer-set",
                   layer_shell_invalid_layer_set);
  g_test_add_func ("/wayland/layer-shell/geometry-anchors",
                   layer_shell_geometry_anchors);
  g_test_add_func ("/wayland/layer-shell/geometry-stretch",
                   layer_shell_geometry_stretch);
  g_test_add_func ("/wayland/layer-shell/geometry-exclusive-top",
                   layer_shell_geometry_exclusive_top);
  g_test_add_func ("/wayland/layer-shell/geometry-exclusive-multiple",
                   layer_shell_geometry_exclusive_multiple);
  g_test_add_func ("/wayland/layer-shell/geometry-zone-minus-one",
                   layer_shell_geometry_zone_minus_one);
  g_test_add_func ("/wayland/layer-shell/geometry-exclusive-margin",
                   layer_shell_geometry_exclusive_margin);
  g_test_add_func ("/wayland/layer-shell/geometry-exclusive-any-layer",
                   layer_shell_geometry_exclusive_any_layer);
  g_test_add_func ("/wayland/layer-shell/geometry-unmap-releases-zone",
                   layer_shell_geometry_unmap_releases_zone);
  g_test_add_func ("/wayland/layer-shell/geometry-destroy-releases-zone",
                   layer_shell_geometry_destroy_releases_zone);
  g_test_add_func ("/wayland/layer-shell/work-area-top",
                   layer_shell_work_area_top);
  g_test_add_func ("/wayland/layer-shell/work-area-multiple",
                   layer_shell_work_area_multiple);
  g_test_add_func ("/wayland/layer-shell/work-area-right",
                   layer_shell_work_area_right);
  g_test_add_func ("/wayland/layer-shell/work-area-margin",
                   layer_shell_work_area_margin);
  g_test_add_func ("/wayland/layer-shell/work-area-zone-minus-one",
                   layer_shell_work_area_zone_minus_one);
  g_test_add_func ("/wayland/layer-shell/work-area-unmap",
                   layer_shell_work_area_unmap);
  g_test_add_func ("/wayland/layer-shell/work-area-destroy",
                   layer_shell_work_area_destroy);
  g_test_add_func ("/wayland/layer-shell/stacking-layers",
                   layer_shell_stacking_layers);
  g_test_add_func ("/wayland/layer-shell/stacking-set-layer",
                   layer_shell_stacking_set_layer);
  g_test_add_func ("/wayland/layer-shell/stacking-fullscreen",
                   layer_shell_stacking_fullscreen);
  g_test_add_func ("/wayland/layer-shell/focus-none",
                   layer_shell_focus_none);
  g_test_add_func ("/wayland/layer-shell/focus-on-demand",
                   layer_shell_focus_on_demand);
  g_test_add_func ("/wayland/layer-shell/focus-exclusive",
                   layer_shell_focus_exclusive);
  g_test_add_func ("/wayland/layer-shell/focus-exclusive-bottom",
                   layer_shell_focus_exclusive_bottom);
  g_test_add_func ("/wayland/layer-shell/focus-exclusive-priority",
                   layer_shell_focus_exclusive_priority);
  g_test_add_func ("/wayland/layer-shell/focus-change",
                   layer_shell_focus_change);
  g_test_add_func ("/wayland/layer-shell/popup-valid",
                   layer_shell_popup_valid);
  g_test_add_func ("/wayland/layer-shell/popup-parent-unmapped",
                   layer_shell_popup_parent_unmapped);
  g_test_add_func ("/wayland/layer-shell/popup-already-parented",
                   layer_shell_popup_already_parented);
  g_test_add_func ("/wayland/layer-shell/popup-grab-before-parent",
                   layer_shell_popup_grab_before_parent);
  g_test_add_func ("/wayland/layer-shell/popup-grab-mapped",
                   layer_shell_popup_grab_mapped);
  g_test_add_func ("/wayland/layer-shell/hardening/surface-destroyed-first",
                   layer_shell_work_area_surface_destroyed_first);
  g_test_add_func ("/wayland/layer-shell/hardening/abrupt-exit",
                   layer_shell_hardening_abrupt_exit);
  g_test_add_func ("/wayland/layer-shell/hardening/stress",
                   layer_shell_work_area_stress);
  g_test_add_func ("/wayland/layer-shell/policy-off",
                   layer_shell_policy_off);
  g_test_add_func ("/wayland/layer-shell/policy-restricted",
                   layer_shell_policy_restricted);
  g_test_add_func ("/wayland/layer-shell/output-explicit",
                   layer_shell_output_explicit);
  g_test_add_func ("/wayland/layer-shell/output-default",
                   layer_shell_output_default);
  g_test_add_func ("/wayland/layer-shell/output-removed",
                   layer_shell_output_removed);
  g_test_add_func ("/wayland/layer-shell/output-already-removed",
                   layer_shell_output_already_removed);
}

int
main (int   argc,
      char *argv[])
{
  meta_run_wayland_tests (argc, argv, init_tests);
}
