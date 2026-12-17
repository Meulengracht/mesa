/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * V3D device layer for Vali.
 *
 * On Linux the V3D drivers talk to the kernel through DRM ioctls and libdrm.
 * Vali has neither. The GPU is owned by a graphics service, and clients reach
 * it through the native graphics protocol. This layer is the one place where
 * the Broadcom drivers meet that service.
 *
 * The drivers keep building the request structures from drm-uapi/v3d_drm.h.
 * Those structures are the driver's own description of a request. They do not
 * leave the process. v3d_vali_ioctl reads a structure and performs the native
 * operation that matches it.
 *
 * The integer the drivers call "fd" is a device handle from
 * v3d_vali_device_open. It is not a file handle. Sync object handles, sync
 * file handles and buffer handles from this layer are not file handles
 * either. Never pass any of them to close, dup, read or write.
 *
 * Every function follows the libdrm convention: 0 on success, or -1 with errno
 * set. v3d_vali_syncobj_wait is the one exception, as it is in libdrm: it
 * returns the negative errno value itself. A request the graphics service
 * cannot perform yet fails with ENOSYS.
 *
 * Each request follows the meaning DRM gives it. The source files list the
 * rules and where the layer differs. Each device has one lock, so requests on
 * one device run one at a time. A thread that waits in WAIT_BO or in a sync
 * object wait holds the device lock for the whole wait, so every other
 * request on that device, also a submit from another context, waits behind
 * it. So does a SUBMIT_CL that finds every job slot of the service in use
 * and waits for the newest job of the device. That is a known limit of this
 * stage.
 */

#ifndef V3D_VALI_H
#define V3D_VALI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Open a session with the V3D graphics service.
 *
 * Fails with ENODEV on Vali for now: the layer has no way yet to find the
 * process that runs the graphics service.
 *
 * \return A device handle of 0 or more, or -1 with errno set.
 */
int v3d_vali_device_open(void);

/**
 * Close a session. Buffers and sync objects that submitted jobs still use
 * stay alive inside the service until those jobs end. Sync files of the
 * device stay valid and must still be closed.
 *
 * \param fd Device handle from v3d_vali_device_open. It is gone afterwards,
 *           also when the function fails.
 */
int v3d_vali_device_close(int fd);

/**
 * Perform one DRM_IOCTL_V3D_* or DRM_IOCTL_GEM_* request.
 *
 * \param fd Device handle.
 * \param request Request number from drm-uapi/v3d_drm.h or drm-uapi/drm.h.
 * \param arg The request structure for that number. Results are written back
 *            into the same structure.
 */
int v3d_vali_ioctl(int fd, unsigned long request, void *arg);

/**
 * Map the storage of a buffer into this process.
 *
 * A buffer has one mapping in this process. Every call for the same buffer
 * returns the same address, and the mapping stays until the buffer is closed
 * with DRM_IOCTL_GEM_CLOSE.
 *
 * The mapping is used without kernel CPU access sessions (R08). The
 * caller must call v3d_vali_buffer_begin_cpu before each new use of the
 * address, see there.
 *
 * \param fd Device handle.
 * \param offset The value DRM_IOCTL_V3D_MMAP_BO returned for the buffer.
 * \param size Size of the buffer in bytes, or less.
 * \return The address, or NULL with errno set.
 */
void *v3d_vali_mmap(int fd, uint64_t offset, size_t size);

/**
 * End the use of a mapping made by v3d_vali_mmap. The mapping itself stays
 * until DRM_IOCTL_GEM_CLOSE, so only a NULL address is an error.
 */
int v3d_vali_munmap(void *address, size_t size);

