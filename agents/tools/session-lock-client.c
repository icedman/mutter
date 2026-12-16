/*
 * Test client for ext-session-lock-v1 (agents/SESSION-LOCK.md §7 step 7).
 *
 *   session-lock-client [-t SECONDS] [-s] [-u] [-E] [-D] [-S] [-N] [-V]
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
 * -V          victim mode: no lock, just an xdg toplevel that reports keyboard/
 *             pointer events as `victim ...` lines (for confinement checks)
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

static void draw (struct wl_surface *s, int w, int h);
static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct ext_session_lock_manager_v1 *manager;
static struct wl_list outputs;
static struct ext_session_lock_v1 *lock, *lock2;
static int opt_surfaces, opt_unlock, opt_early, opt_dup, opt_destroy, opt_second;
static int is_locked, is_finished, sent_surfaces, opt_victim;
static struct wl_seat *seat;
static struct xdg_wm_base *wm_base;
static const char *tag = "lock";

static void kb_keymap (void *d, struct wl_keyboard *k, uint32_t f, int32_t fd, uint32_t sz) { close (fd); }
static void kb_enter (void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *keys) { printf ("%s kb-enter\n", tag); fflush (stdout); }
static void kb_leave (void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) { printf ("%s kb-leave\n", tag); fflush (stdout); }
static void kb_key (void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t st) { printf ("%s key %u %u\n", tag, key, st); fflush (stdout); }
static void kb_mods (void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) {}
static void kb_repeat (void *d, struct wl_keyboard *k, int32_t r, int32_t dl) {}
static const struct wl_keyboard_listener kb_listener = { kb_keymap, kb_enter, kb_leave, kb_key, kb_mods, kb_repeat };

static void ptr_enter (void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y) { printf ("%s ptr-enter\n", tag); fflush (stdout); }
static void ptr_leave (void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf) { printf ("%s ptr-leave\n", tag); fflush (stdout); }
static void ptr_motion (void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {}
static void ptr_button (void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) { printf ("%s button %u %u\n", tag, b, st); fflush (stdout); }
static void ptr_axis (void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {}
static const struct wl_pointer_listener ptr_listener = { ptr_enter, ptr_leave, ptr_motion, ptr_button, ptr_axis };

static void
seat_caps (void *d, struct wl_seat *st, uint32_t caps)
{
  if (caps & WL_SEAT_CAPABILITY_KEYBOARD)
    wl_keyboard_add_listener (wl_seat_get_keyboard (st), &kb_listener, NULL);
  if (caps & WL_SEAT_CAPABILITY_POINTER)
    wl_pointer_add_listener (wl_seat_get_pointer (st), &ptr_listener, NULL);
}
static void seat_name (void *d, struct wl_seat *st, const char *n) {}
static const struct wl_seat_listener seat_listener = { seat_caps, seat_name };

static void wm_ping (void *d, struct xdg_wm_base *w, uint32_t s) { xdg_wm_base_pong (w, s); }
static const struct xdg_wm_base_listener wm_listener = { wm_ping };
static struct wl_surface *victim_surface;
static void xs_configure (void *d, struct xdg_surface *x, uint32_t serial)
{
  xdg_surface_ack_configure (x, serial);
  draw (victim_surface, 400, 300);
}
static const struct xdg_surface_listener xs_listener = { xs_configure };
static void tl_configure (void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *s) {}
static void tl_close (void *d, struct xdg_toplevel *t) {}
static const struct xdg_toplevel_listener tl_listener = { tl_configure, tl_close };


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
  else if (!strcmp (iface, "wl_seat"))
    {
      seat = wl_registry_bind (reg, name, &wl_seat_interface, 1);
      wl_seat_add_listener (seat, &seat_listener, NULL);
    }
  else if (!strcmp (iface, "xdg_wm_base"))
    {
      wm_base = wl_registry_bind (reg, name, &xdg_wm_base_interface, 1);
      xdg_wm_base_add_listener (wm_base, &wm_listener, NULL);
    }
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

  while ((c = getopt (argc, argv, "t:suEDSNV")) != -1)
    switch (c)
      {
      case 't': secs = atoi (optarg); break;
      case 's': opt_surfaces = 1; break;
      case 'u': opt_unlock = 1; break;
      case 'E': opt_early = 1; break;
      case 'D': opt_dup = opt_surfaces = 1; break;
      case 'S': opt_destroy = 1; break;
      case 'N': opt_second = 1; break;
      case 'V': opt_victim = 1; tag = "victim"; break;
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

  if (!manager && !opt_victim)
    {
      printf ("no-global\n");
      return 3;
    }

  if (opt_victim)
    {
      struct xdg_surface *xs;
      struct xdg_toplevel *tl;

      victim_surface = wl_compositor_create_surface (compositor);
      xs = xdg_wm_base_get_xdg_surface (wm_base, victim_surface);
      xdg_surface_add_listener (xs, &xs_listener, NULL);
      tl = xdg_surface_get_toplevel (xs);
      xdg_toplevel_add_listener (tl, &tl_listener, NULL);
      xdg_toplevel_set_title (tl, "victim");
      wl_surface_commit (victim_surface);
      goto run;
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

  if (opt_victim)
    return 0;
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
