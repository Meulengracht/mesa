/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Sync objects of the V3D device layer for Vali.
 *
 * The layer follows the meaning DRM gives sync objects (drm-uapi/drm.h and
 * drivers/gpu/drm/drm_syncobj.c in Linux), with a completion of the graphics
 * service where DRM has a fence:
 *
 * 1. Create: DRM_SYNCOBJ_CREATE_SIGNALED is the only flag. Without it the
 *    sync object has no fence (EMPTY). With it, it holds a signaled fence
 *    (SIGNALED). Other flags fail with EINVAL.
 * 2. Destroy: an unknown handle fails with EINVAL. A job that waits on the
 *    completion keeps it in the service. Only the local name goes. When the
 *    sync object was the last holder of its completion and the service
 *    refuses to release it, destroy fails with that error. The handle is
 *    gone anyway, as with close(2).
 * 3. Wait: the deadline is an absolute monotonic time. A time that is 0 or
 *    has passed means "answer now". Every handle is checked before any wait
 *    starts: an unknown handle fails with ENOENT, and an EMPTY sync object
 *    fails with EINVAL unless DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT is set.
 *    No handles at all succeeds at once. WAIT_ALL waits until every sync
 *    object is signaled. Without it the wait ends when one is signaled, and
 *    first_signaled gets its index. With WAIT_ALL first_signaled is not
 *    written ("only valid when not waiting all", drm.h). A wait that runs out of time returns -ETIME. A job
 *    that ended with a failure has ended, so its sync object is signaled: DRM
 *    reports no fence error from a wait either. WAIT_DEADLINE is a hint about
 *    when the caller needs the result. This layer has no use for it. Other
 *    flags, including WAIT_AVAILABLE, fail with EINVAL.
 * 4. Export to a sync file: an unknown handle fails with ENOENT, an EMPTY
 *    sync object with EINVAL. The sync file names the completion the sync
 *    object names at that moment. Later changes to the sync object do not
 *    change the sync file. v3d_pipe_flush relies on this snapshot.
 * 5. Import from a sync file: an unknown sync object fails with ENOENT, an
 *    unknown sync file with EINVAL. The sync object then names what the sync
 *    file names, and lets go of what it named before. The import has then
 *    happened, so a failed release of the old completion is only logged.
 * 6. Input of a submission: see v3d_vali_syncobj_read_dependency.
 * 7. Output of a submission: the sync object names the completion of the
 *    new job, and lets go of what it named before. The submission reads its
 *    inputs first, so a sync object that is both input and output makes the
 *    job wait for the earlier completion, never for itself.
 *
 * Differences from DRM, because a sync object here names at most one
 * completion, and each device has one lock:
 * - Importing a sync file that names more than one completion fails with
 *   ENOSYS. DRM would combine them into one fence.
 * - WAIT_FOR_SUBMIT on an EMPTY sync object fails with ENOSYS. Only a
 *   submission can give it a completion, and none can happen during the
 *   wait, because the wait holds the device lock.
 * - A sync file of another device fails import with EINVAL. Completions
 *   belong to one session, and the service has no sharing between sessions.
 * - A wait without WAIT_ALL on several sync objects answers only from what
 *   has ended already. When none has ended and the deadline has not passed,
 *   it fails with ENOSYS. The graphics contract has no wait on several
 *   completions. The V3D gallium driver waits on one sync object at a time.
 */

#include "v3d_vali_sync.h"

#include <errno.h>
#include <stdlib.h>

#include "drm-uapi/drm.h"
#include "util/log.h"
#include "v3d_vali.h"
#include "v3d_vali_convert.h"

/* The wait flags the layer accepts. See rule 3 above. */
#define V3D_VALI_SYNCOBJ_WAIT_FLAGS                                     \
   (DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL | DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT | \
    DRM_SYNCOBJ_WAIT_FLAGS_WAIT_DEADLINE)