/**
 * Get a buffer ready for CPU reads and writes through its mapping.
 *
 * When the service sets feature bit 3 of its device description, this only
 * checks the handle and returns at once. Every CPU mapping of a buffer is
 * then uncached, or the GPU sees the CPU cache, so no buffer needs cache
 * work, and the caller orders its CPU use and its jobs itself, as on Linux.
 *
 * Without bit 3 it waits without a deadline until every job that named the
 * buffer has ended. A buffer that no job named, or whose jobs are known to
 * have ended, is answered at once, without a call to the graphics service.
 * The GPU may not see the CPU cache then. The DMA layer cleans and
 * invalidates the CPU caches of a buffer when a job begins and ends its use
 * of the buffer, and a CPU write while a job uses the buffer can be lost at
 * that point.
 *
 * No kernel CPU access session is opened in either case (R08). The caller
 * follows two rules, with and without bit 3:
 * 1. It calls this function before it reads or writes a buffer, and again
 *    after each SUBMIT_CL that named the buffer.
 * 2. It keeps no address from an earlier call across a SUBMIT_CL that names
 *    the buffer. The mapping keeps its address. Touching the bytes again
 *    needs a new call.
 *
 * \param fd Device handle.
 * \param handle Buffer handle from DRM_IOCTL_V3D_CREATE_BO.
 * \return 0 when the CPU may use the buffer, or -1 with errno set:
 *         EINVAL for an unknown buffer handle, otherwise the error of the
 *         wait (see WAIT_BO in v3d_vali_buffer.c).
 */
int v3d_vali_buffer_begin_cpu(int fd, uint32_t handle);

/**
 * Create a sync object. A sync object names the completion of one job at a
 * time. Submitting a job with the object as its output replaces what it names.
 *
 * \param flags DRM_SYNCOBJ_CREATE_SIGNALED makes the object start as completed.
 * \param handle Receives the sync object handle.
 */
int v3d_vali_syncobj_create(int fd, uint32_t flags, uint32_t *handle);

/**
 * Destroy a sync object. Jobs that still wait on its completion keep it.
 * Fails when the service refuses to release a completion it held last. The
 * handle is gone in both cases.
 */
int v3d_vali_syncobj_destroy(int fd, uint32_t handle);

/**
 * Wait for sync objects to complete.
 *
 * \param handles Sync object handles.
 * \param count Number of handles.
 * \param timeout_nsec Absolute deadline on the monotonic clock in nanoseconds.
 *                     0 polls without waiting.
 * \param flags DRM_SYNCOBJ_WAIT_FLAGS_* values.
 * \param first_signaled Receives the index of a completed handle. May be NULL.
 * \return 0 when the wait is satisfied, or a negative errno value. -ETIME
 *         means the deadline passed. A wait without
 *         DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL on several handles answers only
 *         from what has ended already. When none has ended and the deadline
 *         has not passed, it returns -ENOSYS: the graphics contract has no
 *         wait on several completions yet.
 */
int v3d_vali_syncobj_wait(int fd, uint32_t *handles, unsigned count,
                          int64_t timeout_nsec, unsigned flags,
                          uint32_t *first_signaled);

/**
 * Take a snapshot of the completion a sync object names right now. Later
 * submissions that reuse the sync object do not change the snapshot.
 *
 * \param sync_file Receives a sync file handle that holds the snapshot.
 */
int v3d_vali_syncobj_export_sync_file(int fd, uint32_t handle, int *sync_file);

/**
 * Make a sync object name the completion a sync file handle holds. A sync
 * file that names several completions fails with ENOSYS for now (R16).
 */
int v3d_vali_syncobj_import_sync_file(int fd, uint32_t handle, int sync_file);

/**
 * Release a sync file handle. Works before and after its device is closed.
 * Fails when the service refuses to release a completion it held last. The
 * handle is gone in both cases.
 */
int v3d_vali_sync_file_close(int sync_file);

/**
 * Duplicate a sync file handle. Both handles name the same completion and
 * are released separately.
 *
 * \return The new handle, or -1 with errno set.
 */
int v3d_vali_sync_file_dup(int sync_file);

/**
 * Merge a sync file into another. Afterwards *merged completes when both
 * inputs have completed.
 *
 * \param merged In: a sync file handle, or -1 for none. Out: the merged
 *               handle. The old handle is released.
 * \param sync_file The handle to add. It stays with the caller. Both must
 *                  come from the same device.
 */
int v3d_vali_sync_file_merge(int *merged, int sync_file);

/**
 * Import a buffer another process or device shared.
 *
 * \param shared_buffer The handle the buffer was shared with.
 * \param handle Receives the buffer handle on this device.
 */
int v3d_vali_buffer_import(int fd, int shared_buffer, uint32_t *handle);

/**
 * Share a buffer with another process or device.
 *
 * \param shared_buffer Receives the handle to pass on.
 */
int v3d_vali_buffer_export(int fd, uint32_t handle, int *shared_buffer);

#ifdef __cplusplus
}
#endif

#endif /* V3D_VALI_H */
