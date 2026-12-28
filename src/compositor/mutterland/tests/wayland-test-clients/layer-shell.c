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

#include <errno.h>
#include <glib.h>
#include <wayland-client.h>

#include "wayland-test-client-utils.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"

#define ANCHOR_ALL (ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | \
                    ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | \
                    ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | \
                    ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT)

static struct zwlr_layer_shell_v1 *layer_shell;

typedef struct _LayerClient
{
  WaylandDisplay *display;
  struct wl_surface *surface;
  struct zwlr_layer_surface_v1 *layer_surface;
  struct wl_buffer *buffer;
  struct wp_viewport *viewport;
  struct wl_output *output;
  uint32_t last_serial;
  int n_configures;
  uint32_t width;
  uint32_t height;
  gboolean closed;
} LayerClient;

static void
layer_surface_configure (void                         *data,
                         struct zwlr_layer_surface_v1 *layer_surface,
                         uint32_t                      serial,
                         uint32_t                      width,
                         uint32_t                      height)
{
  LayerClient *client = data;

  client->last_serial = serial;
  client->width = width;
  client->height = height;
  client->n_configures++;
}

static void
layer_surface_closed (void                         *data,
                      struct zwlr_layer_surface_v1 *layer_surface)
{
  LayerClient *client = data;

  client->closed = TRUE;
}

static const struct zwlr_layer_surface_v1_listener layer_surface_listener = {
  layer_surface_configure,
  layer_surface_closed,
};

static LayerClient *
layer_client_new (WaylandDisplay *display)
{
  LayerClient *client = g_new0 (LayerClient, 1);

  g_assert_nonnull (layer_shell);

  client->display = display;
  client->surface = wl_compositor_create_surface (display->compositor);
  client->viewport = wp_viewporter_get_viewport (display->viewporter,
                                                 client->surface);
  client->buffer =
    wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer (
      display->single_pixel_mgr, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff);

  return client;
}

static void
layer_client_create_layer_surface (LayerClient *client)
{
  client->layer_surface =
    zwlr_layer_shell_v1_get_layer_surface (layer_shell,
                                           client->surface,
                                           client->output,
                                           ZWLR_LAYER_SHELL_V1_LAYER_TOP,
                                           "mutter-test");
  zwlr_layer_surface_v1_add_listener (client->layer_surface,
                                      &layer_surface_listener,
                                      client);
  zwlr_layer_surface_v1_set_size (client->layer_surface, 64, 32);
  zwlr_layer_surface_v1_set_anchor (client->layer_surface,
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP);
}

static void
layer_client_free (LayerClient *client)
{
  g_clear_pointer (&client->layer_surface, zwlr_layer_surface_v1_destroy);
  g_clear_pointer (&client->viewport, wp_viewport_destroy);
  g_clear_pointer (&client->buffer, wl_buffer_destroy);
  g_clear_pointer (&client->surface, wl_surface_destroy);
  g_free (client);
}

static void
layer_client_commit_buffer (LayerClient *client)
{
  /* Make the surface as large as the last configure asked for. */
  if (client->width > 0 && client->height > 0)
    wp_viewport_set_destination (client->viewport,
                                 client->width, client->height);

  wl_surface_attach (client->surface, client->buffer, 0, 0);
  wl_surface_damage_buffer (client->surface, 0, 0, 1, 1);
  wl_surface_commit (client->surface);
}

static void
layer_client_commit_empty (LayerClient *client)
{
  wl_surface_commit (client->surface);
}

static void
layer_client_unmap (LayerClient *client)
{
  wl_surface_attach (client->surface, NULL, 0, 0);
  wl_surface_commit (client->surface);
}

/* Do the initial empty commit and wait for the configure. */
static void
layer_client_wait_for_configure (LayerClient *client)
{
  int n_configures = client->n_configures;

  layer_client_commit_empty (client);
  while (client->n_configures == n_configures)
    g_assert_cmpint (wl_display_dispatch (client->display->display), !=, -1);
}

static void
layer_client_ack_configure (LayerClient *client)
{
  zwlr_layer_surface_v1_ack_configure (client->layer_surface,
                                       client->last_serial);
}

static void
assert_no_error (LayerClient *client)
{
  g_assert_cmpint (wl_display_roundtrip (client->display->display), !=, -1);
  g_assert_cmpint (wl_display_get_error (client->display->display), ==, 0);
}

static void
assert_protocol_error (LayerClient                *client,
                       const struct wl_interface  *interface,
                       uint32_t                    code)
{
  const struct wl_interface *error_interface = NULL;

  g_assert_cmpint (wl_display_roundtrip (client->display->display), ==, -1);
  g_assert_cmpint (wl_display_get_error (client->display->display),
                   ==,
                   EPROTO);
  g_assert_cmpuint (wl_display_get_protocol_error (client->display->display,
                                                   &error_interface,
                                                   NULL),
                    ==,
                    code);
  g_assert_true (error_interface == interface);
}

static int
test_valid_lifecycle (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  layer_client_wait_for_configure (client);
  g_assert_cmpint (client->n_configures, >=, 1);

  layer_client_ack_configure (client);
  layer_client_commit_buffer (client);
  assert_no_error (client);

  /* Commit again with a new size: state updates keep working once mapped. */
  zwlr_layer_surface_v1_set_size (client->layer_surface, 128, 48);
  layer_client_commit_buffer (client);
  assert_no_error (client);

  layer_client_free (client);
  g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);
  g_assert_cmpint (wl_display_get_error (display->display), ==, 0);

  return EXIT_SUCCESS;
}

static int
test_unmap_remap (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);
  int n_configures;

  layer_client_create_layer_surface (client);
  layer_client_wait_for_configure (client);
  layer_client_ack_configure (client);
  layer_client_commit_buffer (client);
  assert_no_error (client);

  /* Null buffer unmaps the surface and resets the configure state. */
  layer_client_unmap (client);
  assert_no_error (client);
  n_configures = client->n_configures;

  /* Remapping needs: empty commit, new configure, ack, then buffer. */
  layer_client_wait_for_configure (client);
  g_assert_cmpint (client->n_configures, >, n_configures);
  layer_client_ack_configure (client);
  layer_client_commit_buffer (client);
  assert_no_error (client);

  layer_client_free (client);

  return EXIT_SUCCESS;
}

static int
test_remap_without_configure (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  layer_client_wait_for_configure (client);
  layer_client_ack_configure (client);
  layer_client_commit_buffer (client);
  assert_no_error (client);

  layer_client_unmap (client);
  assert_no_error (client);

  /* Attaching a buffer straight after unmap is a protocol error. */
  layer_client_commit_buffer (client);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE);

  return EXIT_SUCCESS;
}

static int
test_buffer_before_configure (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  layer_client_commit_buffer (client);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE);

  return EXIT_SUCCESS;
}

static int
test_buffer_before_ack (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  layer_client_wait_for_configure (client);
  /* Configure received, but not acked. */
  layer_client_commit_buffer (client);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE);

  return EXIT_SUCCESS;
}

