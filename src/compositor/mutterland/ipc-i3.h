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

typedef struct _MetaIpcI3 MetaIpcI3;

/* i3/sway IPC compatibility (agents/IPC.md §14): lets workspace bars that
 * speak that protocol (waybar's sway modules, polybar's i3 module) show and
 * switch our workspaces. A subset: get_workspaces/outputs/tree/version,
 * subscribe (workspace, window), a few run_command verbs.
 * Path: $MUTTER_IPC_I3_SOCKET, else $XDG_RUNTIME_DIR/mutterland-i3-$DISPLAY.sock.
 * Returns NULL (after a warning) if the socket can't be created. */
MetaIpcI3 * meta_ipc_i3_new  (MetaIpc  *ipc,
                              gboolean  import_env);
void        meta_ipc_i3_free (MetaIpcI3 *i3);
