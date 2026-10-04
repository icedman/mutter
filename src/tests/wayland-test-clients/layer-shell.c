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

#include <glib.h>
#include <wayland-client.h>

#include "wayland-test-client-utils.h"

typedef struct _LayerSurface
{
  WaylandDisplay *display;
  struct wl_surface *wl_surface;
  struct zwlr_layer_surface_v1 *layer_surface;

  uint32_t color;

  gboolean configured;
  uint32_t configured_width;
  uint32_t configured_height;
} LayerSurface;

static void
handle_layer_surface_configure (void                         *data,
                                struct zwlr_layer_surface_v1 *layer_surface,
                                uint32_t                      serial,
                                uint32_t                      width,
                                uint32_t                      height)
{
  LayerSurface *surface = data;

  surface->configured = TRUE;
  surface->configured_width = width;
  surface->configured_height = height;

  zwlr_layer_surface_v1_ack_configure (layer_surface, serial);
  draw_surface (surface->display, surface->wl_surface,
                width, height, surface->color);
  wl_surface_commit (surface->wl_surface);
}

static void
handle_layer_surface_closed (void                         *data,
                             struct zwlr_layer_surface_v1 *layer_surface)
{
  g_error ("Unexpected 'closed' event");
}

static const struct zwlr_layer_surface_v1_listener layer_surface_listener = {
  handle_layer_surface_configure,
  handle_layer_surface_closed,
};

static LayerSurface *
layer_surface_new (WaylandDisplay *display,
                   const char     *namespace,
                   uint32_t        layer,
                   uint32_t        anchor,
                   uint32_t        width,
                   uint32_t        height,
                   int32_t         exclusive_zone,
                   int32_t         margin,
                   uint32_t        color)
{
  LayerSurface *surface;

  surface = g_new0 (LayerSurface, 1);
  surface->display = display;
  surface->color = color;
  surface->wl_surface = wl_compositor_create_surface (display->compositor);
  surface->layer_surface =
    zwlr_layer_shell_v1_get_layer_surface (display->layer_shell,
                                           surface->wl_surface,
                                           NULL,
                                           layer,
                                           namespace);
  zwlr_layer_surface_v1_add_listener (surface->layer_surface,
                                      &layer_surface_listener,
                                      surface);

  zwlr_layer_surface_v1_set_size (surface->layer_surface, width, height);
  zwlr_layer_surface_v1_set_anchor (surface->layer_surface, anchor);
  zwlr_layer_surface_v1_set_exclusive_zone (surface->layer_surface,
                                            exclusive_zone);
  zwlr_layer_surface_v1_set_margin (surface->layer_surface,
                                    margin, margin, margin, margin);

  /* Initial commit, without a buffer. */
  wl_surface_commit (surface->wl_surface);

  return surface;
}

static void
layer_surface_free (LayerSurface *surface)
{
  zwlr_layer_surface_v1_destroy (surface->layer_surface);
  wl_surface_destroy (surface->wl_surface);
  g_free (surface);
}

static void
wait_for_configured (LayerSurface *surface)
{
  while (!surface->configured)
    wayland_display_dispatch (surface->display);
}

static void
test_top_panel (WaylandDisplay *display)
{
  LayerSurface *panel;

  panel = layer_surface_new (display, "layer-shell-top",
                             ZWLR_LAYER_SHELL_V1_LAYER_TOP,
                             (ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                              ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                              ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT),
                             0, 30, 30, 0,
                             0xff336699);
  wait_for_configured (panel);
  g_assert_cmpuint (panel->configured_width, ==, 640);
  g_assert_cmpuint (panel->configured_height, ==, 30);

  test_driver_sync_point (display->test_driver, 0, NULL);
  wait_for_sync_event (display, 0);

  layer_surface_free (panel);
}

static void
test_corner_margin (WaylandDisplay *display)
{
  LayerSurface *surface;

  surface = layer_surface_new (display, "layer-shell-corner",
                               ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
                               (ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT),
                               100, 50, 0, 10,
                               0xffff0000);
  wait_for_configured (surface);
  g_assert_cmpuint (surface->configured_width, ==, 100);
  g_assert_cmpuint (surface->configured_height, ==, 50);

  test_driver_sync_point (display->test_driver, 0, NULL);
  wait_for_sync_event (display, 0);

  layer_surface_free (surface);
}

