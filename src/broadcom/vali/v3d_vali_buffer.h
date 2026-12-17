/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Buffers of the V3D device layer for Vali: the buffer requests of the
 * dispatcher, and the cleanup at device close.
 *
 * Each request function takes the locked device and the request structure
 * from drm-uapi/v3d_drm.h or drm-uapi/drm.h. It returns 0, or -1 with errno
 * set.
 */

#ifndef V3D_VALI_BUFFER_H
#define V3D_VALI_BUFFER_H

#include "v3d_vali_device.h"

/** DRM_IOCTL_V3D_CREATE_BO with struct drm_v3d_create_bo. */
int v3d_vali_buffer_create(struct v3d_vali_device *device, void *arg);

/** DRM_IOCTL_GEM_CLOSE with struct drm_gem_close. */
int v3d_vali_buffer_close(struct v3d_vali_device *device, void *arg);

/** DRM_IOCTL_V3D_MMAP_BO with struct drm_v3d_mmap_bo. */
int v3d_vali_buffer_map_offset(struct v3d_vali_device *device, void *arg);

/**
 * DRM_IOCTL_V3D_WAIT_BO with struct drm_v3d_wait_bo. See the rules of jobs
 * and waits in v3d_vali_buffer.c.
 */
int v3d_vali_buffer_wait(struct v3d_vali_device *device, void *arg);

/**
 * Close every buffer of a device, for device close. Failures are logged.
 * The caller holds the device lock, and the session is still open.
 */
void v3d_vali_buffer_close_all(struct v3d_vali_device *device);

struct v3d_vali_buffer;

/*
 * Where a buffer lies in the GPU address space, for a job submission.
 *
 * buffer: The buffer record, for v3d_vali_buffer_note_job once the job was
 *         sent. Valid while the caller holds the device lock.
 * mapping: The service reference of the GPU mapping of the buffer.
 * gpu_address: The first GPU address of the mapping.
 * size: Size of the buffer in bytes. The mapping covers exactly the
 *       addresses gpu_address to gpu_address + size - 1.
 */
struct v3d_vali_buffer_range {
   struct v3d_vali_buffer *buffer;
   struct ctt_graphicsobjectref mapping;
   uint32_t gpu_address;
   uint32_t size;
};

/**
 * Read where a buffer lies in the GPU address space.
 * The caller holds the device lock.
 *
 * \return 0, or -1 with errno ENOENT for an unknown buffer handle.
 */
int v3d_vali_buffer_gpu_range(struct v3d_vali_device *device, uint32_t handle,
                              struct v3d_vali_buffer_range *range);

/**
 * Remember that a job named the buffer. WAIT_BO then waits for every job up
 * to request_id. Request IDs grow, so the newest job that named the buffer
 * is the last one noted. Cannot fail. The caller holds the device lock.
 */
void v3d_vali_buffer_note_job(struct v3d_vali_buffer *buffer,
                              uint64_t request_id);

#endif /* V3D_VALI_BUFFER_H */
