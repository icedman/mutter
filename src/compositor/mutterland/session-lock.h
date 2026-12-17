/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#pragma once

#include "meta/meta-plugin.h"

typedef struct _MetaSessionLock MetaSessionLock;

MetaSessionLock * meta_session_lock_new  (MetaPlugin      *plugin);
void              meta_session_lock_free (MetaSessionLock *lock);

/* TRUE while the session is locked (or a lock is orphaned). */
gboolean          meta_session_lock_is_locked (MetaSessionLock *lock);

/*
 * TRUE while the session is locked, for whichever instance exists. Lets the
 * rest of the plugin (commands, IPC, keybindings, layer-shell focus) gate
 * itself without holding on to the MetaSessionLock.
 */
gboolean          meta_session_lock_is_active (void);
