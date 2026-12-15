/*
 * Test client for the IPC Wayland bridge (agents/IPC.md §8/§13).
 *
 * Binds ext-foreign-toplevel-list-v1 and ext-workspace-v1, prints every
 * event as one line, and exits after SECONDS (default 5).
 *
 *   ipc-wayland-client [-t SECONDS] [-a OUTPUT/INDEX] [-w ACTION:TITLE]
 *
 * -a activates that workspace once, right after the initial state.
 * -w runs a wlr-foreign-toplevel-management request on the window with that
 *    title: minimize, unminimize, maximize, unmaximize, fullscreen,
 *    unfullscreen, activate or close.
 * Built by agents/test-ipc.sh against the generated protocol sources.
 */
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wayland-client.h>

#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-workspace-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"

static struct ext_foreign_toplevel_list_v1 *list;
static struct ext_workspace_manager_v1 *manager;
static const char *activate_key;
static const char *wlr_action;
static struct zwlr_foreign_toplevel_manager_v1 *wlr;
static struct wl_seat *seat;
static struct wl_seat *seat;
typedef struct { struct zwlr_foreign_toplevel_handle_v1 *h; char *title, *app_id; unsigned n_state; uint32_t state[4]; int outputs; } WT;
static WT *wlr_all[64];
static int n_wlr;
static struct { char *key; struct ext_workspace_handle_v1 *ws; } ws_by_key[64];
static int n_ws;

typedef struct { char *ident, *title, *app_id; } TL;

static void tl_closed (void *d, struct ext_foreign_toplevel_handle_v1 *h)
{ TL *t = d; printf ("toplevel-closed %s\n", t->ident ? t->ident : "?"); fflush (stdout); }
static void tl_done (void *d, struct ext_foreign_toplevel_handle_v1 *h)
{ TL *t = d; printf ("toplevel %s title=\"%s\" app_id=\"%s\"\n", t->ident ? t->ident : "?",
                     t->title ? t->title : "", t->app_id ? t->app_id : ""); fflush (stdout); }
static void tl_title (void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *s)
{ TL *t = d; free (t->title); t->title = strdup (s); }
static void tl_app_id (void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *s)
{ TL *t = d; free (t->app_id); t->app_id = strdup (s); }
static void tl_identifier (void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *s)
{ TL *t = d; free (t->ident); t->ident = strdup (s); }
static const struct ext_foreign_toplevel_handle_v1_listener tl_listener = {
  tl_closed, tl_done, tl_title, tl_app_id, tl_identifier,
};

static void list_toplevel (void *d, struct ext_foreign_toplevel_list_v1 *l,
                           struct ext_foreign_toplevel_handle_v1 *h)
{ ext_foreign_toplevel_handle_v1_add_listener (h, &tl_listener, calloc (1, sizeof (TL))); }
static void list_finished (void *d, struct ext_foreign_toplevel_list_v1 *l)
{ printf ("toplevel-list-finished\n"); fflush (stdout); }
static const struct ext_foreign_toplevel_list_v1_listener list_listener = {
  list_toplevel, list_finished,
};

typedef struct { char *id, *name; unsigned state; int coord; } WS;
static WS *all[256];
static int n_all;

static void ws_id (void *d, struct ext_workspace_handle_v1 *h, const char *s)
{ WS *w = d; free (w->id); w->id = strdup (s);
  if (n_all < 256) all[n_all++] = w;
  if (n_ws < 64) { ws_by_key[n_ws].key = strdup (s); ws_by_key[n_ws++].ws = h; } }
static void ws_name (void *d, struct ext_workspace_handle_v1 *h, const char *s)
{ WS *w = d; free (w->name); w->name = strdup (s); }
static void ws_coordinates (void *d, struct ext_workspace_handle_v1 *h, struct wl_array *a)
{ WS *w = d; w->coord = a->size ? (int) *(uint32_t *) a->data : -1; }
static void ws_state (void *d, struct ext_workspace_handle_v1 *h, uint32_t s)
{ WS *w = d; w->state = s; printf ("workspace %s active=%d\n", w->id, !!(s & 1)); fflush (stdout); }
static void ws_caps (void *d, struct ext_workspace_handle_v1 *h, uint32_t c)
{ WS *w = d; printf ("workspace-caps %s %u coord=%d name=%s\n", w->id, c, w->coord, w->name); }
static void ws_removed (void *d, struct ext_workspace_handle_v1 *h)
{ WS *w = d; int i; printf ("workspace-removed %s\n", w->id); fflush (stdout);
  for (i = 0; i < n_all; i++) if (all[i] == w) all[i] = NULL; }
static const struct ext_workspace_handle_v1_listener ws_listener = {
  ws_id, ws_name, ws_coordinates, ws_state, ws_caps, ws_removed,
};

