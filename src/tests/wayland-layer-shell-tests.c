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
#include "tests/meta-wayland-test-runner.h"
#include "tests/meta-test-utils.h"
#include "tests/meta-wayland-test-utils.h"

/*
 * The test context uses the test shell plugin, which doesn't implement
 * layer-shell. The protocol is implemented by the default plugin, so load it
 * and instantiate only the layer-shell part of it on top of the test shell.
 */
typedef struct _MetaLayerShell MetaLayerShell;
typedef MetaLayerShell * (* LayerShellNewFunc) (MetaPlugin *plugin);
typedef void (* LayerShellFreeFunc) (MetaLayerShell *shell);

static MetaLayerShell *layer_shell;
static LayerShellFreeFunc layer_shell_free;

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

  g_assert_nonnull (plugin_path);
  module = g_module_open (plugin_path, G_MODULE_BIND_LAZY);
  g_assert_nonnull (module);
  g_module_make_resident (module);

  g_assert_true (g_module_symbol (module, "meta_layer_shell_new",
                                  (gpointer *) &layer_shell_new));
  g_assert_true (g_module_symbol (module, "meta_layer_shell_free",
                                  (gpointer *) &layer_shell_free));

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
}

static void
run_client_ok (const char *test_case)
{
  MetaWaylandTestClient *wayland_test_client;

  wayland_test_client =
    meta_wayland_test_client_new_with_args (test_context,
                                            "layer-shell",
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
                                            "layer-shell",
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
                                            "layer-shell",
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
                                            "layer-shell",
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
                   layer_shell_invalid_layer_set);  g_test_add_func ("/wayland/layer-shell/output-explicit",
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
