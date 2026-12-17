/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Request dispatcher of the V3D device layer for Vali. See v3d_vali.h for the
 * contract.
 *
 * The table below lists every request the V3D drivers send. A request with a
 * handler is connected to the graphics service. A request without one fails
 * with ENOSYS and logs the native operation it waits for. The requirement
 * numbers refer to docs/graphics-mesa-requirements.md in the Vali repository.
 */

#include "v3d_vali.h"

#include <errno.h>

#include "drm-uapi/v3d_drm.h"
#include "util/log.h"
#include "util/macros.h"
#include "v3d_vali_buffer.h"
#include "v3d_vali_convert.h"
#include "v3d_vali_param.h"
#include "v3d_vali_submit.h"

struct v3d_vali_request {
   unsigned long number;
   const char *name;
   /* Carries out the request on the locked device. NULL when the request is
    * not connected yet.
    */
   int (*handler)(struct v3d_vali_device *device, void *arg);
   /* The native operation that a request without a handler waits for. */
   const char *native_operation;
};

static const struct v3d_vali_request v3d_vali_requests[] = {
   { DRM_IOCTL_V3D_CREATE_BO, "CREATE_BO", v3d_vali_buffer_create, NULL },
   { DRM_IOCTL_GEM_CLOSE, "GEM_CLOSE", v3d_vali_buffer_close, NULL },
   { DRM_IOCTL_V3D_MMAP_BO, "MMAP_BO", v3d_vali_buffer_map_offset, NULL },
   { DRM_IOCTL_V3D_WAIT_BO, "WAIT_BO", v3d_vali_buffer_wait, NULL },
   { DRM_IOCTL_V3D_GET_PARAM, "GET_PARAM", v3d_vali_get_param, NULL },
   { DRM_IOCTL_V3D_GET_BO_OFFSET, "GET_BO_OFFSET", NULL,
     "the GPU address of an imported buffer (R11)" },
   { DRM_IOCTL_GEM_OPEN, "GEM_OPEN", NULL,
     "graphics buffer import by name (R11)" },
   { DRM_IOCTL_GEM_FLINK, "GEM_FLINK", NULL,
     "graphics buffer export by name (R11)" },
   { DRM_IOCTL_V3D_SUBMIT_CL, "SUBMIT_CL", v3d_vali_submit_cl, NULL },
   { DRM_IOCTL_V3D_SUBMIT_TFU, "SUBMIT_TFU", NULL,
     "a graphics_v3d texture formatting submission (R18)" },
   { DRM_IOCTL_V3D_SUBMIT_CSD, "SUBMIT_CSD", NULL,
     "a graphics_v3d compute submission (R19)" },
   { DRM_IOCTL_V3D_SUBMIT_CPU, "SUBMIT_CPU", NULL,
     "a graphics_v3d CPU job submission (R19)" },
   { DRM_IOCTL_V3D_PERFMON_CREATE, "PERFMON_CREATE", NULL,
     "performance counters (R19)" },
   { DRM_IOCTL_V3D_PERFMON_DESTROY, "PERFMON_DESTROY", NULL,
     "performance counters (R19)" },
   { DRM_IOCTL_V3D_PERFMON_GET_VALUES, "PERFMON_GET_VALUES", NULL,
     "performance counters (R19)" },
   { DRM_IOCTL_V3D_PERFMON_GET_COUNTER, "PERFMON_GET_COUNTER", NULL,
     "performance counters (R19)" },
   { DRM_IOCTL_V3D_PERFMON_SET_GLOBAL, "PERFMON_SET_GLOBAL", NULL,
     "performance counters (R19)" },
};

static const struct v3d_vali_request *
v3d_vali_find_request(unsigned long number)
{
   for (unsigned i = 0; i < ARRAY_SIZE(v3d_vali_requests); i++) {
      if (v3d_vali_requests[i].number == number)
         return &v3d_vali_requests[i];
   }
   return NULL;
}

int
v3d_vali_ioctl(int fd, unsigned long request, void *arg)
{
   const struct v3d_vali_request *entry;
   struct v3d_vali_device *device;
   int result;

   entry = v3d_vali_find_request(request);
   if (entry == NULL) {
      mesa_loge("v3d-vali: unknown request 0x%lx", request);
      errno = EINVAL;
      return -1;
   }

   /* A request that is not connected changes nothing, so the device handle
    * is not looked at.
    */
   if (entry->handler == NULL)
      return v3d_vali_not_available(entry->name, entry->native_operation);

   /* DRM fails with EFAULT when it cannot read the request structure. */
   if (arg == NULL) {
      errno = EFAULT;
      return -1;
   }

   device = v3d_vali_device_lock(fd);
   if (device == NULL)
      return -1;

   result = entry->handler(device, arg);
   v3d_vali_device_unlock(device);
   return result;
}
