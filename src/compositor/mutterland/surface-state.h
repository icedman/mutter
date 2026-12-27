#pragma once

#include "wayland/meta-wayland-surface-private.h"

static inline gboolean
surface_has_buffer (MetaWaylandSurface *surface)
{
  return surface->buffer != NULL;
}

static inline gboolean
surface_has_ever_committed (MetaWaylandSurface *surface)
{
  return surface->committed_state.is_valid;
}

static inline gboolean
surface_state_has_new_buffer (MetaWaylandSurfaceState *state)
{
  return state->newly_attached && state->buffer != NULL;
}

static inline gboolean
surface_has_pending_buffer_attached (MetaWaylandSurface *surface)
{
  return surface->pending_state &&
         surface_state_has_new_buffer (surface->pending_state);
}
