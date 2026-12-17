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

typedef struct _MetaIpcDbus MetaIpcDbus;

/* Owns org.mutterland.Compositor (override with MUTTER_IPC_DBUS_NAME) on the
 * session bus and exports /org/mutterland/Compositor. Never fatal: if the
 * name cannot be had the transport just stays idle. */
MetaIpcDbus * meta_ipc_dbus_new  (MetaIpc *ipc);
void          meta_ipc_dbus_free (MetaIpcDbus *dbus);
