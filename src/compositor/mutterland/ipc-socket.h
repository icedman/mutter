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

typedef struct _MetaIpcSocket MetaIpcSocket;

/* Newline-delimited JSON over a Unix socket (agents/IPC.md §10): a thin
 * adapter over the same core as the D-Bus transport. Path:
 * $MUTTER_IPC_SOCKET, else $XDG_RUNTIME_DIR/mutterland-$WAYLAND_DISPLAY.sock.
 * Returns NULL (after a warning) if the socket can't be created. */
MetaIpcSocket * meta_ipc_socket_new  (MetaIpc  *ipc,
                                        gboolean  import_env);
void            meta_ipc_socket_free (MetaIpcSocket *socket);
