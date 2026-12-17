/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * GPU parameters of the V3D device layer for Vali: the GET_PARAM request of
 * the dispatcher.
 */

#ifndef V3D_VALI_PARAM_H
#define V3D_VALI_PARAM_H

#include <stdbool.h>

#include "v3d_vali_device.h"

/**
 * DRM_IOCTL_V3D_GET_PARAM with struct drm_v3d_get_param.
 * See v3d_vali_param.c for the answer to each parameter.
 *
 * \return 0, or -1 with errno set.
 */
int v3d_vali_get_param(struct v3d_vali_device *device, void *arg);

/**
 * Ask the service which GPU it drives, once for each device, and keep the
 * answer. GET_PARAM and the first SUBMIT_CL both need it. A failure is asked
 * again next time. The caller holds the device lock.
 *
 * \return 0, or -1 with errno set: EOPNOTSUPP without the V3D extension,
 *         ENODEV for a service that cannot run command lists.
 */
int v3d_vali_param_read_gpu(struct v3d_vali_device *device);

/**
 * Whether the service takes session jobs: a SUBMIT_CL without an access list
 * that counts as using every buffer of the device (feature bit 9 of
 * describe_gpu). Valid after v3d_vali_param_read_gpu succeeded.
 */
bool v3d_vali_param_session_jobs(const struct v3d_vali_device *device);

#endif /* V3D_VALI_PARAM_H */
