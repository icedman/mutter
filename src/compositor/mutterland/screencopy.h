/*
 * wlr-screencopy-unstable-v1 for the default plugin.
 */
#pragma once

#include "meta/meta-plugin.h"

typedef struct _MetaScreencopy MetaScreencopy;

/* Returns NULL (no global) unless "protocols.screencopy" is true. */
MetaScreencopy * meta_screencopy_new  (MetaPlugin     *plugin);

void             meta_screencopy_free (MetaScreencopy *self);
