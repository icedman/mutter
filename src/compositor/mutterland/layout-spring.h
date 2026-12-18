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

/* Pure damped-spring step response, see agents/ANIMATION.md.
 *
 * layout_spring_progress (t, damping) maps normalised time t in [0, 1] to
 * progress. It starts at 0 and settles on 1 at t = 1 (the envelope has decayed
 * to about 0.1% by then). @damping is the damping ratio: below 1 the motion
 * overshoots and rings (0.4 bouncy, 0.7 gentle overshoot), 1 and above is
 * critically damped and never overshoots. Out-of-range input is clamped. */
double layout_spring_progress (double t,
                               double damping);

/* Largest value the curve reaches, for tests and sanity checks. */
double layout_spring_peak     (double damping);