enum v3d_vali_syncobj_state {
   /* Names nothing and is not signaled. DRM: the sync object has no fence. */
   V3D_VALI_SYNCOBJ_EMPTY,
   /* Names nothing and is signaled. DRM: a fence that has signaled. */
   V3D_VALI_SYNCOBJ_SIGNALED,
   /* Names one completion of the service. */
   V3D_VALI_SYNCOBJ_COMPLETION,
};

/*
 * state: What the sync object names.
 * completion: The completion in state COMPLETION, otherwise NULL. The sync
 *             object is one holder of it.
 */
struct v3d_vali_syncobj {
   enum v3d_vali_syncobj_state state;
   struct v3d_vali_completion *completion;
};

/*
 * Make a sync object name something new and let go of what it named.
 * completion must already count this sync object as a holder.
 * The caller holds the device lock.
 * Returns 0, or -1 with errno set when the old completion could not be
 * released in the service. The sync object names the new one either way.
 */
static int
v3d_vali_syncobj_replace(struct v3d_vali_device *device,
                         struct v3d_vali_syncobj *syncobj,
                         enum v3d_vali_syncobj_state state,
                         struct v3d_vali_completion *completion)
{
   struct v3d_vali_completion *previous = syncobj->completion;

   syncobj->state = state;
   syncobj->completion = completion;
   if (previous == NULL)
      return 0;
   return v3d_vali_completion_drop(device, previous);
}

/*
 * Replace what a sync object names, for a request whose own work is done by
 * then. A failed release of the old completion is logged. The completion
 * then stays in the service until the session closes.
 */
static void
v3d_vali_syncobj_replace_logged(struct v3d_vali_device *device,
                                struct v3d_vali_syncobj *syncobj,
                                enum v3d_vali_syncobj_state state,
                                struct v3d_vali_completion *completion)
{
   if (v3d_vali_syncobj_replace(device, syncobj, state, completion) != 0) {
      mesa_loge("v3d-vali: the completion a sync object named before was not "
                "released (errno %d)", errno);
   }
}

int
v3d_vali_syncobj_create(int fd, uint32_t flags, uint32_t *handle)
{
   struct v3d_vali_device *device;
   struct v3d_vali_syncobj *syncobj;
   uint32_t new_handle;

   if (handle == NULL || (flags & ~DRM_SYNCOBJ_CREATE_SIGNALED) != 0) {
      errno = EINVAL;
      return -1;
   }

   device = v3d_vali_device_lock(fd);
   if (device == NULL)
      return -1;

   syncobj = calloc(1, sizeof(*syncobj));
   if (syncobj == NULL) {
      v3d_vali_device_unlock(device);
      errno = ENOMEM;
      return -1;
   }
   syncobj->state = (flags & DRM_SYNCOBJ_CREATE_SIGNALED) != 0 ?
                    V3D_VALI_SYNCOBJ_SIGNALED : V3D_VALI_SYNCOBJ_EMPTY;

   new_handle = v3d_vali_handles_add(&device->syncobjs, syncobj);
   v3d_vali_device_unlock(device);
   if (new_handle == 0) {
      mesa_loge("v3d-vali: no sync object handle left (errno %d)", errno);
      free(syncobj);
      return -1;
   }

   *handle = new_handle;
   return 0;
}

/*
 * Let go of what a sync object names and free it. The caller holds the device lock.
 * Returns 0, or -1 with errno set when its completion could not be released.
 */
static int
v3d_vali_syncobj_free(struct v3d_vali_device *device,
                      struct v3d_vali_syncobj *syncobj)
{
   int result;
   int error;

   result = v3d_vali_syncobj_replace(device, syncobj, V3D_VALI_SYNCOBJ_EMPTY,
                                     NULL);
   error = errno;
   free(syncobj);
   errno = error;
   return result;
}

