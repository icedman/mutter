/*
 * Copyright (C) 2026 The Mutter Authors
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

#include "core/window-private.h"
#include "core/stack.h"
#include "tests/meta-test-utils.h"
#include "tests/meta-wayland-test-driver.h"
#include "tests/meta-wayland-test-runner.h"
#include "tests/meta-wayland-test-utils.h"

/* The test runner uses a single 640x480 virtual monitor. */

static void
wait_for_sync_point (unsigned int sync_point)
{
  meta_wayland_test_driver_wait_for_sync_point (test_driver, sync_point);
}

static MetaWindow *
wait_for_layer_window (const char *namespace)
{
  MetaWindow *window;

  window = meta_wait_for_client_window (test_context, namespace);
  meta_wait_for_window_shown (window);

  return window;
}

static void
assert_frame_rect (MetaWindow *window,
                   int         x,
                   int         y,
                   int         width,
                   int         height)
{
  MtkRectangle rect;

  meta_window_get_frame_rect (window, &rect);
  g_assert_cmpint (rect.x, ==, x);
  g_assert_cmpint (rect.y, ==, y);
  g_assert_cmpint (rect.width, ==, width);
  g_assert_cmpint (rect.height, ==, height);
}

static void
layer_shell_top_panel (void)
{
  MetaWaylandTestClient *wayland_test_client;
  MetaWindow *window;

  wayland_test_client =
    meta_wayland_test_client_new_with_args (test_context,
                                            "layer-shell",
                                            "top-panel",
                                            NULL);
  wait_for_sync_point (0);

  window = wait_for_layer_window ("layer-shell-top");
  g_assert_cmpint (meta_window_get_window_type (window), ==, META_WINDOW_DOCK);
  g_assert_true (meta_window_is_on_all_workspaces (window));
  assert_frame_rect (window, 0, 0, 640, 30);

  meta_wayland_test_driver_emit_sync_event (test_driver, 0);
  meta_wayland_test_client_finish (wayland_test_client);
}

static void
layer_shell_corner_margin (void)
{
  MetaWaylandTestClient *wayland_test_client;
  MetaWindow *window;

  wayland_test_client =
    meta_wayland_test_client_new_with_args (test_context,
                                            "layer-shell",
                                            "corner-margin",
                                            NULL);
  wait_for_sync_point (0);

  window = wait_for_layer_window ("layer-shell-corner");
  assert_frame_rect (window, 640 - 100 - 10, 480 - 50 - 10, 100, 50);

  meta_wayland_test_driver_emit_sync_event (test_driver, 0);
  meta_wayland_test_client_finish (wayland_test_client);
}

static void
layer_shell_stacked_panels (void)
{
  MetaWaylandTestClient *wayland_test_client;
  MetaWindow *panel1;
  MetaWindow *panel2;

  wayland_test_client =
    meta_wayland_test_client_new_with_args (test_context,
                                            "layer-shell",
                                            "stacked-panels",
                                            NULL);
  wait_for_sync_point (0);

  panel1 = wait_for_layer_window ("layer-shell-panel-1");
  panel2 = wait_for_layer_window ("layer-shell-panel-2");
  assert_frame_rect (panel1, 0, 0, 640, 30);
  assert_frame_rect (panel2, 0, 30, 640, 20);

  meta_wayland_test_driver_emit_sync_event (test_driver, 0);
  meta_wayland_test_client_finish (wayland_test_client);
}

static int
get_window_stack_index (MetaWindow *window)
{
  MetaDisplay *display = meta_window_get_display (window);
  GList *windows;
  int index;

  windows = meta_stack_list_windows (display->stack, NULL);
  index = g_list_index (windows, window);
  g_list_free (windows);

  return index;
}

static void
layer_shell_stacking (void)
{
  MetaWaylandTestClient *wayland_test_client;
  MetaWindow *bg;
  MetaWindow *bottom;
  MetaWindow *normal;
  MetaWindow *top;
  MetaWindow *overlay;

  wayland_test_client =
    meta_wayland_test_client_new_with_args (test_context,
                                            "layer-shell",
                                            "stacking",
                                            NULL);
  wait_for_sync_point (0);

  bg = wait_for_layer_window ("layer-shell-bg");
  bottom = wait_for_layer_window ("layer-shell-bottom");
  normal = wait_for_layer_window ("normal-window");
  top = wait_for_layer_window ("layer-shell-top");
  overlay = wait_for_layer_window ("layer-shell-overlay");

  /* Assert stacking order: bg < bottom < normal < top < overlay */
  int idx_bg = get_window_stack_index (bg);
  int idx_bottom = get_window_stack_index (bottom);
  int idx_normal = get_window_stack_index (normal);
  int idx_top = get_window_stack_index (top);
  int idx_overlay = get_window_stack_index (overlay);

  g_print ("SP0: bg=%d, bottom=%d, normal=%d, top=%d, overlay=%d\n",
           idx_bg, idx_bottom, idx_normal, idx_top, idx_overlay);

  g_assert_cmpint (idx_bg, !=, -1);
  g_assert_cmpint (idx_bottom, !=, -1);
  g_assert_cmpint (idx_normal, !=, -1);
  g_assert_cmpint (idx_top, !=, -1);
  g_assert_cmpint (idx_overlay, !=, -1);

  g_assert_cmpint (idx_bg, <, idx_bottom);
  g_assert_cmpint (idx_bottom, <, idx_normal);
  g_assert_cmpint (idx_normal, <, idx_top);
  g_assert_cmpint (idx_top, <, idx_overlay);

  meta_wayland_test_driver_emit_sync_event (test_driver, 0);
  wait_for_sync_point (1);

  /* normal window is now fullscreen, top should drop to bottom layer, below normal window */
  idx_normal = get_window_stack_index (normal);
  idx_top = get_window_stack_index (top);
  g_print ("SP1: normal=%d, top=%d, normal_fullscreen=%d, monitor_fullscreen=%d\n",
           idx_normal, idx_top,
           meta_window_is_fullscreen (normal),
           normal->monitor ? normal->monitor->in_fullscreen : -1);
  g_assert_cmpint (idx_top, <, idx_normal);

  meta_wayland_test_driver_emit_sync_event (test_driver, 1);
  wait_for_sync_point (2);

  /* normal window is unfullscreened, top is changed to background layer, below bottom */
  idx_bottom = get_window_stack_index (bottom);
  idx_top = get_window_stack_index (top);
  g_assert_cmpint (idx_top, <, idx_bottom);

  meta_wayland_test_driver_emit_sync_event (test_driver, 2);
  meta_wayland_test_client_finish (wayland_test_client);
}

static void
init_tests (void)
{
  g_test_add_func ("/wayland/layer-shell/top-panel",
                   layer_shell_top_panel);
  g_test_add_func ("/wayland/layer-shell/corner-margin",
                   layer_shell_corner_margin);
  g_test_add_func ("/wayland/layer-shell/stacked-panels",
                   layer_shell_stacked_panels);
  g_test_add_func ("/wayland/layer-shell/stacking",
                   layer_shell_stacking);
}

int
main (int   argc,
      char *argv[])
{
  meta_run_wayland_tests (argc, argv, init_tests);
}