static void
test_stacked_panels (WaylandDisplay *display)
{
  LayerSurface *panel1;
  LayerSurface *panel2;
  uint32_t anchor = (ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                     ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                     ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);

  panel1 = layer_surface_new (display, "layer-shell-panel-1",
                              ZWLR_LAYER_SHELL_V1_LAYER_TOP, anchor,
                              0, 30, 30, 0,
                              0xff00ff00);
  wait_for_configured (panel1);

  panel2 = layer_surface_new (display, "layer-shell-panel-2",
                              ZWLR_LAYER_SHELL_V1_LAYER_TOP, anchor,
                              0, 20, 20, 0,
                              0xff0000ff);
  wait_for_configured (panel2);
  g_assert_cmpuint (panel2->configured_width, ==, 640);
  g_assert_cmpuint (panel2->configured_height, ==, 20);

  test_driver_sync_point (display->test_driver, 0, NULL);
  wait_for_sync_event (display, 0);

  layer_surface_free (panel2);
  layer_surface_free (panel1);
}

static void
test_stacking (WaylandDisplay *display)
{
  g_autoptr (WaylandSurface) normal_surface = NULL;
  LayerSurface *bg;
  LayerSurface *bottom;
  LayerSurface *top;
  LayerSurface *overlay;

  /* BACKGROUND */
  bg = layer_surface_new (display, "layer-shell-bg",
                          ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,
                          ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT,
                          10, 10, -1, 0,
                          0xff111111);
  wait_for_configured (bg);

  /* BOTTOM */
  bottom = layer_surface_new (display, "layer-shell-bottom",
                              ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM,
                              ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT,
                              10, 10, -1, 0,
                              0xff222222);
  wait_for_configured (bottom);

  /* NORMAL WINDOW */
  normal_surface = wayland_surface_new (display, "normal-window", 10, 10, 0xffffffff);
  wl_surface_commit (normal_surface->wl_surface);
  wait_for_window_configured (display, normal_surface);

  /* TOP */
  top = layer_surface_new (display, "layer-shell-top",
                           ZWLR_LAYER_SHELL_V1_LAYER_TOP,
                           ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT,
                           10, 10, -1, 0,
                           0xff333333);
  wait_for_configured (top);

  /* OVERLAY */
  overlay = layer_surface_new (display, "layer-shell-overlay",
                               ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
                               ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT,
                               10, 10, -1, 0,
                               0xff444444);
  wait_for_configured (overlay);

  /* Sync point 0: basic layer setup. */
  test_driver_sync_point (display->test_driver, 0, NULL);
  wait_for_sync_event (display, 0);

  /* Sync point 1: fullscreen normal-window, which should drop TOP layer to bottom. */
  xdg_toplevel_set_fullscreen (normal_surface->xdg_toplevel, NULL);
  wl_surface_commit (normal_surface->wl_surface);
  test_driver_sync_point (display->test_driver, 1, NULL);
  wait_for_sync_event (display, 1);

  /* Sync point 2: unfullscreen normal-window, change TOP layer to BACKGROUND. */
  xdg_toplevel_unset_fullscreen (normal_surface->xdg_toplevel);
  wl_surface_commit (normal_surface->wl_surface);

  zwlr_layer_surface_v1_set_layer (top->layer_surface,
                                   ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND);
  wl_surface_commit (top->wl_surface);

  test_driver_sync_point (display->test_driver, 2, NULL);
  wait_for_sync_event (display, 2);

  layer_surface_free (overlay);
  layer_surface_free (top);
  layer_surface_free (bottom);
  layer_surface_free (bg);
}

int
main (int    argc,
      char **argv)
{
  g_autoptr (WaylandDisplay) display = NULL;
  const char *test;

  g_assert_cmpint (argc, ==, 2);
  test = argv[1];

  display = wayland_display_new (WAYLAND_DISPLAY_CAPABILITY_TEST_DRIVER);
  g_assert_nonnull (display->layer_shell);

  if (g_strcmp0 (test, "top-panel") == 0)
    test_top_panel (display);
  else if (g_strcmp0 (test, "corner-margin") == 0)
    test_corner_margin (display);
  else if (g_strcmp0 (test, "stacked-panels") == 0)
    test_stacked_panels (display);
  else if (g_strcmp0 (test, "stacking") == 0)
    test_stacking (display);
  else
    g_error ("Unknown test '%s'", test);

  return EXIT_SUCCESS;
}
