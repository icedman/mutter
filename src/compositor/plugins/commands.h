/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

#include "meta/meta-plugin.h"

/* Runs a command line such as "focusWindowLeft", "workspace 2" or
 * "exec foot -e htop". Returns FALSE if the command is unknown or failed. */
gboolean meta_commands_dispatch (MetaPlugin *plugin,
                                 const char *command);

gboolean meta_commands_is_known (const char *command);
