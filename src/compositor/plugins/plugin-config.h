/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#pragma once

#include <json-glib/json-glib.h>

/* Loads $XDG_CONFIG_HOME/mutterland/config.json. Returns NULL (silently if
 * the file is absent, with a warning if invalid) or a parser whose root is a
 * JSON object. */
JsonParser *meta_plugin_config_load (void);
