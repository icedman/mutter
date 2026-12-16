/*
 * Test client for ext-session-lock-v1 (agents/SESSION-LOCK.md §7 step 7).
 *
 *   session-lock-client [-t SECONDS] [-s] [-u] [-E] [-D] [-S] [-N]
 *
 * Locks the session and prints every event as one line:
 *   locked / finished / surface OUTPUT WxH / error CODE
 * -t SECONDS  stay locked this long (default 3), then exit
 * -s          create a (red) lock surface on every output
 * -u          unlock_and_destroy at the end (default: just exit, which
 *             must leave the session locked)
 * -E          unlock_and_destroy right after lock (before locked): protocol error
 * -D          create two surfaces for the first output: protocol error
 * -S          destroy the lock object after `locked` without unlocking: error
 * -N          bind a second manager and lock again after `locked`
 *             (must get `finished`; checked via the second lock object)
 * Built by agents/test-session-lock.sh against the generated protocol sources.
 */
#define _GNU_SOURCE
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-session-lock-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

struct output
{
  struct wl_output *wl;
  struct wl_list link;
  char *name;
  int w, h;
  struct wl_surface *surface;
  struct ext_session_lock_surface_v1 *ls;
  struct wl_surface *surface2;
  struct ext_session_lock_surface_v1 *ls2;
};

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct ext_session_lock_manager_v1 *manager;
static struct wl_list outputs;
static struct ext_session_lock_v1 *lock, *lock2;
static int opt_surfaces, opt_unlock, opt_early, opt_dup, opt_destroy, opt_second;
static int is_locked, is_finished, sent_surfaces;

