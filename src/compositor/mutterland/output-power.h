/*
 * wlr-output-power-management-unstable-v1 for the default plugin.
 */
#pragma once

#include "meta/meta-plugin.h"

typedef struct _MetaOutputPower MetaOutputPower;

MetaOutputPower * meta_output_power_new  (MetaPlugin      *plugin);

void              meta_output_power_free (MetaOutputPower *self);
