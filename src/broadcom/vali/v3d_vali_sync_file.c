/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Sync files of the V3D device layer for Vali. See v3d_vali_sync.h.
 *
 * On Linux a sync file is a file descriptor, and the driver closes,
 * duplicates and merges it through libc and libsync. The layer follows what
 * those calls mean:
 *
 * 1. Close: an unknown handle fails with EBADF, as close does. The sync file
 *    can be closed before or after its device. When it is the last holder of
 *    a completion, the completion is released in the service, if the device
 *    is still open. After the device closed, the service released it already.
 *    When the service refuses a release, close fails with that error. The
 *    handle is gone anyway, as with close(2).
 * 2. Duplicate: an unknown handle fails with EBADF, as dup does. The new
 *    handle names the same completions and is closed on its own.
 * 3. Merge (sync_accumulate in util/libsync.h): with *merged at -1 the result
 *    is a duplicate of sync_file. Otherwise the result names the completions
 *    of both, each once, and the old *merged handle is closed. On failure
 *    *merged keeps its old value. An unknown handle fails with EBADF.
 *
 * Differences from Linux:
 * - Merging sync files of two devices fails with EINVAL. Completions belong
 *   to one session, and the service has no sharing between sessions (R16).
 * - A sync file names at most V3D_VALI_SYNC_FILE_MAX_COMPLETIONS completions.
 *   A merge past that fails with ENOSPC.
 *
 * The sync file table belongs to the process lock. Nothing in this file
 * waits for the service under that lock. Only close calls the service, after
 * the sync file has left the table and the process lock is dropped.
 */

#include "v3d_vali_sync.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "util/log.h"
#include "v3d_vali.h"

/* All sync files of the process. Process lock. */
static struct v3d_vali_handle_table v3d_vali_sync_files;

int
v3d_vali_sync_file_create_locked(struct v3d_vali_device *device,
                                 struct v3d_vali_completion *const *completions,
                                 uint32_t count)
{
   struct v3d_vali_sync_file *file;
   uint32_t handle;

   file = calloc(1, sizeof(*file));
   if (file == NULL) {
      errno = ENOMEM;
      return -1;
   }

   handle = v3d_vali_handles_add(&v3d_vali_sync_files, file);
   if (handle == 0) {
      free(file);
      return -1;
   }

   /* Nothing below can fail, so the holders and the device reference are
    * only taken once the sync file has its handle.
    */
   file->device = device;
   file->count = count;
   for (uint32_t i = 0; i < count; i++) {
      file->completions[i] = completions[i];
      v3d_vali_completion_add_holder_locked(completions[i]);
   }
   v3d_vali_device_add_reference_locked(device);
   return (int)handle;
}

struct v3d_vali_sync_file *
v3d_vali_sync_file_find_locked(int sync_file)
{
   return v3d_vali_handles_find(&v3d_vali_sync_files, (uint32_t)sync_file);
}

int
v3d_vali_sync_file_close(int sync_file)
{
   struct v3d_vali_completion *last[V3D_VALI_SYNC_FILE_MAX_COMPLETIONS];
   struct v3d_vali_sync_file *file;
   struct v3d_vali_device *device;
   uint32_t last_count = 0;
   int error = 0;

   /* Take the sync file out of the table and drop its holders. The
    * completions it held last are released below, without the process lock.
    */
   v3d_vali_process_lock();
   file = v3d_vali_handles_remove(&v3d_vali_sync_files, (uint32_t)sync_file);
   if (file != NULL) {
      for (uint32_t i = 0; i < file->count; i++) {
         if (v3d_vali_completion_drop_holder_locked(file->completions[i]))
            last[last_count++] = file->completions[i];
      }
   }
   v3d_vali_process_unlock();

   if (file == NULL) {
      errno = EBADF;
      return -1;
   }

   device = file->device;
   free(file);

   if (last_count > 0) {
      mtx_lock(&device->lock);
      for (uint32_t i = 0; i < last_count; i++) {
         if (v3d_vali_completion_release(device, last[i]) != 0 && error == 0)
            error = errno;
      }
      mtx_unlock(&device->lock);
   }

   /* This may free a device that was closed before its last sync file. */
   v3d_vali_device_drop_reference(device);
   if (error != 0) {
      errno = error;
      return -1;
   }
   return 0;
}

int
v3d_vali_sync_file_dup(int sync_file)
{
   struct v3d_vali_sync_file *file;
   int new_file;

   v3d_vali_process_lock();
   file = v3d_vali_sync_file_find_locked(sync_file);
   if (file == NULL) {
      v3d_vali_process_unlock();
      errno = EBADF;
      return -1;
   }

   new_file = v3d_vali_sync_file_create_locked(file->device, file->completions,
                                               file->count);
   v3d_vali_process_unlock();
   if (new_file < 0)
      mesa_loge("v3d-vali: duplicating a sync file failed (errno %d)", errno);
   return new_file;
}

/* Returns true when a sync file names the completion. */
static bool
v3d_vali_sync_file_names(const struct v3d_vali_sync_file *file,
                         const struct v3d_vali_completion *completion)
{
   for (uint32_t i = 0; i < file->count; i++) {
      if (file->completions[i] == completion)
         return true;
   }
   return false;
}

/*
 * Make a new sync file that names the completions of both files, each once.
 * The caller holds the process lock.
 * Returns the new handle, or -1 with errno set.
 */
static int
v3d_vali_sync_file_union_locked(const struct v3d_vali_sync_file *first,
                                const struct v3d_vali_sync_file *second)
{
   struct v3d_vali_completion *completions[V3D_VALI_SYNC_FILE_MAX_COMPLETIONS];
   uint32_t count = first->count;

   if (first->device != second->device) {
      errno = EINVAL;
      return -1;
   }

   memcpy(completions, first->completions, count * sizeof(completions[0]));
   for (uint32_t i = 0; i < second->count; i++) {
      if (v3d_vali_sync_file_names(first, second->completions[i]))
         continue;

      if (count == V3D_VALI_SYNC_FILE_MAX_COMPLETIONS) {
         errno = ENOSPC;
         return -1;
      }
      completions[count++] = second->completions[i];
   }

   return v3d_vali_sync_file_create_locked(first->device, completions, count);
}

int
v3d_vali_sync_file_merge(int *merged, int sync_file)
{
   struct v3d_vali_sync_file *file;
   struct v3d_vali_sync_file *previous = NULL;
   int old_file;
   int new_file;

   if (merged == NULL) {
      errno = EINVAL;
      return -1;
   }

   old_file = *merged;
   v3d_vali_process_lock();
   file = v3d_vali_sync_file_find_locked(sync_file);
   if (old_file >= 0)
      previous = v3d_vali_sync_file_find_locked(old_file);

   if (file == NULL || (old_file >= 0 && previous == NULL)) {
      v3d_vali_process_unlock();
      errno = EBADF;
      return -1;
   }

   if (previous == NULL) {
      new_file = v3d_vali_sync_file_create_locked(file->device,
                                                  file->completions,
                                                  file->count);
   } else {
      new_file = v3d_vali_sync_file_union_locked(previous, file);
   }
   v3d_vali_process_unlock();

   if (new_file < 0) {
      mesa_loge("v3d-vali: merging sync files failed (errno %d)", errno);
      return -1;
   }

   /* The new sync file holds every completion of the old one, so closing
    * the old one releases nothing in the service.
    */
   if (old_file >= 0 && v3d_vali_sync_file_close(old_file) != 0) {
      mesa_loge("v3d-vali: closing the merged sync file failed (errno %d)",
                errno);
   }
   *merged = new_file;
   return 0;
}
