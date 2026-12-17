/*
 * org.gnome.Shell.Introspect for the default plugin.
 *
 * xdg-desktop-portal-gnome lists windows for the ScreenCast "window" source
 * (and OBS's window capture) through this interface. The window ids returned
 * are meta_window_get_id(), which is what org.gnome.Mutter.ScreenCast
 * RecordWindow resolves.
 *
 * Access is limited to the portal backends (like gnome-shell does), because
 * window titles are sensitive. Set MUTTERLAND_INTROSPECT_UNSAFE=1 to allow any
 * session-bus client (debugging).
 */
#pragma once

#include "meta/meta-plugin.h"

typedef struct _MetaIntrospect MetaIntrospect;

MetaIntrospect * meta_introspect_new  (MetaPlugin     *plugin);

void             meta_introspect_free (MetaIntrospect *self);