static int
test_unknown_ack_serial (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  layer_client_wait_for_configure (client);
  zwlr_layer_surface_v1_ack_configure (client->layer_surface,
                                       client->last_serial + 1000);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE);

  return EXIT_SUCCESS;
}

static int
test_duplicate_ack_serial (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  layer_client_wait_for_configure (client);
  layer_client_ack_configure (client);
  assert_no_error (client);

  /* The serial was consumed by the first ack. */
  layer_client_ack_configure (client);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE);

  return EXIT_SUCCESS;
}

static int
test_already_constructed_buffer (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  /* Attached and committed a buffer before getting the layer surface. */
  layer_client_commit_buffer (client);
  layer_client_create_layer_surface (client);
  assert_protocol_error (client,
                         &zwlr_layer_shell_v1_interface,
                         ZWLR_LAYER_SHELL_V1_ERROR_ALREADY_CONSTRUCTED);

  return EXIT_SUCCESS;
}

static int
test_already_constructed_attached (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  /* Attached (not yet committed) buffer before getting the layer surface. */
  wl_surface_attach (client->surface, client->buffer, 0, 0);
  layer_client_create_layer_surface (client);
  assert_protocol_error (client,
                         &zwlr_layer_shell_v1_interface,
                         ZWLR_LAYER_SHELL_V1_ERROR_ALREADY_CONSTRUCTED);

  return EXIT_SUCCESS;
}

static int
test_already_constructed_empty_commit (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  /* Any earlier commit counts, even without a buffer. */
  layer_client_commit_empty (client);
  layer_client_create_layer_surface (client);
  assert_protocol_error (client,
                         &zwlr_layer_shell_v1_interface,
                         ZWLR_LAYER_SHELL_V1_ERROR_ALREADY_CONSTRUCTED);

  return EXIT_SUCCESS;
}

static int
test_role_conflict (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);
  struct xdg_surface *xdg_surface;

  xdg_surface = xdg_wm_base_get_xdg_surface (display->xdg_wm_base,
                                             client->surface);
  g_assert_nonnull (xdg_surface);
  xdg_surface_get_toplevel (xdg_surface);
  layer_client_create_layer_surface (client);
  assert_protocol_error (client,
                         &zwlr_layer_shell_v1_interface,
                         ZWLR_LAYER_SHELL_V1_ERROR_ROLE);

  return EXIT_SUCCESS;
}

static struct zxdg_decoration_manager_v1 *decoration_manager;

static void
handle_decoration_registry_global (void               *data,
                                   struct wl_registry *registry,
                                   uint32_t            id,
                                   const char         *interface,
                                   uint32_t            version)
{
  if (strcmp (interface, zxdg_decoration_manager_v1_interface.name) == 0)
    {
      decoration_manager =
        wl_registry_bind (registry, id,
                          &zxdg_decoration_manager_v1_interface, 1);
    }
}

static void
handle_decoration_registry_global_remove (void               *data,
                                          struct wl_registry *registry,
                                          uint32_t            name)
{
}

static const struct wl_registry_listener decoration_registry_listener = {
  handle_decoration_registry_global,
  handle_decoration_registry_global_remove,
};

static void
bind_decoration_manager (WaylandDisplay *display)
{
  struct wl_registry *registry;

  registry = wl_display_get_registry (display->display);
  wl_registry_add_listener (registry, &decoration_registry_listener, NULL);
  wl_display_roundtrip (display->display);
  wl_registry_destroy (registry);
  g_assert_nonnull (decoration_manager);
}

static void
decoration_xdg_surface_configure (void               *data,
                                  struct xdg_surface *xdg_surface,
                                  uint32_t            serial)
{
  gboolean *configured = data;

  xdg_surface_ack_configure (xdg_surface, serial);
  *configured = TRUE;
}

static const struct xdg_surface_listener decoration_xdg_surface_listener = {
  decoration_xdg_surface_configure,
};

/*
 * Some toolkits (SDL) commit a null buffer to a new wl_surface before giving
 * it a role. That must not count as having a buffer.
 */
static int
test_decoration_after_empty_commit (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);
  struct zxdg_toplevel_decoration_v1 *decoration;
  struct xdg_surface *xdg_surface;
  struct xdg_toplevel *xdg_toplevel;
  gboolean configured = FALSE;

  bind_decoration_manager (display);

  layer_client_unmap (client);
  xdg_surface = xdg_wm_base_get_xdg_surface (display->xdg_wm_base,
                                             client->surface);
  xdg_surface_add_listener (xdg_surface, &decoration_xdg_surface_listener,
                            &configured);
  xdg_toplevel = xdg_surface_get_toplevel (xdg_surface);
  decoration =
    zxdg_decoration_manager_v1_get_toplevel_decoration (decoration_manager,
                                                        xdg_toplevel);
  assert_no_error (client);

  layer_client_commit_empty (client);
  while (!configured)
    g_assert_cmpint (wl_display_dispatch (display->display), !=, -1);

  layer_client_commit_buffer (client);
  assert_no_error (client);

  zxdg_toplevel_decoration_v1_destroy (decoration);
  xdg_toplevel_destroy (xdg_toplevel);
  xdg_surface_destroy (xdg_surface);
  layer_client_free (client);

  return EXIT_SUCCESS;
}

static int
test_decoration_buffer_attached (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);
  struct xdg_surface *xdg_surface;
  struct xdg_toplevel *xdg_toplevel;

  bind_decoration_manager (display);

  xdg_surface = xdg_wm_base_get_xdg_surface (display->xdg_wm_base,
                                             client->surface);
  xdg_toplevel = xdg_surface_get_toplevel (xdg_surface);
  wl_surface_attach (client->surface, client->buffer, 0, 0);
  zxdg_decoration_manager_v1_get_toplevel_decoration (decoration_manager,
                                                      xdg_toplevel);
  assert_protocol_error (client,
                         &zxdg_toplevel_decoration_v1_interface,
                         ZXDG_TOPLEVEL_DECORATION_V1_ERROR_UNCONFIGURED_BUFFER);

  return EXIT_SUCCESS;
}

/*
 * Shells keep the wl_surface of a popup, destroy the layer surface to close it
 * and create a new one to open it again.
 */
static int
test_surface_reuse (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);
  int i;

  for (i = 0; i < 3; i++)
    {
      layer_client_create_layer_surface (client);
      layer_client_wait_for_configure (client);
      layer_client_ack_configure (client);
      layer_client_commit_buffer (client);
      assert_no_error (client);

      g_clear_pointer (&client->layer_surface, zwlr_layer_surface_v1_destroy);
      layer_client_unmap (client);
      assert_no_error (client);
    }

  return EXIT_SUCCESS;
}

/* Reuse is only allowed once the surface has no buffer anymore. */
static int
test_surface_reuse_mapped (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  layer_client_wait_for_configure (client);
  layer_client_ack_configure (client);
  layer_client_commit_buffer (client);

  g_clear_pointer (&client->layer_surface, zwlr_layer_surface_v1_destroy);
  layer_client_create_layer_surface (client);
  assert_protocol_error (client,
                         &zwlr_layer_shell_v1_interface,
                         ZWLR_LAYER_SHELL_V1_ERROR_ALREADY_CONSTRUCTED);

  return EXIT_SUCCESS;
}

