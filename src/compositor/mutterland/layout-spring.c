/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#include "config.h"

#include "compositor/mutterland/layout-spring.h"

#include <math.h>

#define SETTLE 1e-3   /* envelope left at t = 1 */
#define MIN_DAMPING 0.05
#define CRITICAL_OMEGA 9.2335 /* solves (1 + w) e^-w = SETTLE */

double
layout_spring_progress (double t,
                        double damping)
{
  double zeta, w;

  if (t <= 0)
    return 0;
  if (t >= 1)
    return 1;

  zeta = CLAMP (damping, MIN_DAMPING, 10.0);

  if (zeta >= 1.0)
    {
      w = CRITICAL_OMEGA;
      return 1 - (1 + w * t) * exp (-w * t);
    }

  {
    /* Natural frequency chosen so exp (-zeta * w) == SETTLE at t = 1. */
    double wn = -log (SETTLE) / zeta;
    double wd = wn * sqrt (1 - zeta * zeta);

    return 1 - exp (-zeta * wn * t) *
           (cos (wd * t) + zeta / sqrt (1 - zeta * zeta) * sin (wd * t));
  }
}

double
layout_spring_peak (double damping)
{
  double peak = 0;
  int i;

  for (i = 0; i <= 2000; i++)
    peak = MAX (peak, layout_spring_progress (i / 2000.0, damping));

  return peak;
}
