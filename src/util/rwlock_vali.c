/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Read/write lock for Vali.
 *
 * Vali has no shared lock, so one recursive mutex stands in for it. Readers
 * exclude each other, which is correct but allows less parallel work. The
 * mutex is recursive because a thread may take a read lock it already holds.
 *
 * Every function returns 0 on success and a nonzero value on failure, as the
 * pthread based version does.
 */

#include "rwlock.h"

int u_rwlock_init(struct u_rwlock *rwlock)
{
   return mtx_init(&rwlock->rwlock, mtx_plain | mtx_recursive) == thrd_success ? 0 : -1;
}

int u_rwlock_destroy(struct u_rwlock *rwlock)
{
   mtx_destroy(&rwlock->rwlock);
   return 0;
}

int u_rwlock_rdlock(struct u_rwlock *rwlock)
{
   return mtx_lock(&rwlock->rwlock) == thrd_success ? 0 : -1;
}

int u_rwlock_rdunlock(struct u_rwlock *rwlock)
{
   return mtx_unlock(&rwlock->rwlock) == thrd_success ? 0 : -1;
}

int u_rwlock_wrlock(struct u_rwlock *rwlock)
{
   return mtx_lock(&rwlock->rwlock) == thrd_success ? 0 : -1;
}

int u_rwlock_wrunlock(struct u_rwlock *rwlock)
{
   return mtx_unlock(&rwlock->rwlock) == thrd_success ? 0 : -1;
}