int
v3d_vali_syncobj_destroy(int fd, uint32_t handle)
{
   struct v3d_vali_device *device;
   struct v3d_vali_syncobj *syncobj;
   int result;

   device = v3d_vali_device_lock(fd);
   if (device == NULL)
      return -1;

   syncobj = v3d_vali_handles_remove(&device->syncobjs, handle);
   if (syncobj == NULL) {
      v3d_vali_device_unlock(device);
      errno = EINVAL;
      return -1;
   }

   result = v3d_vali_syncobj_free(device, syncobj);
   v3d_vali_device_unlock(device);
   return result;
}

void
v3d_vali_syncobj_destroy_all(struct v3d_vali_device *device)
{
   struct v3d_vali_syncobj *syncobj;

   while ((syncobj = v3d_vali_handles_remove_any(&device->syncobjs)) != NULL) {
      if (v3d_vali_syncobj_free(device, syncobj) != 0)
         mesa_loge("v3d-vali: a completion was not released at device close");
   }
}

/*
 * Check every handle of a wait before the wait starts, as DRM does.
 * Returns 0, or a negative errno value. See rule 3 at the top of this file.
 */
static int
v3d_vali_syncobj_check_wait(struct v3d_vali_device *device,
                            const uint32_t *handles, unsigned count,
                            unsigned flags)
{
   for (unsigned i = 0; i < count; i++) {
      struct v3d_vali_syncobj *syncobj =
         v3d_vali_handles_find(&device->syncobjs, handles[i]);

      if (syncobj == NULL)
         return -ENOENT;

      if (syncobj->state != V3D_VALI_SYNCOBJ_EMPTY)
         continue;

      if ((flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT) == 0)
         return -EINVAL;

      v3d_vali_not_available("a wait for a future submission",
                             "a wait that does not hold the device lock");
      return -ENOSYS;
   }
   return 0;
}

/*
 * Ask whether one sync object is signaled by the deadline.
 * The caller holds the device lock, and the sync object is not EMPTY.
 * Returns 0 when it is signaled, -ETIME when the deadline passed first, or
 * another negative errno value.
 */
static int
v3d_vali_syncobj_wait_one(struct v3d_vali_device *device, uint32_t handle,
                          uint64_t deadline)
{
   struct v3d_vali_syncobj *syncobj =
      v3d_vali_handles_find(&device->syncobjs, handle);
   oserr_t result;

   if (syncobj->state == V3D_VALI_SYNCOBJ_SIGNALED)
      return 0;

   if (v3d_vali_service_wait_completion(&device->session,
                                        &syncobj->completion->reference,
                                        deadline, &result) != 0)
      return -errno;

   if (result != OS_EOK) {
      mesa_logd("v3d-vali: a job ended with status %u, its sync object is "
                "signaled", (unsigned)result);
   }
   return 0;
}

/* Wait until every sync object is signaled. Returns 0 or a negative errno. */
static int
v3d_vali_syncobj_wait_all(struct v3d_vali_device *device,
                          const uint32_t *handles, unsigned count,
                          uint64_t deadline)
{
   /* The deadline is absolute, so each wait uses what is left of it. */
   for (unsigned i = 0; i < count; i++) {
      int result = v3d_vali_syncobj_wait_one(device, handles[i], deadline);

      if (result != 0)
         return result;
   }
   return 0;
}

/*
 * Wait until one sync object is signaled. Returns 0 with *index set to the
 * first signaled sync object in handle order, or a negative errno value.
 *
 * One sync object is waited for with the deadline. For several, the contract
 * has no wait on several completions, so this only answers from what has
 * ended already. See the differences from DRM at the top of this file.
 */
static int
v3d_vali_syncobj_wait_any(struct v3d_vali_device *device,
                          const uint32_t *handles, unsigned count,
                          uint64_t deadline, unsigned *index)
{
   int result;

   if (count == 1) {
      *index = 0;
      return v3d_vali_syncobj_wait_one(device, handles[0], deadline);
   }

   for (unsigned i = 0; i < count; i++) {
      result = v3d_vali_syncobj_wait_one(device, handles[i], 0);
      if (result != -ETIME) {
         *index = i;
         return result;
      }
   }

   if (deadline == 0)
      return -ETIME;

   v3d_vali_not_available("a wait for any of several sync objects",
                          "a wait on several completions in the graphics "
                          "contract");
   return -ENOSYS;
}

