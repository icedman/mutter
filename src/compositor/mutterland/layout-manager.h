/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * Per-monitor virtual workspaces (see agents/LAYOUT.md §3-§6).
 *
 * Mutter workspaces are global, so the plugin owns its own model: monitors
 * have workspaces, workspaces have windows. Managed windows are made sticky
 * (present on every Mutter workspace, so Mutter's own workspace switching can
 * never hide them) and the windows of inactive virtual workspaces are hidden
 * by minimizing them. Enabled with  "layout": { "enabled": true }  in
 * ~/.config/mutterland/config.json (off by default).
 */

#pragma once

#include <glib.h>

#include "meta/meta-plugin.h"
#include "mtk/mtk.h"
#include "meta/window.h"

typedef struct _MetaLayoutManager MetaLayoutManager;

typedef enum
{
  META_LAYOUT_MODE_FLOATING,
  META_LAYOUT_MODE_TILING,
  META_LAYOUT_MODE_SCROLLING, /* tiling tree, columns on a strip wider than the monitor */
} MetaLayoutMode;

/* "floating", "tiling" or "scrolling". */
const char     *meta_layout_mode_name   (MetaLayoutMode mode);
/* FALSE (leaving @out alone) for an unknown name. */
gboolean        meta_layout_mode_from_name (const char *name, MetaLayoutMode *out);

/* Returns NULL (and installs nothing) unless the config enables layout. */
MetaLayoutManager * meta_layout_manager_new  (MetaPlugin *plugin);
void                meta_layout_manager_free (MetaLayoutManager *manager);

typedef enum
{
  META_LAYOUT_PLACEMENT_FLOATING,
  META_LAYOUT_PLACEMENT_TILED,
  META_LAYOUT_PLACEMENT_STACKED, /* shares a tile, under a tab bar */
} MetaLayoutPlacement;

/* How the layout places @window now. */
MetaLayoutPlacement meta_layout_manager_window_placement (MetaLayoutManager *manager,
                                                          MetaWindow        *window);

/* The active manager, or NULL if the layout system is disabled. */
MetaLayoutManager * meta_layout_manager_get (void);

/* Called from the plugin's map hook: takes ownership of eligible windows. */
void meta_layout_manager_window_mapped (MetaLayoutManager *manager,
                                        MetaWindow        *window);

/* TRUE if @window is being shown/hidden by the layout system, in which case
 * the plugin must not animate it (and must complete the effect at once). */
gboolean meta_layout_manager_window_awaiting_placement (MetaLayoutManager *manager,
                                                        MetaWindow        *window);
gboolean meta_layout_manager_skip_animation (MetaWindow *window);

/* Commands (act on the focused monitor). Indices are 0-based here. */
gboolean meta_layout_manager_workspace      (MetaLayoutManager *manager,
                                             int                index);
gboolean meta_layout_manager_workspace_step (MetaLayoutManager *manager,
                                             int                step);
gboolean meta_layout_manager_workspace_back_and_forth (MetaLayoutManager *manager);
gboolean meta_layout_manager_move_window_to_workspace (MetaLayoutManager *manager,
                                                       int                index,
                                                       gboolean           follow);
gboolean meta_layout_manager_move_window_to_workspace_step (MetaLayoutManager *manager,
                                                            int                step,
                                                            gboolean           follow);
gboolean meta_layout_manager_set_wrap (MetaLayoutManager *manager,
                                       gboolean           wrap);

/* Interactive slide between workspaces on the focused monitor (touchpad
 * swipe). offset > 0 reveals the previous workspace. direction: -1 previous,
 * 1 next, 0 cancel. velocity (px/ms, >= 0) is the release speed along
 * the travel; the slide continues from the current offset at that pace. Calling
 * grab_begin while a slide runs continues from where it visually is. */
gboolean meta_layout_manager_grab_begin  (MetaLayoutManager *manager);
/* Whether a slide started now runs vertically (scrolling workspaces): the
 * offsets of grab_update() are then along y. */
gboolean meta_layout_manager_grab_is_vertical (MetaLayoutManager *manager);
void     meta_layout_manager_grab_update (MetaLayoutManager *manager,
                                          float              offset);
void     meta_layout_manager_grab_end    (MetaLayoutManager *manager,
                                          int                direction,
                                          float              velocity);

/* Usable area of a monitor (monitor rectangle minus struts / panels). */
gboolean meta_layout_manager_get_work_area (MetaLayoutManager *manager,
                                            int                monitor,
                                            MtkRectangle      *area);

/* Last user-chosen floating geometry of a managed window (not recorded while
 * maximized/fullscreen). Returns FALSE if unknown. */
gboolean meta_layout_manager_get_float_rect (MetaLayoutManager *manager,
                                             MetaWindow        *window,
                                             MtkRectangle      *rect);

/* Mode of the focused monitor's active workspace. */
gboolean meta_layout_manager_set_mode        (MetaLayoutManager *manager,
                                              MetaLayoutMode     mode);
gboolean meta_layout_manager_toggle_mode     (MetaLayoutManager *manager);

/* Takes the focused window out of / back into the tiling tree. */
gboolean meta_layout_manager_toggle_floating (MetaLayoutManager *manager);

/* Directional focus (dir is a LayoutDirection): within the workspace first,
 * then spills to the previous/next workspace of the monitor. Returns FALSE
 * if there was nowhere to go. */
gboolean meta_layout_manager_focus_direction (MetaLayoutManager *manager,
                                              int                dir);

