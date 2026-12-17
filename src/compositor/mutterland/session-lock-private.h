/*
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 */

#pragma once

#include "compositor/mutterland/session-lock.h"

/* logind integration for the session lock (session-lock-logind.c). */

typedef struct _MetaSessionLockLogind MetaSessionLockLogind;

MetaSessionLockLogind * meta_session_lock_logind_new  (MetaSessionLock *lock,
                                                       MetaPlugin      *plugin);
void                    meta_session_lock_logind_free (MetaSessionLockLogind *logind);

/* The lock reached (TRUE) or left (FALSE) the locked state. */
void                    meta_session_lock_logind_set_locked (MetaSessionLockLogind *logind,
                                                             gboolean               locked);