static void g_caps (void *d, struct ext_workspace_group_handle_v1 *g, uint32_t c) {}
static void g_out_enter (void *d, struct ext_workspace_group_handle_v1 *g, struct wl_output *o)
{ printf ("group-output-enter\n"); fflush (stdout); }
static void g_out_leave (void *d, struct ext_workspace_group_handle_v1 *g, struct wl_output *o)
{ printf ("group-output-leave\n"); fflush (stdout); }
static void g_ws_enter (void *d, struct ext_workspace_group_handle_v1 *g, struct ext_workspace_handle_v1 *w)
{ WS *ws = ext_workspace_handle_v1_get_user_data (w); printf ("group-workspace-enter %s\n", ws->id); }
static void g_ws_leave (void *d, struct ext_workspace_group_handle_v1 *g, struct ext_workspace_handle_v1 *w)
{ WS *ws = ext_workspace_handle_v1_get_user_data (w); printf ("group-workspace-leave %s\n", ws->id); }
static void g_removed (void *d, struct ext_workspace_group_handle_v1 *g)
{ printf ("group-removed\n"); fflush (stdout); }
static const struct ext_workspace_group_handle_v1_listener g_listener = {
  g_caps, g_out_enter, g_out_leave, g_ws_enter, g_ws_leave, g_removed,
};

static void m_group (void *d, struct ext_workspace_manager_v1 *m, struct ext_workspace_group_handle_v1 *g)
{ ext_workspace_group_handle_v1_add_listener (g, &g_listener, NULL); printf ("group\n"); }
static void m_workspace (void *d, struct ext_workspace_manager_v1 *m, struct ext_workspace_handle_v1 *w)
{ ext_workspace_handle_v1_add_listener (w, &ws_listener, calloc (1, sizeof (WS))); }
static void m_done (void *d, struct ext_workspace_manager_v1 *m)
{
  int i;
  printf ("workspace-done");
  printf (" active:");
  for (i = 0; i < n_all; i++)
    if (all[i] && (all[i]->state & 1))
      printf (" %s", all[i]->id);
  printf ("\n");
  fflush (stdout);
}
static void m_finished (void *d, struct ext_workspace_manager_v1 *m)
{ printf ("workspace-finished\n"); fflush (stdout); }
static const struct ext_workspace_manager_v1_listener m_listener = {
  m_group, m_workspace, m_done, m_finished,
};

static const struct zwlr_foreign_toplevel_manager_v1_listener wm_listener;

static void registry_global (void *d, struct wl_registry *r, uint32_t name,
                             const char *iface, uint32_t version)
{
  if (!strcmp (iface, ext_foreign_toplevel_list_v1_interface.name))
    {
      list = wl_registry_bind (r, name, &ext_foreign_toplevel_list_v1_interface, 1);
      ext_foreign_toplevel_list_v1_add_listener (list, &list_listener, NULL);
    }
  else if (!strcmp (iface, ext_workspace_manager_v1_interface.name))
    {
      manager = wl_registry_bind (r, name, &ext_workspace_manager_v1_interface, 1);
      ext_workspace_manager_v1_add_listener (manager, &m_listener, NULL);
    }
  else if (!strcmp (iface, zwlr_foreign_toplevel_manager_v1_interface.name))
    {
      wlr = wl_registry_bind (r, name, &zwlr_foreign_toplevel_manager_v1_interface, 3);
      zwlr_foreign_toplevel_manager_v1_add_listener (wlr, &wm_listener, NULL);
    }
  else if (!strcmp (iface, wl_seat_interface.name))
    seat = wl_registry_bind (r, name, &wl_seat_interface, 1);
  else if (!strcmp (iface, wl_seat_interface.name))
    seat = wl_registry_bind (r, name, &wl_seat_interface, 1);
  else if (!strcmp (iface, wl_output_interface.name))
    wl_registry_bind (r, name, &wl_output_interface, 1);
}
static void registry_remove (void *d, struct wl_registry *r, uint32_t n) {}
static void wt_title (void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *s)
{ WT *t = d; free (t->title); t->title = strdup (s); }
static void wt_app_id (void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *s)
{ WT *t = d; free (t->app_id); t->app_id = strdup (s); }
static void wt_out_enter (void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o)
{ WT *t = d; t->outputs++; }
static void wt_out_leave (void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o)
{ WT *t = d; t->outputs--; }
static void wt_state (void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *a)
{ WT *t = d; t->n_state = 0; uint32_t *p;
  wl_array_for_each (p, a) if (t->n_state < 4) t->state[t->n_state++] = *p; }
static void wt_done (void *d, struct zwlr_foreign_toplevel_handle_v1 *h)
{ WT *t = d; unsigned i;
  printf ("wlr title=\"%s\" app_id=\"%s\" outputs=%d state:", t->title ? t->title : "",
          t->app_id ? t->app_id : "", t->outputs);
  for (i = 0; i < t->n_state; i++)
    printf (" %s", t->state[i] == 0 ? "maximized" : t->state[i] == 1 ? "minimized" :
                   t->state[i] == 2 ? "activated" : "fullscreen");
  printf ("\n"); fflush (stdout); }