/* wrap_workspaces, spill_skip_empty, workspace_axis, new_split, gap, outer_gap */
gboolean meta_layout_manager_set_option      (MetaLayoutManager *manager,
                                              const char        *name,
                                              const char        *value);

/* Monitor commands. @spec is left|right|up|down, next|previous (cyclic) or a
 * 1-based index. Never triggered by window focus movement. */
gboolean meta_layout_manager_focus_monitor          (MetaLayoutManager *manager,
                                                     const char        *spec);
gboolean meta_layout_manager_move_window_to_monitor (MetaLayoutManager *manager,
                                                     const char        *spec,
                                                     gboolean           follow);

/* Tree operations on the focused window (dir is a LayoutDirection).
 * swap: with the neighbour, stays on the workspace (tiling only).
 * move: tiling moves past/into/out of groups (layout_tree_move) or, at the
 *       edge, to the adjacent workspace; floating nudges by `step`.
 * resize: moves the edge in @dir outwards by @pixels (0 = `step`). */
gboolean meta_layout_manager_swap               (MetaLayoutManager *manager, int dir);
gboolean meta_layout_manager_move               (MetaLayoutManager *manager, int dir);
gboolean meta_layout_manager_resize             (MetaLayoutManager *manager, int dir, int pixels);
gboolean meta_layout_manager_rotate_group        (MetaLayoutManager *manager, gboolean reverse);
gboolean meta_layout_manager_toggle_stack        (MetaLayoutManager *manager);
gboolean meta_layout_manager_stack_window         (MetaLayoutManager *manager, int dir);
gboolean meta_layout_manager_unstack_window       (MetaLayoutManager *manager);
gboolean meta_layout_manager_focus_tab            (MetaLayoutManager *manager, int step, int index);
gboolean meta_layout_manager_move_tab             (MetaLayoutManager *manager, int step);
gboolean meta_layout_manager_set_column_width     (MetaLayoutManager *manager, double frac);
gboolean meta_layout_manager_center_column        (MetaLayoutManager *manager);
gboolean meta_layout_manager_consume_into_column  (MetaLayoutManager *manager);
gboolean meta_layout_manager_expel_from_column    (MetaLayoutManager *manager);
gboolean meta_layout_manager_move_column          (MetaLayoutManager *manager, int step);
gboolean meta_layout_manager_adjust_column_width  (MetaLayoutManager *manager, double delta);
gboolean meta_layout_manager_cycle_column_width   (MetaLayoutManager *manager, int step);
gboolean meta_layout_manager_consume_or_expel     (MetaLayoutManager *manager, int step);
gboolean meta_layout_manager_focus_end_column     (MetaLayoutManager *manager, int step);
gboolean meta_layout_manager_move_column_to_end   (MetaLayoutManager *manager, int step);
gboolean meta_layout_manager_maximize_column      (MetaLayoutManager *manager);
gboolean meta_layout_manager_expand_column        (MetaLayoutManager *manager);
gboolean meta_layout_manager_center_visible_columns (MetaLayoutManager *manager);
gboolean meta_layout_manager_toggle_orientation (MetaLayoutManager *manager);

/* Swaps the active workspace of the focused monitor with that of the target
 * monitor (windows, mode and tree travel with it). */
gboolean meta_layout_manager_move_workspace_to_monitor (MetaLayoutManager *manager,
                                                        const char        *spec);

MetaLayoutMode meta_layout_manager_get_mode (MetaLayoutManager *manager,
                                             int                monitor,
                                             int                workspace);

int      meta_layout_manager_get_n_workspaces (MetaLayoutManager *manager);

/* Addressed by window / monitor instead of "the focused one" (IPC). Indices
 * are 0-based; @monitor < 0 in move_window_to keeps the window's monitor.
 * They return FALSE for unknown windows, monitors or workspaces. */
gboolean meta_layout_manager_set_window_floating (MetaLayoutManager *manager,
                                                  MetaWindow        *window,
                                                  gboolean           floating);
gboolean meta_layout_manager_workspace_on        (MetaLayoutManager *manager,
                                                  int                monitor,
                                                  int                index);
gboolean meta_layout_manager_move_window_to      (MetaLayoutManager *manager,
                                                  MetaWindow        *window,
                                                  int                monitor,
                                                  int                index,
                                                  gboolean           follow);

/* Read-only model access (used by the IPC core, agents/IPC.md). Indices are
 * 0-based. Returns FALSE if @window is not managed by the layout system.
 * Any out parameter may be NULL. @floating = kept out of the tiling tree by
 * the user/rules; @minimized = minimized by the user (not merely hidden
 * because its virtual workspace is inactive). */
gboolean meta_layout_manager_get_window_info (MetaLayoutManager *manager,
                                              MetaWindow        *window,
                                              int               *monitor,
                                              int               *workspace,
                                              gboolean          *floating,
                                              gboolean          *minimized);
/* Place of a tiled window on its workspace, 1-based, for ordering it in bars:
 * scrolling gives column and row within the column; tiling counts the leaves
 * of the tree as columns. FALSE if the window is floating or unmanaged. */
gboolean meta_layout_manager_get_window_position (MetaLayoutManager *manager,
                                                  MetaWindow        *window,
                                                  int               *column,
                                                  int               *row);
int      meta_layout_manager_get_active_workspace (MetaLayoutManager *manager,
                                                   int                monitor);
int      meta_layout_manager_get_n_monitors       (MetaLayoutManager *manager);
int      meta_layout_manager_focused_monitor      (MetaLayoutManager *manager);

/* Logs the whole model (debug). */
void     meta_layout_manager_dump (MetaLayoutManager *manager);
