/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#pragma once

#include "compositor/mutterland/ipc-core.h"

/* Standard Wayland protocols for stock bars (agents/IPC.md §8), fed by the
 * IPC core's events like the other transports. Enabled with "ipc.wayland". */

typedef struct _MetaIpcToplevelList MetaIpcToplevelList;
typedef struct _MetaIpcWorkspaces MetaIpcWorkspaces;
typedef struct _MetaIpcWlrToplevels MetaIpcWlrToplevels;

/* ext-foreign-toplevel-list-v1: window list (title, app_id), no control. */
MetaIpcToplevelList * meta_ipc_toplevel_list_new  (MetaIpc *ipc);
void                  meta_ipc_toplevel_list_free (MetaIpcToplevelList *list);

/* wlr-foreign-toplevel-management-v1: taskbars; activate, close, minimize,
 * maximize, fullscreen. */
MetaIpcWlrToplevels * meta_ipc_wlr_toplevels_new  (MetaIpc *ipc);
void                  meta_ipc_wlr_toplevels_free (MetaIpcWlrToplevels *toplevels);

/* ext-workspace-v1: one group per output, workspaces with activate. */
MetaIpcWorkspaces * meta_ipc_workspaces_new  (MetaIpc *ipc);
void                meta_ipc_workspaces_free (MetaIpcWorkspaces *workspaces);
