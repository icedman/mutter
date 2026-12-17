/*
 * wlr-gamma-control-unstable-v1 for the default plugin.
 */
#pragma once

#include "meta/meta-plugin.h"

typedef struct _MetaGammaControl MetaGammaControl;

MetaGammaControl * meta_gamma_control_new  (MetaPlugin       *plugin);

void               meta_gamma_control_free (MetaGammaControl *self);