typedef struct
{
  uint32_t gamma_name;
  int n_outputs;
} GlobalOrder;

static void
global_order_global (void               *data,
                     struct wl_registry *registry,
                     uint32_t            name,
                     const char         *interface,
                     uint32_t            version)
{
  GlobalOrder *order = data;

  if (g_str_equal (interface, "zwlr_gamma_control_manager_v1"))
    order->gamma_name = name;

  if (g_str_equal (interface, "wl_output"))
    {
      g_assert_cmpuint (order->gamma_name, !=, 0);
      order->n_outputs++;
    }
}

static void
global_order_global_remove (void               *data,
                            struct wl_registry *registry,
                            uint32_t            name)
{
}

static const struct wl_registry_listener global_order_listener = {
  global_order_global,
  global_order_global_remove,
};

/* The gamma manager is announced before the outputs, each listed once. */
static int
test_gamma_before_outputs (WaylandDisplay *display)
{
  struct wl_registry *registry;
  GlobalOrder order = { 0 };

  registry = wl_display_get_registry (display->display);
  wl_registry_add_listener (registry, &global_order_listener, &order);
  g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);
  g_assert_cmpint (order.n_outputs, ==, 1);
  wl_registry_destroy (registry);

  return EXIT_SUCCESS;
}

static int
test_invalid_layer (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  zwlr_layer_shell_v1_get_layer_surface (layer_shell,
                                         client->surface,
                                         NULL,
                                         42,
                                         "mutter-test");
  assert_protocol_error (client,
                         &zwlr_layer_shell_v1_interface,
                         ZWLR_LAYER_SHELL_V1_ERROR_INVALID_LAYER);

  return EXIT_SUCCESS;
}

/* Width 0 without left+right anchors is rejected on commit. */
static int
test_invalid_size_width (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_size (client->layer_surface, 0, 32);
  zwlr_layer_surface_v1_set_anchor (client->layer_surface,
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP);
  layer_client_commit_empty (client);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SIZE);

  return EXIT_SUCCESS;
}

/* Height 0 without top+bottom anchors is rejected on commit. */
static int
test_invalid_size_height (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_size (client->layer_surface, 64, 0);
  zwlr_layer_surface_v1_set_anchor (client->layer_surface,
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
  layer_client_commit_empty (client);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SIZE);

  return EXIT_SUCCESS;
}

/* Never calling set_size leaves 0x0, which needs anchors on all sides. */
static int
test_invalid_size_default (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_size (client->layer_surface, 0, 0);
  zwlr_layer_surface_v1_set_anchor (client->layer_surface, 0);
  layer_client_commit_empty (client);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SIZE);

  return EXIT_SUCCESS;
}

/* State changes made after mapping are validated on commit too. */
static int
test_invalid_size_after_map (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  layer_client_wait_for_configure (client);
  layer_client_ack_configure (client);
  layer_client_commit_buffer (client);
  assert_no_error (client);

  zwlr_layer_surface_v1_set_size (client->layer_surface, 0, 32);
  layer_client_commit_buffer (client);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SIZE);

  return EXIT_SUCCESS;
}

/* Zero sizes are fine when anchored to opposite edges. */
static int
test_valid_stretch (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_size (client->layer_surface, 0, 0);
  zwlr_layer_surface_v1_set_anchor (client->layer_surface,
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
  layer_client_wait_for_configure (client);
  layer_client_ack_configure (client);
  layer_client_commit_buffer (client);
  assert_no_error (client);

  return EXIT_SUCCESS;
}

/* Width 0 with left+right and a fixed height is valid. */
static int
test_valid_width_stretch (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_size (client->layer_surface, 0, 30);
  zwlr_layer_surface_v1_set_anchor (client->layer_surface,
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
  layer_client_wait_for_configure (client);
  layer_client_ack_configure (client);
  layer_client_commit_buffer (client);
  assert_no_error (client);

  return EXIT_SUCCESS;
}

/* Anchor bits outside the four edges are rejected immediately. */
static int
test_invalid_anchor (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_anchor (client->layer_surface, 0x10);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_ANCHOR);

  return EXIT_SUCCESS;
}

/* Unknown keyboard interactivity values are rejected. */
static int
test_invalid_keyboard_interactivity (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_keyboard_interactivity (client->layer_surface, 3);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_KEYBOARD_INTERACTIVITY);

  return EXIT_SUCCESS;
}

