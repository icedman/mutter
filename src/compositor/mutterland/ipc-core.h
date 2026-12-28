/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

/*
 * Transport-independent IPC core (agents/IPC.md). Owns the state snapshot,
 * the event serial, the method handlers and the error set. Transports (D-Bus
 * today, a JSON socket later) only marshal: they call meta_ipc_call() /
 * meta_ipc_get_property() and forward the events delivered to their listener.
 *
 * All values are GVariants following the schema in IPC.md §3.
 */

#pragma once

#include <gio/gio.h>

#include "meta/meta-plugin.h"

#define META_IPC_VERSION 1

typedef enum
{
  META_IPC_ERROR_NOT_FOUND,
  META_IPC_ERROR_INVALID_ARGS,
  META_IPC_ERROR_DISABLED,
  META_IPC_ERROR_NOT_FLOATING,
  META_IPC_ERROR_DENIED,
  META_IPC_ERROR_FAILED,
} MetaIpcError;

#define META_IPC_ERROR meta_ipc_error_quark ()
GQuark meta_ipc_error_quark (void);

typedef struct _MetaIpc MetaIpc;

/* @params is a tuple whose first element is the uint64 serial; it matches the
 * signal signature in the D-Bus interface. Valid only during the call. */
typedef void (* MetaIpcEventFunc) (MetaIpc    *ipc,
                                   const char *name,
                                   GVariant   *params,
                                   gpointer    user_data);

/* Reads the "ipc" config block and starts the enabled transports. Returns
 * NULL if none is enabled. */
MetaIpc * meta_ipc_new  (MetaPlugin *plugin);
void      meta_ipc_free (MetaIpc *ipc);

/* "ipc.import_env": may socket variables go to the activation environment? */
gboolean  meta_ipc_get_import_env (MetaIpc *ipc);

guint     meta_ipc_add_listener    (MetaIpc          *ipc,
                                    MetaIpcEventFunc  func,
                                    gpointer          user_data);
void      meta_ipc_remove_listener (MetaIpc          *ipc,
                                    guint             id);

/* Runs @method with @params (a tuple, NULL for "()"). Returns the result
 * tuple (floating) or NULL with @error set from META_IPC_ERROR. The argument
 * type is validated here, so transports need not. */
GVariant * meta_ipc_call (MetaIpc     *ipc,
                          const char  *method,
                          GVariant    *params,
                          GError     **error);

MetaPlugin * meta_ipc_get_plugin (MetaIpc *ipc);

/* Argument signature of @method (e.g. "(su)"), NULL if unknown. */
const char * meta_ipc_method_signature (const char *method);

/* Short error name ("NotFound", ...) for @error; "Failed" for foreign errors
 * (malformed arguments, etc. are reported as "InvalidArgs" by the core). */
const char * meta_ipc_error_name (const GError *error);

/* Floating value, or NULL if @name is not a property. */
GVariant * meta_ipc_get_property (MetaIpc    *ipc,
                                  const char *name);