int
v3d_vali_syncobj_wait(int fd, uint32_t *handles, unsigned count,
                      int64_t timeout_nsec, unsigned flags,
                      uint32_t *first_signaled)
{
   struct v3d_vali_device *device;
   uint64_t deadline;
   unsigned index = 0;
   int result;

   if ((flags & ~V3D_VALI_SYNCOBJ_WAIT_FLAGS) != 0)
      return -EINVAL;
   if (count == 0)
      return 0;
   if (handles == NULL)
      return -EINVAL;

   device = v3d_vali_device_lock(fd);
   if (device == NULL)
      return -errno;

   result = v3d_vali_syncobj_check_wait(device, handles, count, flags);
   if (result == 0 && v3d_vali_deadline_at(timeout_nsec, &deadline) != 0)
      result = -errno;

   if (result == 0) {
      if ((flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL) != 0) {
         result = v3d_vali_syncobj_wait_all(device, handles, count, deadline);
      } else {
         result = v3d_vali_syncobj_wait_any(device, handles, count, deadline,
                                            &index);
         if (result == 0 && first_signaled != NULL)
            *first_signaled = index;
      }
   }

   v3d_vali_device_unlock(device);
   return result;
}

int
v3d_vali_syncobj_export_sync_file(int fd, uint32_t handle, int *sync_file)
{
   struct v3d_vali_device *device;
   struct v3d_vali_syncobj *syncobj;
   uint32_t count;
   int new_file;

   if (sync_file == NULL) {
      errno = EINVAL;
      return -1;
   }

   device = v3d_vali_device_lock(fd);
   if (device == NULL)
      return -1;

   syncobj = v3d_vali_handles_find(&device->syncobjs, handle);
   if (syncobj == NULL || syncobj->state == V3D_VALI_SYNCOBJ_EMPTY) {
      v3d_vali_device_unlock(device);
      errno = syncobj == NULL ? ENOENT : EINVAL;
      return -1;
   }

   /* The sync file names the completion itself, not the sync object. That
    * makes it a snapshot: replacing the completion of the sync object later
    * leaves the sync file as it is.
    */
   count = syncobj->state == V3D_VALI_SYNCOBJ_COMPLETION ? 1 : 0;
   v3d_vali_process_lock();
   new_file = v3d_vali_sync_file_create_locked(device, &syncobj->completion,
                                               count);
   v3d_vali_process_unlock();
   v3d_vali_device_unlock(device);
   if (new_file < 0) {
      mesa_loge("v3d-vali: exporting a sync file failed (errno %d)", errno);
      return -1;
   }

   *sync_file = new_file;
   return 0;
}

/*
 * Take what a sync file names for a sync object of the same device, as one
 * more holder. The caller holds the device lock and the process lock.
 * Returns 0 with *state and *completion set, or -1 with errno set.
 */
static int
v3d_vali_syncobj_take_sync_file_locked(struct v3d_vali_device *device,
                                       int sync_file,
                                       enum v3d_vali_syncobj_state *state,
                                       struct v3d_vali_completion **completion)
{
   struct v3d_vali_sync_file *file = v3d_vali_sync_file_find_locked(sync_file);

   if (file == NULL || file->device != device) {
      errno = EINVAL;
      return -1;
   }

   if (file->count > 1) {
      return v3d_vali_not_available("importing a sync file of several jobs",
                                    "a submission that waits for several "
                                    "completions (R16)");
   }

   if (file->count == 0) {
      *state = V3D_VALI_SYNCOBJ_SIGNALED;
      *completion = NULL;
      return 0;
   }