/* All three modes are accepted. */
static int
test_valid_keyboard_interactivity (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_keyboard_interactivity (client->layer_surface,
                                                    ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
  zwlr_layer_surface_v1_set_keyboard_interactivity (client->layer_surface,
                                                    ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
  zwlr_layer_surface_v1_set_keyboard_interactivity (client->layer_surface,
                                                    ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
  layer_client_wait_for_configure (client);
  assert_no_error (client);

  return EXIT_SUCCESS;
}

/* The exclusive edge must be a single edge. */
static int
test_invalid_exclusive_edge_multiple (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_exclusive_edge (client->layer_surface,
                                            ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                                            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_EXCLUSIVE_EDGE);

  return EXIT_SUCCESS;
}

/* Bits outside the four edges are not a valid exclusive edge. */
static int
test_invalid_exclusive_edge_bits (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_exclusive_edge (client->layer_surface, 0x10);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_EXCLUSIVE_EDGE);

  return EXIT_SUCCESS;
}

/* The exclusive edge must be one the surface is anchored to. */
static int
test_invalid_exclusive_edge_not_anchored (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_anchor (client->layer_surface,
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP);
  zwlr_layer_surface_v1_set_exclusive_edge (client->layer_surface,
                                            ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
  layer_client_commit_empty (client);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_EXCLUSIVE_EDGE);

  return EXIT_SUCCESS;
}

/* A corner anchor with an explicit anchored edge is valid. */
static int
test_valid_exclusive_edge_corner (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_anchor (client->layer_surface,
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                                    ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
  zwlr_layer_surface_v1_set_exclusive_zone (client->layer_surface, 30);
  zwlr_layer_surface_v1_set_exclusive_edge (client->layer_surface,
                                            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
  layer_client_wait_for_configure (client);
  layer_client_ack_configure (client);
  layer_client_commit_buffer (client);
  assert_no_error (client);

  return EXIT_SUCCESS;
}

/* Setting the edge to 0 again clears it, even if it was not anchored. */
static int
test_exclusive_edge_reset (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_exclusive_edge (client->layer_surface,
                                            ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
  zwlr_layer_surface_v1_set_exclusive_edge (client->layer_surface, 0);
  layer_client_wait_for_configure (client);
  assert_no_error (client);

  return EXIT_SUCCESS;
}

/* set_layer with an unknown layer is rejected. */
static int
test_invalid_layer_set (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_layer (client->layer_surface, 42);
  assert_protocol_error (client,
                         &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SHELL_V1_ERROR_INVALID_LAYER);

  return EXIT_SUCCESS;
}

/* Outputs, tracked with a registry of our own. */

typedef struct _OutputInfo
{
  struct wl_output *output;
  int32_t width;
  int32_t height;
} OutputInfo;

static GPtrArray *outputs;

static void
output_geometry (void             *data,
                 struct wl_output *wl_output,
                 int32_t           x,
                 int32_t           y,
                 int32_t           physical_width,
                 int32_t           physical_height,
                 int32_t           subpixel,
                 const char       *make,
                 const char       *model,
                 int32_t           transform)
{
}

static void
output_mode (void             *data,
             struct wl_output *wl_output,
             uint32_t          flags,
             int32_t           width,
             int32_t           height,
             int32_t           refresh)
{
  OutputInfo *info = data;

  if (flags & WL_OUTPUT_MODE_CURRENT)
    {
      info->width = width;
      info->height = height;
    }
}

static void
output_done (void             *data,
             struct wl_output *wl_output)
{
}

static void
output_scale (void             *data,
              struct wl_output *wl_output,
              int32_t           factor)
{
}

static const struct wl_output_listener output_listener = {
  output_geometry,
  output_mode,
  output_done,
  output_scale,
};

static void
registry_global (void               *data,
                 struct wl_registry *registry,
                 uint32_t            id,
                 const char         *interface,
                 uint32_t            version)
{
  OutputInfo *info;

  if (strcmp (interface, wl_output_interface.name) != 0)
    return;

  info = g_new0 (OutputInfo, 1);
  info->output = wl_registry_bind (registry, id, &wl_output_interface, 2);
  wl_output_add_listener (info->output, &output_listener, info);
  g_ptr_array_add (outputs, info);
}

static void
registry_global_remove (void               *data,
                        struct wl_registry *registry,
                        uint32_t            id)
{
}

static const struct wl_registry_listener output_registry_listener = {
  registry_global,
  registry_global_remove,
};

static void
collect_outputs (WaylandDisplay *display)
{
  struct wl_registry *registry;

  outputs = g_ptr_array_new_with_free_func (g_free);
  registry = wl_display_get_registry (display->display);
  wl_registry_add_listener (registry, &output_registry_listener, NULL);
  wl_display_roundtrip (display->display);
  wl_display_roundtrip (display->display);
}

static OutputInfo *
find_output_by_width (int32_t width)
{
  int i;

  for (i = 0; i < outputs->len; i++)
    {
      OutputInfo *info = g_ptr_array_index (outputs, i);

      if (info->width == width)
        return info;
    }

  return NULL;
}

static void
layer_client_create_stretched (LayerClient *client)
{
  layer_client_create_layer_surface (client);
  zwlr_layer_surface_v1_set_size (client->layer_surface, 0, 0);
  zwlr_layer_surface_v1_set_anchor (client->layer_surface, ANCHOR_ALL);
}

/*
 * The compositor has two virtual monitors, 640x480 and 800x600. A stretched
 * surface requested on each output is configured with that output's size.
 */
static int
test_output_explicit (WaylandDisplay *display)
{
  int i;

  collect_outputs (display);
  g_assert_cmpint (outputs->len, ==, 2);
  g_assert_nonnull (find_output_by_width (640));
  g_assert_nonnull (find_output_by_width (800));

  for (i = 0; i < outputs->len; i++)
    {
      OutputInfo *info = g_ptr_array_index (outputs, i);
      LayerClient *client = layer_client_new (display);

      client->output = info->output;
      layer_client_create_stretched (client);
      layer_client_wait_for_configure (client);
      g_assert_cmpuint (client->width, ==, info->width);
      g_assert_cmpuint (client->height, ==, info->height);
      layer_client_ack_configure (client);
      layer_client_commit_buffer (client);
      assert_no_error (client);
      layer_client_free (client);
    }

  return EXIT_SUCCESS;
}

/* Without an output, the compositor picks one of the existing ones. */
static int
test_output_default (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  collect_outputs (display);

  layer_client_create_stretched (client);
  layer_client_wait_for_configure (client);
  g_assert_nonnull (find_output_by_width (client->width));
  layer_client_ack_configure (client);
  layer_client_commit_buffer (client);
  assert_no_error (client);
  g_assert_false (client->closed);
  layer_client_free (client);

  return EXIT_SUCCESS;
}

/*
 * When the output a surface explicitly asked for is removed, the surface is
 * closed. Surfaces that left the choice to the compositor are not.
 */
static int
test_output_removed (WaylandDisplay *display)
{
  LayerClient *explicit_client = layer_client_new (display);
  LayerClient *default_client = layer_client_new (display);
  OutputInfo *removed;

  collect_outputs (display);
  removed = find_output_by_width (800);
  g_assert_nonnull (removed);

  explicit_client->output = removed->output;
  layer_client_create_stretched (explicit_client);
  layer_client_wait_for_configure (explicit_client);
  layer_client_ack_configure (explicit_client);
  layer_client_commit_buffer (explicit_client);

  layer_client_create_stretched (default_client);
  layer_client_wait_for_configure (default_client);
  layer_client_ack_configure (default_client);
  layer_client_commit_buffer (default_client);
  assert_no_error (explicit_client);
  g_assert_false (explicit_client->closed);

  /* The compositor removes the 800x600 monitor. */
  test_driver_sync_point (display->test_driver, 0, NULL);
  wait_for_sync_event (display, 0);

  g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);
  g_assert_true (explicit_client->closed);
  g_assert_false (default_client->closed);

  /* Closed surfaces can still be destroyed cleanly. */
  layer_client_free (explicit_client);
  layer_client_free (default_client);
  g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);
  g_assert_cmpint (wl_display_get_error (display->display), ==, 0);

  return EXIT_SUCCESS;
}

/* Asking for an output that was already removed closes the surface at once. */
static int
test_output_already_removed (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);
  OutputInfo *removed;

  collect_outputs (display);
  removed = find_output_by_width (800);
  g_assert_nonnull (removed);

  test_driver_sync_point (display->test_driver, 0, NULL);
  wait_for_sync_event (display, 0);

  client->output = removed->output;
  layer_client_create_stretched (client);
  layer_client_commit_empty (client);
  g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);
  g_assert_true (client->closed);
  g_assert_cmpint (wl_display_get_error (display->display), ==, 0);
  layer_client_free (client);

  return EXIT_SUCCESS;
}

/* Geometry; the compositor side checks the resulting window rectangles. */

typedef struct _SurfaceSpec
{
  uint32_t layer;
  uint32_t anchor;
  uint32_t width;
  uint32_t height;
  int32_t zone;
  int32_t margin[4]; /* top, right, bottom, left */
} SurfaceSpec;

static LayerClient *
map_surface (WaylandDisplay     *display,
             const SurfaceSpec  *spec)
{
  LayerClient *client = layer_client_new (display);

  client->layer_surface =
    zwlr_layer_shell_v1_get_layer_surface (layer_shell,
                                           client->surface,
                                           NULL,
                                           spec->layer,
                                           "mutter-test");
  zwlr_layer_surface_v1_add_listener (client->layer_surface,
                                      &layer_surface_listener,
                                      client);
  zwlr_layer_surface_v1_set_size (client->layer_surface,
                                  spec->width, spec->height);
  zwlr_layer_surface_v1_set_anchor (client->layer_surface, spec->anchor);
  zwlr_layer_surface_v1_set_exclusive_zone (client->layer_surface, spec->zone);
  zwlr_layer_surface_v1_set_margin (client->layer_surface,
                                    spec->margin[0], spec->margin[1],
                                    spec->margin[2], spec->margin[3]);

  layer_client_wait_for_configure (client);
  layer_client_ack_configure (client);
  layer_client_commit_buffer (client);
  assert_no_error (client);

  return client;
}

/* Wait for the compositor to inspect the windows. */
static void
check_in_with_compositor (WaylandDisplay *display,
                          int             sync_point)
{
  g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);
  test_driver_sync_point (display->test_driver, sync_point, NULL);
  wait_for_sync_event (display, sync_point);
}

