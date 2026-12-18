/*
 * Test client for wlr-output-power-management-unstable-v1.
 *
 * Usage: output-power-client query|on|off [output-index|all]
 *
 * Binds every wl_output, creates a power control for each selected one,
 * optionally sets the mode, then prints "output N mode on|off" (or
 * "output N failed") after a roundtrip and exits, destroying the controls
 * (like a one-shot `dms dpms off`).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>
#include "wlr-output-power-management-unstable-v1-client-protocol.h"

#define MAX_OUT 8

static struct wl_registry *registry;
static struct zwlr_output_power_manager_v1 *manager;
static struct wl_output *outputs[MAX_OUT];
static struct zwlr_output_power_v1 *controls[MAX_OUT];
static int n_outputs;
static int mode[MAX_OUT], failed[MAX_OUT];

static void
global (void *d, struct wl_registry *r, uint32_t name, const char *iface,
        uint32_t version)
{
  if (!strcmp (iface, "wl_output") && n_outputs < MAX_OUT)
    outputs[n_outputs++] = wl_registry_bind (r, name, &wl_output_interface, 1);
  else if (!strcmp (iface, zwlr_output_power_manager_v1_interface.name))
    manager = wl_registry_bind (r, name,
                                &zwlr_output_power_manager_v1_interface, 1);
}

static void global_remove (void *d, struct wl_registry *r, uint32_t n) { }

static const struct wl_registry_listener reg_l = { global, global_remove };

static void
on_mode (void *d, struct zwlr_output_power_v1 *c, uint32_t m)
{
  mode[(long) d] = m == ZWLR_OUTPUT_POWER_V1_MODE_ON ? 1 : 0;
}

static void
on_failed (void *d, struct zwlr_output_power_v1 *c)
{
  failed[(long) d] = 1;
}

static const struct zwlr_output_power_v1_listener ctl_l = { on_mode, on_failed };

int
main (int argc, char **argv)
{
  struct wl_display *display = wl_display_connect (NULL);
  const char *cmd = argc > 1 ? argv[1] : "query";
  const char *which = argc > 2 ? argv[2] : "all";
  long i;

  if (!display)
    {
      fprintf (stderr, "cannot connect\n");
      return 1;
    }
  registry = wl_display_get_registry (display);
  wl_registry_add_listener (registry, &reg_l, NULL);
  wl_display_roundtrip (display);
  if (!manager)
    {
      puts ("no zwlr_output_power_manager_v1");
      return 2;
    }

  for (i = 0; i < n_outputs; i++)
    {
      controls[i] = zwlr_output_power_manager_v1_get_output_power (manager, outputs[i]);
      zwlr_output_power_v1_add_listener (controls[i], &ctl_l, (void *) i);
    }
  wl_display_roundtrip (display);

  for (i = 0; i < n_outputs; i++)
    {
      if (strcmp (which, "all") && atol (which) != i)
        continue;
      if (!strcmp (cmd, "on"))
        zwlr_output_power_v1_set_mode (controls[i], ZWLR_OUTPUT_POWER_V1_MODE_ON);
      else if (!strcmp (cmd, "off"))
        zwlr_output_power_v1_set_mode (controls[i], ZWLR_OUTPUT_POWER_V1_MODE_OFF);
    }
  wl_display_roundtrip (display);
  wl_display_roundtrip (display);

  for (i = 0; i < n_outputs; i++)
    {
      if (failed[i])
        printf ("output %ld failed\n", i);
      else
        printf ("output %ld mode %s\n", i, mode[i] ? "on" : "off");
      zwlr_output_power_v1_destroy (controls[i]);
    }
  wl_display_roundtrip (display);
  return 0;
}
