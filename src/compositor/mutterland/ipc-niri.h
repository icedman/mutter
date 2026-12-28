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

typedef struct _MetaIpcNiri MetaIpcNiri;

/* niri IPC compatibility (agents/IPC.md, "niri compatibility socket"): lets
 * shells that speak niri's protocol find us through NIRI_SOCKET.
 * Path: $MUTTER_IPC_NIRI_SOCKET, else
 * $XDG_RUNTIME_DIR/mutterland-niri-$DISPLAY.sock.
 * Returns NULL (after a warning) if the socket can't be created. */
MetaIpcNiri * meta_ipc_niri_new  (MetaIpc  *ipc,
                                  gboolean  import_env);
void          meta_ipc_niri_free (MetaIpcNiri *niri);
