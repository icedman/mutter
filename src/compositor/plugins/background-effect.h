/*
 * ext-background-effect-v1 for the default plugin.
 */
#pragma once

#include "meta/meta-plugin.h"
#include "meta/window.h"

typedef struct _MetaBackgroundEffect MetaBackgroundEffect;

MetaBackgroundEffect * meta_background_effect_new  (MetaPlugin           *plugin);

void                   meta_background_effect_free (MetaBackgroundEffect *self);

/* Called when @window is mapped so a blur region set before the window
 * actor existed gets attached. */
void                   meta_background_effect_window_mapped (MetaBackgroundEffect *self,
                                                             MetaWindow           *window);
