/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#pragma once

#include "meta/meta-plugin.h"

typedef struct _MetaOutputManagement MetaOutputManagement;

/* wlr-output-management-unstable-v1 (v4): lets shells and tools such as
 * `dms randr`, wlr-randr and kanshi list and reconfigure outputs. Backed by the
 * same MetaMonitorsConfig machinery as org.gnome.Mutter.DisplayConfig.
 * Gated by "protocols.output_management" (default true). */
MetaOutputManagement * meta_output_management_new  (MetaPlugin           *plugin);
void                   meta_output_management_free (MetaOutputManagement *self);
