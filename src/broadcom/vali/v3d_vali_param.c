/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * GPU parameters of the V3D device layer for Vali. See v3d_vali_param.h.
 *
 * DRM_IOCTL_V3D_GET_PARAM answers one question about the GPU. The answers
 * come from graphics_v3d.describe_gpu: seven identity registers, and a set
 * of feature bits that tell what the service implements. The first question
 * that needs them asks the service, and the device keeps the answer. The
 * registers and the features do not change while the service runs.
 *
 * The rules, as in v3d_get_param_ioctl of the V3D kernel driver:
 * 1. pad must be 0, otherwise EINVAL.
 * 2. A parameter this file does not know fails with EINVAL, before the
 *    service is asked. So does a register question with a value that is not
 *    0, see rule 4.
 * 3. Every known parameter needs the GPU description. A service without the
 *    V3D extension answers describe_gpu with ENOTSUPPORTED, so the request
 *    fails with EOPNOTSUPP. A service that cannot run command lists (feature
 *    bit 0 clear) fails it with ENODEV: the driver could draw nothing.
 * 4. The seven register parameters (UIFCFG to CORE0_IDENT2) answer the
 *    register as the GPU reports it. As on Linux, value must be 0 on input,
 *    otherwise EINVAL.
 *
 * The other parameters, and why each answer keeps the driver correct:
 * 5. SUPPORTS_TFU, SUPPORTS_CSD, SUPPORTS_CACHE_FLUSH, SUPPORTS_PERFMON,
 *    SUPPORTS_MULTISYNC_EXT, SUPPORTS_CPU_QUEUE and SUPPORTS_SUPER_PAGES
 *    answer 1 only when the service sets the feature bit and this layer
 *    serves the requests behind it. The layer serves none of them yet:
 *    SUBMIT_TFU, SUBMIT_CSD, SUBMIT_CPU and the PERFMON requests have no
 *    handler, and SUBMIT_CL refuses the cache flush flag and the extension
 *    flag. So all seven answer 0, also when a service sets the bit. With 0
 *    the driver (v3d_screen_create) leaves generate_mipmap, compute, shader
 *    storage in fragment shaders, performance queries, the multisync
 *    extension and time queries off, and never sends those requests.
 * 6. MAX_PERF_COUNTERS answers 0, because performance counters are not
 *    served. v3d_get_device_info keeps it as max_perfcnt. With 0,
 *    v3d_perfcntrs_init describes the counters from Mesa's own table and
 *    never sends PERFMON_GET_COUNTER. A failure would give the driver the
 *    same 0, but the parameter exists, so it is answered.
 * 7. GLOBAL_RESET_COUNTER and CONTEXT_RESET_COUNTER fail with EINVAL, as on
 *    a kernel that has no reset counters. Reset counters are not served
 *    (feature bit 8). v3d_get_device_info then clears has_reset_counter, and
 *    the driver offers no device reset status. Answering 0 instead would
 *    make the driver report "no reset" for a reset it cannot see.
 * 8. Feature bit 9 (session jobs) answers no parameter. SUBMIT_CL reads it:
 *    with the bit set it sends session jobs, see v3d_vali_submit.c. The
 *    first SUBMIT_CL asks describe_gpu itself when no GET_PARAM did.
 */

#include "v3d_vali_param.h"

#include <errno.h>

#include "drm-uapi/v3d_drm.h"
#include "util/log.h"

/*
 * Feature bits of graphics_v3d.describe_gpu (GraphicsV3dInfo.Features in
 * protocols/contracts/graphics_v3d.gr). A set bit means the service
 * implements the feature.
 */