static void wt_closed (void *d, struct zwlr_foreign_toplevel_handle_v1 *h)
{ WT *t = d; int i; printf ("wlr-closed title=\"%s\"\n", t->title ? t->title : ""); fflush (stdout);
  for (i = 0; i < n_wlr; i++) if (wlr_all[i] == t) wlr_all[i] = NULL; }
static void wt_parent (void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct zwlr_foreign_toplevel_handle_v1 *p) {}
static const struct zwlr_foreign_toplevel_handle_v1_listener wt_listener = {
  wt_title, wt_app_id, wt_out_enter, wt_out_leave, wt_state, wt_done, wt_closed, wt_parent,
};
static void wm_toplevel (void *d, struct zwlr_foreign_toplevel_manager_v1 *m, struct zwlr_foreign_toplevel_handle_v1 *h)
{ WT *t = calloc (1, sizeof (WT)); t->h = h; if (n_wlr < 64) wlr_all[n_wlr++] = t;
  zwlr_foreign_toplevel_handle_v1_add_listener (h, &wt_listener, t); }
static void wm_finished (void *d, struct zwlr_foreign_toplevel_manager_v1 *m)
{ printf ("wlr-finished\n"); fflush (stdout); }
static const struct zwlr_foreign_toplevel_manager_v1_listener wm_listener = { wm_toplevel, wm_finished };

static void run_wlr_action (void)
{
  char *act = strdup (wlr_action), *title = strchr (act, ':');
  int i;
  if (!title) return;
  *title++ = 0;
  for (i = 0; i < n_wlr; i++)
    {
      WT *t = wlr_all[i];
      if (!t || !t->title || strcmp (t->title, title)) continue;
      if (!strcmp (act, "minimize")) zwlr_foreign_toplevel_handle_v1_set_minimized (t->h);
      else if (!strcmp (act, "unminimize")) zwlr_foreign_toplevel_handle_v1_unset_minimized (t->h);
      else if (!strcmp (act, "maximize")) zwlr_foreign_toplevel_handle_v1_set_maximized (t->h);
      else if (!strcmp (act, "unmaximize")) zwlr_foreign_toplevel_handle_v1_unset_maximized (t->h);
      else if (!strcmp (act, "fullscreen")) zwlr_foreign_toplevel_handle_v1_set_fullscreen (t->h, NULL);
      else if (!strcmp (act, "unfullscreen")) zwlr_foreign_toplevel_handle_v1_unset_fullscreen (t->h);
      else if (!strcmp (act, "close")) zwlr_foreign_toplevel_handle_v1_close (t->h);
      else if (!strcmp (act, "activate")) zwlr_foreign_toplevel_handle_v1_activate (t->h, seat);
      printf ("wlr-request %s\n", wlr_action); fflush (stdout);
    }
}

static const struct wl_registry_listener registry_listener = { registry_global, registry_remove };

int
main (int argc, char **argv)
{
  int seconds = 5, i;
  struct wl_display *display;
  struct wl_registry *registry;
  struct timespec start, now;

  for (i = 1; i < argc; i++)
    if (!strcmp (argv[i], "-t") && i + 1 < argc)
      seconds = atoi (argv[++i]);
    else if (!strcmp (argv[i], "-w") && i + 1 < argc)
      wlr_action = argv[++i];
    else if (!strcmp (argv[i], "-a") && i + 1 < argc)
      activate_key = argv[++i];

  display = wl_display_connect (NULL);
  if (!display)
    return 2;
  registry = wl_display_get_registry (display);
  wl_registry_add_listener (registry, &registry_listener, NULL);
  wl_display_roundtrip (display);
  wl_display_roundtrip (display);
  if (!list || !manager || !wlr)
    {
      printf ("MISSING GLOBALS list=%d manager=%d wlr=%d\n", !!list, !!manager, !!wlr);
      return 3;
    }
  wl_display_roundtrip (display);
  printf ("initial-done\n");
  fflush (stdout);

  if (wlr_action)
    run_wlr_action ();

  if (activate_key)
    {
      for (i = 0; i < n_ws; i++)
        if (!strcmp (ws_by_key[i].key, activate_key))
          {
            ext_workspace_handle_v1_activate (ws_by_key[i].ws);
            ext_workspace_manager_v1_commit (manager);
            printf ("activate-sent %s\n", activate_key);
            fflush (stdout);
          }
    }

  clock_gettime (CLOCK_MONOTONIC, &start);
  for (;;)
    {
      long left;
      struct pollfd pfd = { wl_display_get_fd (display), POLLIN, 0 };

      clock_gettime (CLOCK_MONOTONIC, &now);
      left = (seconds - (now.tv_sec - start.tv_sec)) * 1000;
      if (left <= 0)
        break;
      while (wl_display_prepare_read (display) != 0)
        wl_display_dispatch_pending (display);
      wl_display_flush (display);
      if (poll (&pfd, 1, left > 200 ? 200 : left) > 0)
        wl_display_read_events (display);
      else
        wl_display_cancel_read (display);
      wl_display_dispatch_pending (display);
    }
  return 0;
}
