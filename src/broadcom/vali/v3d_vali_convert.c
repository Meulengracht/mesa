/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Error and time conversion of the V3D device layer for Vali.
 * See v3d_vali_convert.h.
 */

#include "v3d_vali_convert.h"

#include <errno.h>

#include "c11/time.h"
#include "util/log.h"

#define V3D_VALI_NSEC_PER_SEC UINT64_C(1000000000)

int
v3d_vali_errno_from_status(oserr_t status)
{
   switch (status) {
   case OS_EOK:
      return 0;
   case OS_EEXISTS:
      return EEXIST;
   case OS_ENOENT:
      return ENOENT;
   case OS_EINVALPARAMS:
      return EINVAL;
   case OS_EPERMISSIONS:
      return EACCES;
   case OS_ETIMEOUT:
      /* DRM reports a wait that ran out of time as ETIME, and the drivers
       * compare against that value.
       */
      return ETIME;
   case OS_EINTERRUPTED:
      return EINTR;
   case OS_ENOTSUPPORTED:
      return EOPNOTSUPP;
   case OS_EOOM:
      return ENOMEM;
   case OS_EBUSY:
      return EBUSY;
   case OS_ECANCELLED:
      return ECANCELED;
   case OS_EINPROGRESS:
      return EINPROGRESS;
   case OS_EOVERFLOW:
      return EOVERFLOW;
   case OS_EBUFFER:
      return ENOBUFS;
   case OS_EPROTOCOL:
      return EPROTO;
   case OS_ECONNREFUSED:
      return ECONNREFUSED;
   case OS_ECONNABORTED:
      return ECONNABORTED;
   case OS_EHOSTUNREACHABLE:
      return EHOSTUNREACH;
   case OS_ENOTCONNECTED:
      return ENOTCONN;
   default:
      /* Unknown errors, device faults and partial results. */
      return EIO;
   }
}

/*
 * Mesa's timespec_get wrapper reads TIME_MONOTONIC from the C library. On
 * Vali that is OSGetTime with OSTimeSource_MONOTONIC, the clock the graphics
 * contract names for deadlines.
 */
int
v3d_vali_monotonic_now(uint64_t *now)
{
   struct timespec time;
   uint64_t seconds;
   uint64_t nanoseconds;

   if (timespec_get(&time, TIME_MONOTONIC) != TIME_MONOTONIC) {
      mesa_loge("v3d-vali: the monotonic clock cannot be read");
      errno = EIO;
      return -1;
   }

   if (time.tv_sec < 0 || time.tv_nsec < 0 ||
       (uint64_t)time.tv_nsec >= V3D_VALI_NSEC_PER_SEC) {
      mesa_loge("v3d-vali: the monotonic clock gave an invalid time");
      errno = EIO;
      return -1;
   }

   seconds = (uint64_t)time.tv_sec;
   nanoseconds = (uint64_t)time.tv_nsec;
   if (seconds > (UINT64_MAX - nanoseconds) / V3D_VALI_NSEC_PER_SEC) {
      mesa_loge("v3d-vali: the monotonic clock is past the 64-bit range");
      errno = EOVERFLOW;
      return -1;
   }

   *now = seconds * V3D_VALI_NSEC_PER_SEC + nanoseconds;
   return 0;
}

int
v3d_vali_deadline_after(uint64_t timeout_ns, uint64_t *deadline)
{
   uint64_t now;

   /* Zero must stay zero. A deadline of "now" would wait for the next
    * progress call of the service, and a poll must not wait at all.
    */
   if (timeout_ns == 0) {
      *deadline = 0;
      return 0;
   }

   if (v3d_vali_monotonic_now(&now) != 0)
      return -1;

   /* now + timeout_ns would reach the largest value or wrap around. */
   if (timeout_ns >= V3D_VALI_NO_DEADLINE - now) {
      *deadline = V3D_VALI_NO_DEADLINE;
      return 0;
   }

   *deadline = now + timeout_ns;
   return 0;
}

int
v3d_vali_deadline_at(int64_t time_ns, uint64_t *deadline)
{
   uint64_t now;

   if (time_ns <= 0) {
      *deadline = 0;
      return 0;
   }

   if (v3d_vali_monotonic_now(&now) != 0)
      return -1;

   *deadline = (uint64_t)time_ns <= now ? 0 : (uint64_t)time_ns;
   return 0;
}

int
v3d_vali_not_available(const char *operation, const char *native_operation)
{
   mesa_logd("v3d-vali: %s is not available yet, it needs %s",
             operation, native_operation);
   errno = ENOSYS;
   return -1;
}
