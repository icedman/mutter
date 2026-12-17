/*
 * ext-data-control-v1 for the default plugin.
 */
#pragma once

#include "meta/meta-plugin.h"

typedef struct _MetaDataControl MetaDataControl;

MetaDataControl * meta_data_control_new  (MetaPlugin      *plugin);

void              meta_data_control_free (MetaDataControl *self);
