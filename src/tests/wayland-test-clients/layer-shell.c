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

typedef struct _LayerClient
{
  WaylandDisplay *display;
  struct wl_surface *surface;
  struct zwlr_layer_surface_v1 *layer_surface;
  struct wl_buffer *buffer;
  uint32_t last_serial;
  int n_configures;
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
  client->n_configures++;
}

static void
layer_surface_closed (void                         *data,
                      struct zwlr_layer_surface_v1 *layer_surface)
{
}

static const struct zwlr_layer_surface_v1_listener layer_surface_listener = {
  layer_surface_configure,
  layer_surface_closed,
};

static LayerClient *
layer_client_new (WaylandDisplay *display)
{
  LayerClient *client = g_new0 (LayerClient, 1);

  g_assert_nonnull (display->layer_shell);

  client->display = display;
  client->surface = wl_compositor_create_surface (display->compositor);
  client->buffer =
    wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer (
      display->single_pixel_mgr, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff);

  return client;
}

static void
layer_client_create_layer_surface (LayerClient *client)
{
  client->layer_surface =
    zwlr_layer_shell_v1_get_layer_surface (client->display->layer_shell,
                                           client->surface,
                                           NULL,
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
  g_clear_pointer (&client->buffer, wl_buffer_destroy);
  g_clear_pointer (&client->surface, wl_surface_destroy);
  g_free (client);
}

static void
layer_client_commit_buffer (LayerClient *client)
{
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

static int
test_invalid_layer (WaylandDisplay *display)
{
  LayerClient *client = layer_client_new (display);

  zwlr_layer_shell_v1_get_layer_surface (display->layer_shell,
                                         client->surface,
                                         NULL,
                                         42,
                                         "mutter-test");
  assert_protocol_error (client,
                         &zwlr_layer_shell_v1_interface,
                         ZWLR_LAYER_SHELL_V1_ERROR_INVALID_LAYER);

  return EXIT_SUCCESS;
}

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
  { "invalid-layer", test_invalid_layer },
};

int
main (int    argc,
      char **argv)
{
  g_autoptr (WaylandDisplay) display = NULL;
  int i;

  if (argc != 2)
    return EXIT_FAILURE;

  display = wayland_display_new (WAYLAND_DISPLAY_CAPABILITY_NONE);

  for (i = 0; i < G_N_ELEMENTS (test_cases); i++)
    {
      if (g_strcmp0 (test_cases[i].name, argv[1]) == 0)
        return test_cases[i].func (display);
    }

  return EXIT_FAILURE;
}
