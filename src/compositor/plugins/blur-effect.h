/*
 * Backdrop blur effect: blurs what has been painted beneath the actor
 * (not the actor itself). Derived from gnome-shell's ShellBlurEffect in
 * BACKGROUND mode.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <clutter/clutter.h>

#include "mtk/mtk.h"

#define META_TYPE_PLUGIN_BLUR_EFFECT (meta_plugin_blur_effect_get_type ())
G_DECLARE_FINAL_TYPE (MetaPluginBlurEffect, meta_plugin_blur_effect,
                      META, PLUGIN_BLUR_EFFECT, ClutterEffect)

ClutterEffect * meta_plugin_blur_effect_new (int radius);

void            meta_plugin_blur_effect_set_radius (MetaPluginBlurEffect *self,
                                                    int                   radius);

void            meta_plugin_blur_effect_set_rectangles (MetaPluginBlurEffect *self,
                                                        const MtkRectangle   *rects,
                                                        int                   n_rects);
