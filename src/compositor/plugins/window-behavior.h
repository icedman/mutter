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

/*
 * Window behaviour options from the top level of
 * ~/.config/mutterland/config.json:
 *
 *   "focus_follows_mouse":      bool   true = focus on pointer enter (sloppy)
 *   "focus_mode":               string "click" | "sloppy" | "mouse"
 *                                      (takes precedence over the bool)
 *   "raise_on_click":           bool
 *   "maximize_on_double_click": bool   (default true)
 *
 * Unset keys keep the GSettings (desktop) behaviour.
 */
void     meta_window_behavior_load (void);

gboolean meta_window_behavior_maximize_on_double_click (void);
