/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Completions, sync objects and sync files of the V3D device layer for Vali.
 *
 * A completion is the service's reference to the end of one accepted job. It
 * never changes meaning: it always names that one job.
 *
 * A sync object names at most one completion, or nothing. Its handle belongs
 * to one device. A later submission can make it name another completion.
 *
 * A sync file names a fixed set of completions of one device. An empty set
 * means "already signaled". Its handle belongs to the process, as a file
 * handle would. It can outlive the device it came from.
 *
 * Each sync object and each sync file that names a completion is a holder of
 * it. The layer keeps one completion record for each completion it holds,
 * also when several holders name it. When the last holder lets go, the layer
 * releases the completion in the service. This is
 * v3d_vali_completion_release.
 */

#ifndef V3D_VALI_SYNC_H
#define V3D_VALI_SYNC_H

#include <stdbool.h>
#include <stdint.h>

#include "util/list.h"
#include "v3d_vali_device.h"

/*
 * The largest number of completions one sync file can name. It is the
 * largest number of dependencies the graphics service accepts for one job
 * (GRAPHICS_MAX_JOB_DEPENDENCIES), so that a later submit path can pass the
 * completions of a sync file to a job as its dependencies. SUBMIT_CL takes
 * its dependencies from sync objects, which name at most one completion.
 */
#define V3D_VALI_SYNC_FILE_MAX_COMPLETIONS 16

/*
 * The layer's record of one completion of a device.
 *
 * link: Entry in the completion list of the device. Process lock.
 * reference: The service reference of the completion.
 * holders: Sync objects and sync files that name it. Process lock.
 */
struct v3d_vali_completion {
   struct list_head link;
   struct ctt_graphicsobjectref reference;
   uint32_t holders;
};

/*
 * A sync file. See the top of this file.
 *
 * device: The device of the completions. The sync file holds a reference to
 *         it, so it stays valid after the device is closed.
 * count: Number of completions. 0 means the sync file is signaled.
 * completions: The completions, each named once. The sync file is one holder
 *              of each of them.
 */
struct v3d_vali_sync_file {
   struct v3d_vali_device *device;
   uint32_t count;
   struct v3d_vali_completion *completions[V3D_VALI_SYNC_FILE_MAX_COMPLETIONS];
};

/**
 * Add a holder to the record of a completion. The record is made when the
 * device has none for this completion yet. The caller holds the process lock.
 *
 * \param spare A record the caller allocated beforehand, or NULL. When a new
 *              record is needed, this one is used instead of a new
 *              allocation, and *spare is set to NULL. A caller that must not
 *              fail at this point passes one. An unused spare stays with the
 *              caller.
 * \return The record, or NULL with errno ENOMEM. Never NULL with a spare.
 */
struct v3d_vali_completion *
v3d_vali_completion_hold_locked(struct v3d_vali_device *device,
                                const struct ctt_graphicsobjectref *reference,
                                struct v3d_vali_completion **spare);

/** Add a holder to a record that has one already. The caller holds the process lock. */
void v3d_vali_completion_add_holder_locked(struct v3d_vali_completion *completion);

/**
 * Drop a holder. The caller holds the process lock.
 *
 * \return true when that was the last holder. The record has then left the
 *         device list, and the caller must call v3d_vali_completion_release
 *         for it after dropping the process lock.
 */
bool v3d_vali_completion_drop_holder_locked(struct v3d_vali_completion *completion);

/**
 * Release a completion that has no holders left, and free its record. The
 * completion is released in the service while the device holds its session.
 * After the device closed, the service has released it already.
 * The caller holds the device lock, and not the process lock.
 *
 * \return 0, or -1 with errno set when the service refused the release. The
 *         record is freed in both cases.
 */
int v3d_vali_completion_release(struct v3d_vali_device *device,
                                struct v3d_vali_completion *completion);

/**
 * Drop a holder, and release the completion when that was the last holder.
 * The caller holds the device lock, and not the process lock.
 *
 * \return 0, or -1 with errno set as v3d_vali_completion_release does.
 */
int v3d_vali_completion_drop(struct v3d_vali_device *device,
                             struct v3d_vali_completion *completion);

/**
 * Destroy every sync object of a device, for device close.
 * The caller holds the device lock.
 */
void v3d_vali_syncobj_destroy_all(struct v3d_vali_device *device);

/**
 * Read what a submission must wait for when it names a sync object as its
 * input, as the V3D kernel driver does (v3d_job_init in v3d_submit.c):
 * - Handle 0 and handles that name no sync object add nothing. Linux looks
 *   the handle up, gets ENOENT and leaves it out on purpose.
 * - A signaled sync object adds nothing.
 * - A sync object that names a completion adds that completion.
 * - A sync object without a fence fails with EINVAL, as
 *   drm_syncobj_find_fence does without WAIT_FOR_SUBMIT.
 * The caller holds the device lock.
 *
 * \param completion Receives the completion when *count is 1.
 * \param count Receives 0 or 1.
 * \return 0, or -1 with errno EINVAL.
 */
int v3d_vali_syncobj_read_dependency(struct v3d_vali_device *device,
                                     uint32_t handle,
                                     struct ctt_graphicsobjectref *completion,
                                     uint32_t *count);

/**
 * Make a sync object name a completion record of the device, as the output
 * of a submission. The sync object becomes one more holder of the record,
 * and lets go of what it named before. A failed release of that is logged.
 * The caller holds the device lock, and the record has at least one holder.
 *
 * \return 0, or -1 with errno ENOENT when the handle names no sync object.
 */
int v3d_vali_syncobj_give_completion(struct v3d_vali_device *device,
                                     uint32_t handle,
                                     struct v3d_vali_completion *completion);

/**
 * Make a sync file that names the given completions. Each of them gets the
 * new sync file as a holder, and the sync file holds a device reference.
 * The caller holds the process lock.
 *
 * \param completions count completions of the device, each named once.
 * \return The sync file handle, or -1 with errno ENOMEM or EMFILE.
 */
int v3d_vali_sync_file_create_locked(struct v3d_vali_device *device,
                                     struct v3d_vali_completion *const *completions,
                                     uint32_t count);

/**
 * Find a sync file. The caller holds the process lock.
 *
 * \return The sync file, or NULL when the handle names none.
 */
struct v3d_vali_sync_file *v3d_vali_sync_file_find_locked(int sync_file);

#endif /* V3D_VALI_SYNC_H */
