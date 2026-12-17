/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Command list jobs of the V3D device layer for Vali: the SUBMIT_CL request
 * of the dispatcher, and the cleanup at device close.
 */

#ifndef V3D_VALI_SUBMIT_H
#define V3D_VALI_SUBMIT_H

#include "v3d_vali_device.h"

/**
 * DRM_IOCTL_V3D_SUBMIT_CL with struct drm_v3d_submit_cl.
 * See v3d_vali_submit.c for the rules.
 *
 * \return 0 when the service accepted the job, or -1 with errno set. On
 *         failure before the job was sent, nothing has changed.
 */
int v3d_vali_submit_cl(struct v3d_vali_device *device, void *arg);

/**
 * Let go of the completion of the newest job, for device close. A failed
 * release is logged. The caller holds the device lock, and the session is
 * still open.
 */
void v3d_vali_submit_close(struct v3d_vali_device *device);

#endif /* V3D_VALI_SUBMIT_H */