#define V3D_VALI_GPU_FEATURE_COMMAND_LISTS  (UINT64_C(1) << 0)
#define V3D_VALI_GPU_FEATURE_TFU            (UINT64_C(1) << 1)
#define V3D_VALI_GPU_FEATURE_CSD            (UINT64_C(1) << 2)
#define V3D_VALI_GPU_FEATURE_CACHE_FLUSH    (UINT64_C(1) << 3)
#define V3D_VALI_GPU_FEATURE_PERFMON        (UINT64_C(1) << 4)
#define V3D_VALI_GPU_FEATURE_MULTISYNC      (UINT64_C(1) << 5)
#define V3D_VALI_GPU_FEATURE_CPU_QUEUE      (UINT64_C(1) << 6)
#define V3D_VALI_GPU_FEATURE_SUPER_PAGES    (UINT64_C(1) << 7)
/* Bit 8 is the reset counters. They have no SUPPORTS question, see rule 7. */
/* Bit 9: submit_cl takes session jobs. No DRM parameter asks for it, see
 * rule 8.
 */
#define V3D_VALI_GPU_FEATURE_SESSION_JOBS   (UINT64_C(1) << 9)

/*
 * The features this layer serves. A feature counts as supported only when
 * the service sets its bit and the bit is in this set. See rule 5.
 */
#define V3D_VALI_SERVED_GPU_FEATURES \
   (V3D_VALI_GPU_FEATURE_COMMAND_LISTS | V3D_VALI_GPU_FEATURE_SESSION_JOBS)

/*
 * Ask the service which GPU it drives, once for each device. The answer is
 * kept only when it is usable, so a failure is asked again next time.
 * Returns 0, or -1 with errno set.
 */
int
v3d_vali_param_read_gpu(struct v3d_vali_device *device)
{
   struct ctt_graphicsv3dinfo info;

   if (device->gpu_state == V3D_VALI_GPU_DESCRIBED)
      return 0;

   if (v3d_vali_service_describe_gpu(&device->session, &info) != 0) {
      mesa_loge("v3d-vali: the graphics service did not describe its V3D GPU "
                "(errno %d)", errno);
      return -1;
   }

   if ((info.Features & V3D_VALI_GPU_FEATURE_COMMAND_LISTS) == 0) {
      mesa_loge("v3d-vali: the graphics service cannot run V3D command lists "
                "(features 0x%llx)", (unsigned long long)info.Features);
      errno = ENODEV;
      return -1;
   }

   if ((info.Features & ~V3D_VALI_SERVED_GPU_FEATURES) != 0) {
      mesa_logd("v3d-vali: the graphics service offers V3D features 0x%llx "
                "that this layer does not serve yet",
                (unsigned long long)(info.Features &
                                     ~V3D_VALI_SERVED_GPU_FEATURES));
   }

   device->gpu = info;
   device->gpu_state = V3D_VALI_GPU_DESCRIBED;
   return 0;
}

bool
v3d_vali_param_session_jobs(const struct v3d_vali_device *device)
{
   return (device->gpu.Features & V3D_VALI_GPU_FEATURE_SESSION_JOBS) != 0;
}

/*
 * Rule 4: one of the seven identity registers. The caller checked that
 * get->param is one of the seven.
 */
static int
v3d_vali_param_register(struct v3d_vali_device *device,
                        struct drm_v3d_get_param *get)
{
   /* Where each register parameter finds its value in the description. */
   const uint32_t *registers[] = {
      [DRM_V3D_PARAM_V3D_UIFCFG] = &device->gpu.UifConfig,
      [DRM_V3D_PARAM_V3D_HUB_IDENT1] = &device->gpu.HubIdent1,
      [DRM_V3D_PARAM_V3D_HUB_IDENT2] = &device->gpu.HubIdent2,
      [DRM_V3D_PARAM_V3D_HUB_IDENT3] = &device->gpu.HubIdent3,
      [DRM_V3D_PARAM_V3D_CORE0_IDENT0] = &device->gpu.Core0Ident0,
      [DRM_V3D_PARAM_V3D_CORE0_IDENT1] = &device->gpu.Core0Ident1,
      [DRM_V3D_PARAM_V3D_CORE0_IDENT2] = &device->gpu.Core0Ident2,
   };

