/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Monotonic condition variable for Vali.
 *
 * Vali has no pthreads. Its C11 condition variable is a usched condition,
 * and usched waits take a TIME_MONOTONIC deadline, the deadline callers of
 * u_cnd_monotonic_timedwait pass. The timed wait passes it on as it is.
 */

#include "cnd_monotonic.h"

#include <assert.h>
#include <errno.h>

int
u_cnd_monotonic_init(struct u_cnd_monotonic *cond)
{
   assert(cond != NULL);

   return cnd_init(&cond->cond);
}

void
u_cnd_monotonic_destroy(struct u_cnd_monotonic *cond)
{
   assert(cond != NULL);

   cnd_destroy(&cond->cond);
}

int
u_cnd_monotonic_broadcast(struct u_cnd_monotonic *cond)
{
   assert(cond != NULL);

   return cnd_broadcast(&cond->cond);
}

int
u_cnd_monotonic_signal(struct u_cnd_monotonic *cond)
{
   assert(cond != NULL);

   return cnd_signal(&cond->cond);
}

int
u_cnd_monotonic_timedwait(struct u_cnd_monotonic *cond, mtx_t *mtx,
                          const struct timespec *abs_time)
{
   assert(cond != NULL);
   assert(mtx != NULL);
   assert(abs_time != NULL);

   /* A deadline in the past times out at once. usched returns -1 with errno
    * ETIME at the deadline. The mutex is held again in both cases.
    */
   if (usched_cnd_timedwait(&cond->cond, mtx, abs_time) == 0)
      return thrd_success;
   return errno == ETIME ? thrd_timedout : thrd_error;
}

int
u_cnd_monotonic_wait(struct u_cnd_monotonic *cond, mtx_t *mtx)
{
   assert(cond != NULL);
   assert(mtx != NULL);

   return cnd_wait(&cond->cond, mtx);
}