static void
draw (struct wl_surface *s, int w, int h)
{
  int stride = w * 4, size = stride * h;
  int fd = memfd_create ("lock-buf", 0);
  uint32_t *p;
  struct wl_shm_pool *pool;
  struct wl_buffer *buf;

  if (fd < 0 || ftruncate (fd, size) < 0)
    exit (2);
  p = mmap (NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  for (int i = 0; i < w * h; i++)
    p[i] = 0xffcc0000;
  pool = wl_shm_create_pool (shm, fd, size);
  buf = wl_shm_pool_create_buffer (pool, 0, w, h, stride, WL_SHM_FORMAT_XRGB8888);
  wl_shm_pool_destroy (pool);
  close (fd);
  wl_surface_attach (s, buf, 0, 0);
  wl_surface_damage_buffer (s, 0, 0, w, h);
  wl_surface_commit (s);
}

static void
surface_configure (void *data, struct ext_session_lock_surface_v1 *ls,
                   uint32_t serial, uint32_t w, uint32_t h)
{
  struct output *o = data;
  struct wl_surface *s = ls == o->ls ? o->surface : o->surface2;

  printf ("configure %s %ux%u\n", o->name ? o->name : "?", w, h);
  fflush (stdout);
  ext_session_lock_surface_v1_ack_configure (ls, serial);
  draw (s, w, h);
}

static const struct ext_session_lock_surface_v1_listener surface_listener = {
  surface_configure,
};

static void
lock_locked (void *data, struct ext_session_lock_v1 *l)
{
  if (l == lock2)
    {
      printf ("second-locked\n");
      fflush (stdout);
      return;
    }
  is_locked = 1;
  printf ("locked\n");
  fflush (stdout);
}

static void
lock_finished (void *data, struct ext_session_lock_v1 *l)
{
  if (l == lock2)
    printf ("second-finished\n");
  else
    {
      is_finished = 1;
      printf ("finished\n");
    }
  fflush (stdout);
}

static const struct ext_session_lock_v1_listener lock_listener = {
  lock_locked, lock_finished,
};

static void
output_geometry (void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw,
                 int32_t ph, int32_t sp, const char *mk, const char *md, int32_t t)
{
}
static void output_mode (void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) {}
static void output_done (void *d, struct wl_output *o) {}
static void output_scale (void *d, struct wl_output *o, int32_t s) {}
static void
output_name (void *data, struct wl_output *o, const char *name)
{
  struct output *out = data;
  free (out->name);
  out->name = strdup (name);
}
static void output_description (void *d, struct wl_output *o, const char *s) {}

static const struct wl_output_listener output_listener = {
  output_geometry, output_mode, output_done, output_scale, output_name,
  output_description,
};

static void
registry_global (void *data, struct wl_registry *reg, uint32_t name,
                 const char *iface, uint32_t version)
{
  if (!strcmp (iface, "wl_compositor"))
    compositor = wl_registry_bind (reg, name, &wl_compositor_interface, 4);
  else if (!strcmp (iface, "wl_shm"))
    shm = wl_registry_bind (reg, name, &wl_shm_interface, 1);
  else if (!strcmp (iface, ext_session_lock_manager_v1_interface.name))
    manager = wl_registry_bind (reg, name, &ext_session_lock_manager_v1_interface, 1);
  else if (!strcmp (iface, "wl_output"))
    {
      struct output *o = calloc (1, sizeof *o);
      o->wl = wl_registry_bind (reg, name, &wl_output_interface, version < 4 ? version : 4);
      wl_output_add_listener (o->wl, &output_listener, o);
      wl_list_insert (&outputs, &o->link);
    }
}
static void registry_remove (void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener registry_listener = {
  registry_global, registry_remove,
};

static void
make_surfaces (void)
{
  struct output *o;

  wl_list_for_each (o, &outputs, link)
    {
      o->surface = wl_compositor_create_surface (compositor);
      o->ls = ext_session_lock_v1_get_lock_surface (lock, o->surface, o->wl);
      ext_session_lock_surface_v1_add_listener (o->ls, &surface_listener, o);
      if (opt_dup)
        {
          o->surface2 = wl_compositor_create_surface (compositor);
          o->ls2 = ext_session_lock_v1_get_lock_surface (lock, o->surface2, o->wl);
          ext_session_lock_surface_v1_add_listener (o->ls2, &surface_listener, o);
          break;
        }
    }
}

int
main (int argc, char **argv)
{
  int secs = 3, c, locked_at_second = 0;
  struct wl_registry *reg;
  time_t start;

  while ((c = getopt (argc, argv, "t:suEDSN")) != -1)
    switch (c)
      {
      case 't': secs = atoi (optarg); break;
      case 's': opt_surfaces = 1; break;
      case 'u': opt_unlock = 1; break;
      case 'E': opt_early = 1; break;
      case 'D': opt_dup = opt_surfaces = 1; break;
      case 'S': opt_destroy = 1; break;
      case 'N': opt_second = 1; break;
      default: return 2;
      }

  wl_list_init (&outputs);
  display = wl_display_connect (NULL);
  if (!display)
    {
      fprintf (stderr, "no display\n");
      return 2;
    }
  reg = wl_display_get_registry (display);
  wl_registry_add_listener (reg, &registry_listener, NULL);
  wl_display_roundtrip (display);
  wl_display_roundtrip (display);

  if (!manager)
    {
      printf ("no-global\n");
      return 3;
    }

  lock = ext_session_lock_manager_v1_lock (manager);
  ext_session_lock_v1_add_listener (lock, &lock_listener, NULL);

  if (opt_early)
    {
      ext_session_lock_v1_unlock_and_destroy (lock);
      goto run;
    }
  if (opt_surfaces)
    {
      make_surfaces ();
      sent_surfaces = 1;
    }

run:
  wl_display_flush (display);
  start = time (NULL);
  while (time (NULL) - start < secs)
    {
      struct pollfd pfd = { wl_display_get_fd (display), POLLIN, 0 };

      while (wl_display_prepare_read (display) != 0)
        wl_display_dispatch_pending (display);
      wl_display_flush (display);
      if (poll (&pfd, 1, 200) > 0)
        wl_display_read_events (display);
      else
        wl_display_cancel_read (display);
      if (wl_display_dispatch_pending (display) < 0)
        {
          int err = wl_display_get_error (display);
          const struct wl_interface *iface;
          uint32_t id;
          int code = wl_display_get_protocol_error (display, &iface, &id);

          printf ("error %d (%s)\n", code, iface ? iface->name : "?");
          (void) err;
          return 4;
        }

      if (is_locked && opt_second && !lock2)
        {
          lock2 = ext_session_lock_manager_v1_lock (manager);
          ext_session_lock_v1_add_listener (lock2, &lock_listener, NULL);
          locked_at_second = 1;
        }
      if (is_locked && opt_destroy)
        {
          ext_session_lock_v1_destroy (lock);
          opt_destroy = 0;
        }
    }
  (void) locked_at_second;

  if (opt_unlock && is_locked)
    {
      ext_session_lock_v1_unlock_and_destroy (lock);
      wl_display_roundtrip (display);
      printf ("unlocked\n");
    }
  else
    printf ("exit-without-unlock\n");
  fflush (stdout);
  return 0;
}