   v3d_vali_completion_add_holder_locked(file->completions[0]);
   *state = V3D_VALI_SYNCOBJ_COMPLETION;
   *completion = file->completions[0];
   return 0;
}

int
v3d_vali_syncobj_import_sync_file(int fd, uint32_t handle, int sync_file)
{
   struct v3d_vali_device *device;
   struct v3d_vali_syncobj *syncobj;
   struct v3d_vali_completion *completion;
   enum v3d_vali_syncobj_state state;
   int result;

   device = v3d_vali_device_lock(fd);
   if (device == NULL)
      return -1;

   syncobj = v3d_vali_handles_find(&device->syncobjs, handle);
   if (syncobj == NULL) {
      v3d_vali_device_unlock(device);
      errno = ENOENT;
      return -1;
   }

   v3d_vali_process_lock();
   result = v3d_vali_syncobj_take_sync_file_locked(device, sync_file, &state,
                                                   &completion);
   v3d_vali_process_unlock();
   if (result == 0)
      v3d_vali_syncobj_replace_logged(device, syncobj, state, completion);

   v3d_vali_device_unlock(device);
   return result;
}

int
v3d_vali_syncobj_set_completion(int fd, uint32_t handle,
                                const struct ctt_graphicsobjectref *completion)
{
   struct v3d_vali_device *device;
   struct v3d_vali_syncobj *syncobj;
   struct v3d_vali_completion *record;

   if (completion == NULL || completion->Type != CTT_GRAPHICSOBJECTTYPE_COMPLETION) {
      errno = EINVAL;
      return -1;
   }

   device = v3d_vali_device_lock(fd);
   if (device == NULL)
      return -1;

   syncobj = v3d_vali_handles_find(&device->syncobjs, handle);
   if (syncobj == NULL) {
      v3d_vali_device_unlock(device);
      errno = ENOENT;
      return -1;
   }

   v3d_vali_process_lock();
   record = v3d_vali_completion_hold_locked(device, completion, NULL);
   v3d_vali_process_unlock();
   if (record == NULL) {
      v3d_vali_device_unlock(device);
      return -1;
   }

   v3d_vali_syncobj_replace_logged(device, syncobj, V3D_VALI_SYNCOBJ_COMPLETION,
                                   record);
   v3d_vali_device_unlock(device);
   return 0;
}

int
v3d_vali_syncobj_read_dependency(struct v3d_vali_device *device,
                                 uint32_t handle,
                                 struct ctt_graphicsobjectref *completion,
                                 uint32_t *count)
{
   struct v3d_vali_syncobj *syncobj =
      v3d_vali_handles_find(&device->syncobjs, handle);

   *count = 0;
   if (syncobj == NULL) {
      if (handle != 0)
         mesa_logd("v3d-vali: input sync object %u does not exist, the job "
                   "does not wait for it", handle);
      return 0;
   }

   if (syncobj->state == V3D_VALI_SYNCOBJ_EMPTY) {
      mesa_loge("v3d-vali: input sync object %u has no fence", handle);
      errno = EINVAL;
      return -1;
   }

   /* A SIGNALED sync object adds nothing. */
   if (syncobj->state == V3D_VALI_SYNCOBJ_COMPLETION) {
      *completion = syncobj->completion->reference;
      *count = 1;
   }
   return 0;
}

int
v3d_vali_syncobj_give_completion(struct v3d_vali_device *device,
                                 uint32_t handle,
                                 struct v3d_vali_completion *completion)
{
   struct v3d_vali_syncobj *syncobj =
      v3d_vali_handles_find(&device->syncobjs, handle);

   if (syncobj == NULL) {
      errno = ENOENT;
      return -1;
   }

   v3d_vali_process_lock();
   v3d_vali_completion_add_holder_locked(completion);
   v3d_vali_process_unlock();
   v3d_vali_syncobj_replace_logged(device, syncobj, V3D_VALI_SYNCOBJ_COMPLETION,
                                   completion);
   return 0;
}
