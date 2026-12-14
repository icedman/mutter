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

typedef struct _MetaGestures MetaGestures;

/* Touchpad gestures configured by the "gestures" object of the config file. */
MetaGestures * meta_gestures_new  (MetaPlugin *plugin);
void           meta_gestures_free (MetaGestures *gestures);