#define T ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP
#define B ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM
#define L ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT
#define R ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT

#define TOP_LAYER ZWLR_LAYER_SHELL_V1_LAYER_TOP

static int
test_geometry_anchors (WaylandDisplay *display)
{
  const SurfaceSpec specs[] = {
    { TOP_LAYER, T | L, 100, 50, 0, { 10, 0, 0, 20 } },
    { TOP_LAYER, B | R, 110, 60, 0, { 0, 7, 5, 0 } },
    { TOP_LAYER, 0, 120, 70, 0, { 0, 0, 0, 0 } },
    { TOP_LAYER, T, 130, 40, 0, { 3, 0, 0, 0 } },
  };
  int i;

  for (i = 0; i < G_N_ELEMENTS (specs); i++)
    map_surface (display, &specs[i]);

  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

static int
test_geometry_stretch (WaylandDisplay *display)
{
  const SurfaceSpec spec =
    { TOP_LAYER, T | B | L | R, 0, 0, 0, { 5, 10, 15, 20 } };

  map_surface (display, &spec);
  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

static int
test_geometry_exclusive_top (WaylandDisplay *display)
{
  const SurfaceSpec panel = { TOP_LAYER, T | L | R, 0, 30, 30, { 0, 0, 0, 0 } };
  const SurfaceSpec other = { TOP_LAYER, T | B | L | R, 0, 0, 0, { 0, 0, 0, 0 } };

  map_surface (display, &panel);
  map_surface (display, &other);
  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

static int
test_geometry_exclusive_right (WaylandDisplay *display)
{
  const SurfaceSpec panel = { TOP_LAYER, T | B | R, 40, 0, 40, { 0, 0, 0, 0 } };

  map_surface (display, &panel);
  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

static int
test_geometry_exclusive_multiple (WaylandDisplay *display)
{
  const SurfaceSpec specs[] = {
    { TOP_LAYER, T | L | R, 0, 30, 30, { 0, 0, 0, 0 } },
    { TOP_LAYER, B | L | R, 0, 20, 20, { 0, 0, 0, 0 } },
    { TOP_LAYER, T | B | L, 40, 0, 40, { 0, 0, 0, 0 } },
    { TOP_LAYER, T | B | L | R, 0, 0, 0, { 0, 0, 0, 0 } },
  };
  int i;

  for (i = 0; i < G_N_ELEMENTS (specs); i++)
    map_surface (display, &specs[i]);

  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

static int
test_geometry_zone_minus_one (WaylandDisplay *display)
{
  const SurfaceSpec specs[] = {
    { TOP_LAYER, T | L | R, 0, 30, 30, { 0, 0, 0, 0 } },
    { TOP_LAYER, T | B | L | R, 0, 0, -1, { 0, 0, 0, 0 } },
    { TOP_LAYER, T | B | L | R, 0, 0, 0, { 0, 0, 0, 0 } },
  };
  int i;

  for (i = 0; i < G_N_ELEMENTS (specs); i++)
    map_surface (display, &specs[i]);

  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

static int
test_geometry_exclusive_margin (WaylandDisplay *display)
{
  const SurfaceSpec panel = { TOP_LAYER, T | L | R, 0, 30, 30, { 10, 0, 0, 0 } };
  const SurfaceSpec other = { TOP_LAYER, T | B | L | R, 0, 0, 0, { 0, 0, 0, 0 } };

  map_surface (display, &panel);
  map_surface (display, &other);
  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

static void
apply_latest_configure (LayerClient *client)
{
  layer_client_ack_configure (client);
  layer_client_commit_buffer (client);
  assert_no_error (client);
}

/* Exclusive zones are honored whatever layer their surface is in. */
static int
test_geometry_exclusive_any_layer (WaylandDisplay *display)
{
  const SurfaceSpec panel =
    { ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, T | L | R, 0, 30, 30, { 0, 0, 0, 0 } };
  const SurfaceSpec other =
    { ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, T | B | L | R, 0, 0, 0, { 0, 0, 0, 0 } };

  LayerClient *other_client = map_surface (display, &other);

  map_surface (display, &panel);
  g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);
  g_assert_cmpuint (other_client->height, ==, 450);
  apply_latest_configure (other_client);
  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

static LayerClient *
map_with_interactivity (WaylandDisplay *display,
                        uint32_t        layer,
                        uint32_t        size,
                        uint32_t        interactivity)
{
  const SurfaceSpec spec = { layer, 0, size, size, 0, { 0, 0, 0, 0 } };
  LayerClient *client = map_surface (display, &spec);

  zwlr_layer_surface_v1_set_keyboard_interactivity (client->layer_surface,
                                                    interactivity);
  wl_surface_commit (client->surface);
  assert_no_error (client);

  return client;
}

typedef struct _PopupClient
{
  struct wl_surface *surface;
  struct xdg_surface *xdg_surface;
  struct xdg_popup *xdg_popup;
  struct wl_buffer *buffer;
  struct wp_viewport *viewport;
  gboolean done;
  gboolean configured;
} PopupClient;

static void
popup_xdg_surface_configure (void               *data,
                             struct xdg_surface *xdg_surface,
                             uint32_t            serial)
{
  PopupClient *popup = data;

  xdg_surface_ack_configure (xdg_surface, serial);
  popup->configured = TRUE;
}

static const struct xdg_surface_listener popup_xdg_surface_listener = {
  popup_xdg_surface_configure,
};

static void
popup_configure (void             *data,
                 struct xdg_popup *xdg_popup,
                 int32_t           x,
                 int32_t           y,
                 int32_t           width,
                 int32_t           height)
{
}

static void
popup_done (void             *data,
            struct xdg_popup *xdg_popup)
{
  PopupClient *popup = data;

  popup->done = TRUE;
}

static void
popup_repositioned (void             *data,
                    struct xdg_popup *xdg_popup,
                    uint32_t          token)
{
}

static const struct xdg_popup_listener popup_listener = {
  popup_configure,
  popup_done,
  popup_repositioned,
};

/* Creates an xdg_popup without a parent, 20x20 at 10,10 of its parent. */
static PopupClient *
popup_client_new (WaylandDisplay *display)
{
  PopupClient *popup = g_new0 (PopupClient, 1);
  struct xdg_positioner *positioner;

  popup->surface = wl_compositor_create_surface (display->compositor);
  popup->viewport = wp_viewporter_get_viewport (display->viewporter,
                                                popup->surface);
  popup->buffer =
    wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer (
      display->single_pixel_mgr, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff);
  popup->xdg_surface = xdg_wm_base_get_xdg_surface (display->xdg_wm_base,
                                                    popup->surface);
  xdg_surface_add_listener (popup->xdg_surface,
                            &popup_xdg_surface_listener, popup);

  positioner = xdg_wm_base_create_positioner (display->xdg_wm_base);
  xdg_positioner_set_size (positioner, 20, 20);
  xdg_positioner_set_anchor_rect (positioner, 10, 10, 20, 20);
  xdg_positioner_set_anchor (positioner, XDG_POSITIONER_ANCHOR_TOP_LEFT);
  xdg_positioner_set_gravity (positioner, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
  popup->xdg_popup = xdg_surface_get_popup (popup->xdg_surface, NULL,
                                            positioner);
  xdg_popup_add_listener (popup->xdg_popup, &popup_listener, popup);
  xdg_positioner_destroy (positioner);

  return popup;
}

static void
popup_client_map (WaylandDisplay *display,
                  PopupClient    *popup)
{
  wl_surface_commit (popup->surface);
  while (!popup->configured)
    g_assert_cmpint (wl_display_dispatch (display->display), !=, -1);

  wp_viewport_set_destination (popup->viewport, 20, 20);
  wl_surface_attach (popup->surface, popup->buffer, 0, 0);
  wl_surface_damage_buffer (popup->surface, 0, 0, 1, 1);
  wl_surface_commit (popup->surface);
}

static int
test_popup_valid (WaylandDisplay *display)
{
  const SurfaceSpec spec = { TOP_LAYER, T | L, 100, 100, 0, { 0, 0, 0, 0 } };
  LayerClient *client = map_surface (display, &spec);
  PopupClient *popup = popup_client_new (display);

  zwlr_layer_surface_v1_get_popup (client->layer_surface, popup->xdg_popup);
  popup_client_map (display, popup);
  assert_no_error (client);
  check_in_with_compositor (display, 0);
  g_assert_false (popup->done);

  return EXIT_SUCCESS;
}

/* The popup goes away, without an error, when its parent is unmapped. */
static int
test_popup_parent_unmapped (WaylandDisplay *display)
{
  const SurfaceSpec spec = { TOP_LAYER, T | L, 100, 100, 0, { 0, 0, 0, 0 } };
  LayerClient *client = map_surface (display, &spec);
  PopupClient *popup = popup_client_new (display);

  zwlr_layer_surface_v1_get_popup (client->layer_surface, popup->xdg_popup);
  popup_client_map (display, popup);
  check_in_with_compositor (display, 0);

  layer_client_unmap (client);
  g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);
  assert_no_error (client);
  g_assert_true (popup->done);
  check_in_with_compositor (display, 1);

  return EXIT_SUCCESS;
}

/* A popup that already has a parent can't be given another one. */
static int
test_popup_already_parented (WaylandDisplay *display)
{
  const SurfaceSpec spec = { TOP_LAYER, T | L, 100, 100, 0, { 0, 0, 0, 0 } };
  LayerClient *client = map_surface (display, &spec);
  PopupClient *popup = popup_client_new (display);

  zwlr_layer_surface_v1_get_popup (client->layer_surface, popup->xdg_popup);
  zwlr_layer_surface_v1_get_popup (client->layer_surface, popup->xdg_popup);
  assert_protocol_error (client, &zwlr_layer_surface_v1_interface,
                         ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE);

  return EXIT_SUCCESS;
}

/*
 * Quickshell grabs right after creating the popup, before handing it to the
 * layer surface. There's no real input serial here, so the grab itself may be
 * refused with popup_done, but it must not be a protocol error.
 */
static int
test_popup_grab_before_parent (WaylandDisplay *display)
{
  const SurfaceSpec spec = { TOP_LAYER, T | L, 100, 100, 0, { 0, 0, 0, 0 } };
  LayerClient *client = map_surface (display, &spec);
  PopupClient *popup = popup_client_new (display);

  xdg_popup_grab (popup->xdg_popup, display->wl_seat, 0);
  zwlr_layer_surface_v1_get_popup (client->layer_surface, popup->xdg_popup);
  popup_client_map (display, popup);
  assert_no_error (client);

  return EXIT_SUCCESS;
}

/* Grabbing a mapped popup is still an error. */
static int
test_popup_grab_mapped (WaylandDisplay *display)
{
  const SurfaceSpec spec = { TOP_LAYER, T | L, 100, 100, 0, { 0, 0, 0, 0 } };
  LayerClient *client = map_surface (display, &spec);
  PopupClient *popup = popup_client_new (display);

  zwlr_layer_surface_v1_get_popup (client->layer_surface, popup->xdg_popup);
  popup_client_map (display, popup);
  assert_no_error (client);

  xdg_popup_grab (popup->xdg_popup, display->wl_seat, 0);
  assert_protocol_error (client, &xdg_popup_interface,
                         XDG_POPUP_ERROR_INVALID_GRAB);

  return EXIT_SUCCESS;
}

/* The global isn't advertised to this client (policy off or restricted). */
static int
test_global_hidden (WaylandDisplay *display)
{
  g_assert_null (layer_shell);

  return EXIT_SUCCESS;
}

#define KB(x) ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_##x
#define LAYER(x) ZWLR_LAYER_SHELL_V1_LAYER_##x

static int
test_focus_none (WaylandDisplay *display)
{
  map_with_interactivity (display, LAYER (TOP), 30, KB (NONE));
  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

static int
test_focus_on_demand (WaylandDisplay *display)
{
  map_with_interactivity (display, LAYER (TOP), 30, KB (ON_DEMAND));
  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

static int
test_focus_exclusive (WaylandDisplay *display)
{
  LayerClient *client =
    map_with_interactivity (display, LAYER (TOP), 30, KB (EXCLUSIVE));

  check_in_with_compositor (display, 0);
  layer_client_unmap (client);
  check_in_with_compositor (display, 1);

  return EXIT_SUCCESS;
}

static int
test_focus_exclusive_bottom (WaylandDisplay *display)
{
  map_with_interactivity (display, LAYER (BOTTOM), 30, KB (EXCLUSIVE));
  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

static int
test_focus_exclusive_priority (WaylandDisplay *display)
{
  map_with_interactivity (display, LAYER (TOP), 30, KB (EXCLUSIVE));
  map_with_interactivity (display, LAYER (OVERLAY), 40, KB (EXCLUSIVE));
  map_with_interactivity (display, LAYER (TOP), 50, KB (EXCLUSIVE));
  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

/* Changing the interactivity of a mapped surface takes effect on commit. */
static int
test_focus_change (WaylandDisplay *display)
{
  LayerClient *client =
    map_with_interactivity (display, LAYER (TOP), 30, KB (NONE));

  check_in_with_compositor (display, 0);
  zwlr_layer_surface_v1_set_keyboard_interactivity (client->layer_surface,
                                                    KB (EXCLUSIVE));
  wl_surface_commit (client->surface);
  check_in_with_compositor (display, 1);
  zwlr_layer_surface_v1_set_keyboard_interactivity (client->layer_surface,
                                                    KB (NONE));
  wl_surface_commit (client->surface);
  check_in_with_compositor (display, 2);

  return EXIT_SUCCESS;
}

/* Each layer gets a surface of its own size, so the windows can be told apart. */
static int
test_stacking_layers (WaylandDisplay *display)
{
  const SurfaceSpec specs[] = {
    { ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, 0, 10, 10, 0, { 0, 0, 0, 0 } },
    { ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, 0, 20, 20, 0, { 0, 0, 0, 0 } },
    { ZWLR_LAYER_SHELL_V1_LAYER_TOP, 0, 30, 30, 0, { 0, 0, 0, 0 } },
    { ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, 0, 40, 40, 0, { 0, 0, 0, 0 } },
  };
  int i;

  for (i = 0; i < G_N_ELEMENTS (specs); i++)
    map_surface (display, &specs[i]);

  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

/* Changing the layer of a mapped surface restacks it on commit. */
static int
test_stacking_set_layer (WaylandDisplay *display)
{
  const SurfaceSpec spec =
    { ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, 0, 20, 20, 0, { 0, 0, 0, 0 } };
  LayerClient *client = map_surface (display, &spec);

  check_in_with_compositor (display, 0);

  zwlr_layer_surface_v1_set_layer (client->layer_surface,
                                   ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY);
  wl_surface_commit (client->surface);
  assert_no_error (client);
  check_in_with_compositor (display, 1);

  return EXIT_SUCCESS;
}

/*
 * A fullscreen window covers the top layer, but not the overlay layer. The
 * compositor side fullscreens the toplevel.
 */
static int
test_stacking_fullscreen (WaylandDisplay *display)
{
  const SurfaceSpec overlay =
    { ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, 0, 40, 40, 0, { 0, 0, 0, 0 } };
  const SurfaceSpec top =
    { ZWLR_LAYER_SHELL_V1_LAYER_TOP, 0, 30, 30, 0, { 0, 0, 0, 0 } };
  g_autoptr (WaylandSurface) toplevel = NULL;
  LayerClient *top_client;

  toplevel = wayland_surface_new (display, "fullscreen", 100, 100, 0xff00ff00);
  wl_surface_commit (toplevel->wl_surface);
  g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);

  map_surface (display, &overlay);
  top_client = map_surface (display, &top);
  map_with_interactivity (display, LAYER (TOP), 50, KB (EXCLUSIVE));
  check_in_with_compositor (display, 0);

  /* Committing again must not raise a covered surface. */
  wl_surface_commit (top_client->surface);
  assert_no_error (top_client);
  check_in_with_compositor (display, 1);

  return EXIT_SUCCESS;
}

/*
 * A surface mapped before a panel is reconfigured when the panel appears,
 * and again when the panel goes away (@destroy: by destroying it, otherwise
 * by unmapping it).
 */
static int
reconfigure_around_panel (WaylandDisplay *display,
                          gboolean        destroy)
{
  const SurfaceSpec panel = { TOP_LAYER, T | L | R, 0, 30, 30, { 0, 0, 0, 0 } };
  const SurfaceSpec other = { TOP_LAYER, T | B | L | R, 0, 0, 0, { 0, 0, 0, 0 } };
  LayerClient *other_client;
  LayerClient *panel_client;
  int n_configures;

  other_client = map_surface (display, &other);
  g_assert_cmpuint (other_client->width, ==, 640);
  g_assert_cmpuint (other_client->height, ==, 480);
  n_configures = other_client->n_configures;

  panel_client = map_surface (display, &panel);
  g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);
  g_assert_cmpint (other_client->n_configures, >, n_configures);
  g_assert_cmpuint (other_client->width, ==, 640);
  g_assert_cmpuint (other_client->height, ==, 450);
  apply_latest_configure (other_client);

  check_in_with_compositor (display, 0);

  n_configures = other_client->n_configures;
  if (destroy)
    g_clear_pointer (&panel_client->layer_surface, zwlr_layer_surface_v1_destroy);
  else
    layer_client_unmap (panel_client);
  g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);
  g_assert_cmpint (other_client->n_configures, >, n_configures);
  g_assert_cmpuint (other_client->width, ==, 640);
  g_assert_cmpuint (other_client->height, ==, 480);
  apply_latest_configure (other_client);

  check_in_with_compositor (display, 1);

  return EXIT_SUCCESS;
}

static int
test_geometry_unmap_releases_zone (WaylandDisplay *display)
{
  return reconfigure_around_panel (display, FALSE);
}

static int
test_geometry_destroy_releases_zone (WaylandDisplay *display)
{
  return reconfigure_around_panel (display, TRUE);
}

/* Destroying the wl_surface before its layer surface leaves the latter
 * inert; the compositor must drop the window and release its zone. */
static int
test_hardening_surface_destroyed_first (WaylandDisplay *display)
{
  const SurfaceSpec panel = { TOP_LAYER, T | L | R, 0, 30, 30, { 0, 0, 0, 0 } };
  LayerClient *client = map_surface (display, &panel);

  check_in_with_compositor (display, 0);

  g_clear_pointer (&client->viewport, wp_viewport_destroy);
  g_clear_pointer (&client->surface, wl_surface_destroy);
  check_in_with_compositor (display, 1);

  /* Requests on the inert layer surface must be accepted. */
  zwlr_layer_surface_v1_set_size (client->layer_surface, 10, 10);
  zwlr_layer_surface_v1_set_exclusive_zone (client->layer_surface, 5);
  zwlr_layer_surface_v1_set_keyboard_interactivity (
    client->layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
  g_clear_pointer (&client->layer_surface, zwlr_layer_surface_v1_destroy);
  g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);
  g_assert_cmpint (wl_display_get_error (display->display), ==, 0);

  return EXIT_SUCCESS;
}

/* The client vanishes while holding a zone and exclusive keyboard focus. */
static int
test_hardening_abrupt_exit (WaylandDisplay *display)
{
  const SurfaceSpec panel = { TOP_LAYER, T | L | R, 0, 30, 30, { 0, 0, 0, 0 } };
  LayerClient *client = map_surface (display, &panel);

  zwlr_layer_surface_v1_set_keyboard_interactivity (
    client->layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
  layer_client_commit_buffer (client);
  check_in_with_compositor (display, 0);

  /* No destroy requests: the connection just goes away. */
  exit (EXIT_SUCCESS);
}

/* Create, map, reconfigure and destroy many surfaces in varying orders. */
static int
test_hardening_stress (WaylandDisplay *display)
{
  int i;

  for (i = 0; i < 60; i++)
    {
      SurfaceSpec spec = {
        i % 4, /* all four layers */
        (i % 3 == 0) ? (T | L | R) : (i % 3 == 1) ? (T | B | L | R) : B,
        (i % 3 == 1) ? 0 : 50 + i,
        20 + i,
        (i % 5) - 1,
        { i % 7, 0, 0, i % 11 },
      };
      LayerClient *client = map_surface (display, &spec);

      if (i % 2)
        {
          layer_client_unmap (client);
          if (i % 4 == 1)
            {
              /* Remap through a fresh configure cycle. */
              layer_client_commit_empty (client);
              layer_client_wait_for_configure (client);
              layer_client_ack_configure (client);
              layer_client_commit_buffer (client);
            }
        }

      switch (i % 3)
        {
        case 0:
          layer_client_free (client);
          break;
        case 1:
          g_clear_pointer (&client->surface, wl_surface_destroy);
          g_clear_pointer (&client->layer_surface,
                           zwlr_layer_surface_v1_destroy);
          g_clear_pointer (&client->viewport, wp_viewport_destroy);
          g_clear_pointer (&client->buffer, wl_buffer_destroy);
          g_free (client);
          break;
        default:
          g_clear_pointer (&client->layer_surface,
                           zwlr_layer_surface_v1_destroy);
          layer_client_free (client);
          break;
        }

      if (i % 10 == 9)
        {
          g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);
          g_assert_cmpint (wl_display_get_error (display->display), ==, 0);
        }
    }

  g_assert_cmpint (wl_display_roundtrip (display->display), !=, -1);
  check_in_with_compositor (display, 0);

  return EXIT_SUCCESS;
}

#undef T
#undef B
#undef L
#undef R

static const struct
{
  const char *name;
  int (* func) (WaylandDisplay *display);
} test_cases[] = {
  { "valid-lifecycle", test_valid_lifecycle },
  { "unmap-remap", test_unmap_remap },
  { "remap-without-configure", test_remap_without_configure },
  { "buffer-before-configure", test_buffer_before_configure },
  { "buffer-before-ack", test_buffer_before_ack },
  { "unknown-ack-serial", test_unknown_ack_serial },
  { "duplicate-ack-serial", test_duplicate_ack_serial },
  { "already-constructed-buffer", test_already_constructed_buffer },
  { "already-constructed-attached", test_already_constructed_attached },
  { "already-constructed-empty-commit", test_already_constructed_empty_commit },
  { "role-conflict", test_role_conflict },
  { "decoration-after-empty-commit", test_decoration_after_empty_commit },
  { "decoration-buffer-attached", test_decoration_buffer_attached },
  { "surface-reuse", test_surface_reuse },
  { "gamma-before-outputs", test_gamma_before_outputs },
  { "surface-reuse-mapped", test_surface_reuse_mapped },
  { "invalid-layer", test_invalid_layer },
  { "geometry-anchors", test_geometry_anchors },
  { "geometry-stretch", test_geometry_stretch },
  { "geometry-exclusive-top", test_geometry_exclusive_top },
  { "global-hidden", test_global_hidden },
  { "popup-valid", test_popup_valid },
  { "popup-parent-unmapped", test_popup_parent_unmapped },
  { "popup-already-parented", test_popup_already_parented },
  { "popup-grab-before-parent", test_popup_grab_before_parent },
  { "popup-grab-mapped", test_popup_grab_mapped },
  { "focus-none", test_focus_none },
  { "focus-on-demand", test_focus_on_demand },
  { "focus-exclusive", test_focus_exclusive },
  { "focus-exclusive-bottom", test_focus_exclusive_bottom },
  { "focus-exclusive-priority", test_focus_exclusive_priority },
  { "focus-change", test_focus_change },
  { "stacking-layers", test_stacking_layers },
  { "stacking-set-layer", test_stacking_set_layer },
  { "stacking-fullscreen", test_stacking_fullscreen },
  { "geometry-exclusive-right", test_geometry_exclusive_right },
  { "geometry-exclusive-multiple", test_geometry_exclusive_multiple },
  { "geometry-zone-minus-one", test_geometry_zone_minus_one },
  { "geometry-exclusive-margin", test_geometry_exclusive_margin },
  { "geometry-exclusive-any-layer", test_geometry_exclusive_any_layer },
  { "geometry-unmap-releases-zone", test_geometry_unmap_releases_zone },
  { "geometry-destroy-releases-zone", test_geometry_destroy_releases_zone },
  { "hardening-surface-destroyed-first", test_hardening_surface_destroyed_first },
  { "hardening-abrupt-exit", test_hardening_abrupt_exit },
  { "hardening-stress", test_hardening_stress },
  { "output-explicit", test_output_explicit },
  { "output-default", test_output_default },
  { "output-removed", test_output_removed },
  { "output-already-removed", test_output_already_removed },
  { "invalid-size-width", test_invalid_size_width },
  { "invalid-size-height", test_invalid_size_height },
  { "invalid-size-default", test_invalid_size_default },
  { "invalid-size-after-map", test_invalid_size_after_map },
  { "valid-stretch", test_valid_stretch },
  { "valid-width-stretch", test_valid_width_stretch },
  { "invalid-anchor", test_invalid_anchor },
  { "invalid-keyboard-interactivity", test_invalid_keyboard_interactivity },
  { "valid-keyboard-interactivity", test_valid_keyboard_interactivity },
  { "invalid-exclusive-edge-multiple", test_invalid_exclusive_edge_multiple },
  { "invalid-exclusive-edge-bits", test_invalid_exclusive_edge_bits },
  { "invalid-exclusive-edge-not-anchored", test_invalid_exclusive_edge_not_anchored },
  { "valid-exclusive-edge-corner", test_valid_exclusive_edge_corner },
  { "exclusive-edge-reset", test_exclusive_edge_reset },
  { "invalid-layer-set", test_invalid_layer_set },
};

static void
handle_layer_shell_global (void               *user_data,
                           struct wl_registry *registry,
                           uint32_t            id,
                           const char         *interface,
                           uint32_t            version)
{
  if (strcmp (interface, zwlr_layer_shell_v1_interface.name) == 0)
    {
      layer_shell = wl_registry_bind (registry, id,
                                      &zwlr_layer_shell_v1_interface,
                                      MIN (5, version));
    }
}

static void
handle_layer_shell_global_remove (void               *user_data,
                                  struct wl_registry *registry,
                                  uint32_t            id)
{
}

static const struct wl_registry_listener layer_shell_registry_listener = {
  handle_layer_shell_global,
  handle_layer_shell_global_remove,
};

static void
bind_layer_shell (WaylandDisplay *display)
{
  struct wl_registry *registry;

  registry = wl_display_get_registry (display->display);
  wl_registry_add_listener (registry, &layer_shell_registry_listener, NULL);
  wl_display_roundtrip (display->display);
  wl_registry_destroy (registry);
}

int
main (int    argc,
      char **argv)
{
  g_autoptr (WaylandDisplay) display = NULL;
  int i;

  if (argc != 2)
    return EXIT_FAILURE;

  display = wayland_display_new (WAYLAND_DISPLAY_CAPABILITY_TEST_DRIVER);
  bind_layer_shell (display);

  for (i = 0; i < G_N_ELEMENTS (test_cases); i++)
    {
      if (g_strcmp0 (test_cases[i].name, argv[1]) == 0)
        return test_cases[i].func (display);
    }

  return EXIT_FAILURE;
}
