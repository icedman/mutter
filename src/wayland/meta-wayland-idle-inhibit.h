/*
 * Copyright (C) 2021 SUSE Software Solutions Germany GmbH
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library. If not, see <http://www.gnu.org/licenses/>.
 *
 */

#pragma once

#include <glib.h>

#include "meta/common.h"

#include "wayland/meta-wayland-types.h"

/*
 * Returns a description (e.g. a layer-shell namespace) if idle inhibitors
 * on the surface must be ignored, or NULL to honour them. The string must
 * stay valid until the next call.
 */
typedef const char * (* MetaWaylandIdleInhibitIgnoreFunc) (MetaWaylandSurface *surface,
                                                           gpointer            user_data);

gboolean meta_wayland_idle_inhibit_init (MetaWaylandCompositor *compositor);

META_EXPORT
void meta_wayland_idle_inhibit_set_ignore_func (MetaWaylandIdleInhibitIgnoreFunc func,
                                                gpointer                         user_data);