   if (get->value != 0) {
      errno = EINVAL;
      return -1;
   }

   if (v3d_vali_param_read_gpu(device) != 0)
      return -1;

   get->value = *registers[get->param];
   return 0;
}

/* Rule 5: 1 when the service and this layer both support the feature. */
static int
v3d_vali_param_feature(struct v3d_vali_device *device,
                       struct drm_v3d_get_param *get, uint64_t feature)
{
   if (v3d_vali_param_read_gpu(device) != 0)
      return -1;

   get->value =
      (device->gpu.Features & V3D_VALI_SERVED_GPU_FEATURES & feature) != 0;
   return 0;
}

/* Rule 6: no performance counters. */
static int
v3d_vali_param_counters(struct v3d_vali_device *device,
                        struct drm_v3d_get_param *get)
{
   if (v3d_vali_param_read_gpu(device) != 0)
      return -1;

   get->value = 0;
   return 0;
}

/* Rule 7: no reset counters. */
static int
v3d_vali_param_reset_counter(struct v3d_vali_device *device)
{
   if (v3d_vali_param_read_gpu(device) != 0)
      return -1;

   mesa_logd("v3d-vali: GPU reset counters are not served yet");
   errno = EINVAL;
   return -1;
}

int
v3d_vali_get_param(struct v3d_vali_device *device, void *arg)
{
   struct drm_v3d_get_param *get = arg;

   if (get->pad != 0) {
      errno = EINVAL;
      return -1;
   }

   switch (get->param) {
   case DRM_V3D_PARAM_V3D_UIFCFG:
   case DRM_V3D_PARAM_V3D_HUB_IDENT1:
   case DRM_V3D_PARAM_V3D_HUB_IDENT2:
   case DRM_V3D_PARAM_V3D_HUB_IDENT3:
   case DRM_V3D_PARAM_V3D_CORE0_IDENT0:
   case DRM_V3D_PARAM_V3D_CORE0_IDENT1:
   case DRM_V3D_PARAM_V3D_CORE0_IDENT2:
      return v3d_vali_param_register(device, get);
   case DRM_V3D_PARAM_SUPPORTS_TFU:
      return v3d_vali_param_feature(device, get, V3D_VALI_GPU_FEATURE_TFU);
   case DRM_V3D_PARAM_SUPPORTS_CSD:
      return v3d_vali_param_feature(device, get, V3D_VALI_GPU_FEATURE_CSD);
   case DRM_V3D_PARAM_SUPPORTS_CACHE_FLUSH:
      return v3d_vali_param_feature(device, get,
                                    V3D_VALI_GPU_FEATURE_CACHE_FLUSH);
   case DRM_V3D_PARAM_SUPPORTS_PERFMON:
      return v3d_vali_param_feature(device, get, V3D_VALI_GPU_FEATURE_PERFMON);
   case DRM_V3D_PARAM_SUPPORTS_MULTISYNC_EXT:
      return v3d_vali_param_feature(device, get,
                                    V3D_VALI_GPU_FEATURE_MULTISYNC);
   case DRM_V3D_PARAM_SUPPORTS_CPU_QUEUE:
      return v3d_vali_param_feature(device, get,
                                    V3D_VALI_GPU_FEATURE_CPU_QUEUE);
   case DRM_V3D_PARAM_SUPPORTS_SUPER_PAGES:
      return v3d_vali_param_feature(device, get,
                                    V3D_VALI_GPU_FEATURE_SUPER_PAGES);
   case DRM_V3D_PARAM_MAX_PERF_COUNTERS:
      return v3d_vali_param_counters(device, get);
   case DRM_V3D_PARAM_GLOBAL_RESET_COUNTER:
   case DRM_V3D_PARAM_CONTEXT_RESET_COUNTER:
      return v3d_vali_param_reset_counter(device);
   default:
      mesa_logd("v3d-vali: unknown GPU parameter %u", get->param);
      errno = EINVAL;
      return -1;
   }
}
