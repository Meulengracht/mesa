/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Buffers of the V3D device layer for Vali.
 *
 * One driver buffer (a GEM handle on Linux) takes up to three things:
 *
 * 1. A buffer in the graphics service (create_buffer). Its storage is zeroed.
 * 2. A GPU mapping of that buffer (create_mapping). Its address is what
 *    DRM_IOCTL_V3D_CREATE_BO returns as offset. It stays the same until the
 *    buffer is closed, so the driver can write it into command lists.
 * 3. A client view, for the driver's own reads and writes. MMAP_BO asks the
 *    service for the view token (export_buffer_view). v3d_vali_mmap attaches
 *    the token and maps it with libos (SHMAttachToken, SHMMap).
 *
 * The buffer record keeps the stage of each of these. v3d_vali_buffer_give_back
 * gives back what the stages say was taken, in the reverse order. Every path
 * that drops a buffer uses it: a create that fails half way, GEM_CLOSE, and
 * device close.
 *
 * Each buffer has one view and one local mapping. A second MMAP_BO or
 * v3d_vali_mmap reuses them, and v3d_vali_munmap leaves them in place. The
 * mapping goes away with GEM_CLOSE.
 *
 * CPU use of the mapping (R08). The driver calls v3d_vali_buffer_begin_cpu
 * (through v3d_device_begin_cpu_access in v3d_bo_map_unsynchronized) before
 * it touches a buffer, and gets its pointer again after a SUBMIT_CL that
 * named the buffer. What begin does depends on feature bit 3 of the device
 * description, which the device reads once at open (device->view_rule). The
 * layer makes no kernel CPU access calls (SHMAccessBeginCpu,
 * SHMAccessEndCpu) in either case.
 *
 * Without bit 3 the GPU may not see the CPU cache while the buffers are
 * cached for the CPU. The DMA layer then cleans and invalidates the CPU
 * caches of a buffer when a job begins and ends its use of the buffer, so a
 * CPU write made while a job uses the buffer can be lost. Begin therefore
 * waits for every job that named the buffer (rule 10). That keeps the
 * driver's own reads and writes apart from its jobs without the access
 * calls. The kernel cannot check it.
 *
 * With bit 3 no buffer needs cache work: the GPU sees the CPU cache, or every
 * CPU mapping of a buffer is uncached, as on both Raspberry Pis. Begin then
 * returns at once (rule 11). The driver keeps the order between its CPU use
 * and its jobs itself, as on Linux, where nothing waits here either: it waits
 * with WAIT_BO or a sync object before it reads what a job wrote.
 *
 * Barriers. A store to uncached memory may wait in the write buffer of the
 * CPU core for a while. So the layer makes a store barrier right before it
 * sends a job, and a read barrier after it learns that a job ended and
 * before the driver reads what the job wrote. Both run on the core of the
 * thread that calls the layer, with and without bit 3. See
 * v3d_vali_barrier_before_job and v3d_vali_barrier_after_job in
 * v3d_vali_service.c.
 *
 * Jobs and waits. The rules of WAIT_BO:
 *
 * 4. Each buffer remembers the request ID of the newest job that named it
 *    (last_request_id), 0 when no job did. SUBMIT_CL notes it on every named
 *    buffer once the service accepted the job, in both job forms. It also
 *    notes it after a submission that failed in the transport, because the
 *    service may have accepted that job (rule 13 of v3d_vali_submit.c). A
 *    new buffer starts at 0, also when it gets the slot of a closed one.
 * 5. The device remembers the request ID up to which every job is known to
 *    have ended (ended_request_id). WAIT_BO raises it after each wait that
 *    succeeded.
 * 6. WAIT_BO answers at once, without asking the service, for a buffer that
 *    no job named or whose newest job is at or below ended_request_id.
 * 7. Otherwise it asks graphics.wait_jobs for the buffer's request ID and the
 *    deadline. That waits only for the jobs up to that ID, not for later
 *    jobs that do not name the buffer. With a session job every job uses
 *    every buffer as far as the service can tell, so asking the service
 *    about the buffer (wait_buffer) would wait for all later jobs too, and
 *    the driver's buffer cache would never find a free buffer while the GPU
 *    is busy. The layer sees every job of its device, so it can ask about
 *    the right one. Jobs that a client sends to the session behind the
 *    layer are not seen.
 * 8. wait_jobs answers EINVAL for a request ID above that of the newest job
 *    the service accepted. That happens only for a submission that failed in
 *    the transport and was not accepted. Every earlier job that named the
 *    buffer has a lower request ID, so WAIT_BO asks again one ID lower, and
 *    so on. The device holds its lock, so no job is sent meanwhile.
 * 9. The answers are those of the V3D kernel driver: ETIME when the deadline
 *    passes first, EINVAL for an unknown handle or pad, and the error of the
 *    service otherwise. A call that fails in the transport twice fails with
 *    EIO and leaves ended_request_id as it was.
 * 10. Without feature bit 3, v3d_vali_buffer_begin_cpu waits as WAIT_BO
 *     does with no timeout: answered at once by rule 6, otherwise
 *     graphics.wait_jobs by rules 7 and 8 without a deadline. It fails with
 *     EINVAL for an unknown handle, and with the error of the wait
 *     otherwise.
 * 11. With feature bit 3, v3d_vali_buffer_begin_cpu fails with EINVAL for an
 *     unknown handle and otherwise returns 0 at once. It asks the service
 *     nothing, also while a job that named the buffer is pending. WAIT_BO
 *     and the sync object waits keep rules 4 to 9 with and without the bit.
 *     They give the order GL asks for, which has nothing to do with the CPU
 *     cache.
 */

#include "v3d_vali_buffer.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>

#include <os/shm.h>

#include "drm-uapi/v3d_drm.h"
#include "util/log.h"
#include "v3d_vali.h"
#include "v3d_vali_convert.h"

/*
 * V3D GPU addresses are 32 bits wide. A whole mapping must lie below this
 * limit, and address 0 is never valid: "various HW units treat 0 specially"
 * (struct drm_v3d_create_bo).
 */
#define V3D_VALI_GPU_ADDRESS_LIMIT (UINT64_C(1) << 32)

/* What the buffer holds in the service. */
enum v3d_vali_buffer_stage {
   V3D_VALI_BUFFER_NOTHING,
   /* The buffer exists in the service. */
   V3D_VALI_BUFFER_CREATED,
   /* The buffer and its GPU mapping exist in the service. */
   V3D_VALI_BUFFER_GPU_MAPPED,
};

/* How far the client view of the buffer got. */
enum v3d_vali_view_stage {
   V3D_VALI_VIEW_NONE,
   /* The service gave a view token. Nothing is attached in this process. The
    * token is revoked when the buffer is released in the service.
    */
   V3D_VALI_VIEW_EXPORTED,
   /* The token is attached and mapped in this process. */
   V3D_VALI_VIEW_MAPPED,
};

/*
 * One driver buffer. See the top of this file.
 *
 * size: Size the driver asked for, in bytes.
 * stage, buffer, mapping: What the service holds, and the references.
 * gpu_address: First GPU address of the mapping. Valid from stage GPU_MAPPED.
 * view: How far the client view got.
 * token: The view token. Valid from view stage EXPORTED.
 * attachment, bytes: The local attachment and its mapping. Valid in view
 *                    stage MAPPED. The mapping covers the whole token range.
 * last_request_id: Request ID of the newest job that named the buffer, 0 when
 *                  none did. See rule 4.
 */
struct v3d_vali_buffer {
   uint32_t size;
   enum v3d_vali_buffer_stage stage;
   struct ctt_graphicsobjectref buffer;
   struct ctt_graphicsobjectref mapping;
   uint32_t gpu_address;
   enum v3d_vali_view_stage view;
   GrantToken_t token;
   OSHandle_t attachment;
   void *bytes;
   uint64_t last_request_id;
};

/* The whole mapping must lie below 4 GiB, start above 0 and cover the buffer. */
static bool
v3d_vali_gpu_range_fits(const struct ctt_graphicsmappinginfo *info,
                        uint32_t size)
{
   return info->Address != 0 && info->Address < V3D_VALI_GPU_ADDRESS_LIMIT &&
          info->Length >= size &&
          info->Length <= V3D_VALI_GPU_ADDRESS_LIMIT - info->Address;
}

/*
 * Give back what the buffer holds, in the reverse order it was taken.
 * Every step is tried, also after one failed.
 * Returns 0, or -1 with errno set from the first failure.
 */
static int
v3d_vali_buffer_give_back(struct v3d_vali_device *device,
                          struct v3d_vali_buffer *buffer)
{
   oserr_t status;
   int error = 0;

   if (buffer->view == V3D_VALI_VIEW_MAPPED) {
      /* Release unmaps the local mapping and drops the attachment. */
      status = SHMRelease(&buffer->attachment);
      if (status != OS_EOK) {
         mesa_loge("v3d-vali: releasing a buffer attachment failed (status %u)",
                   (unsigned)status);
         error = v3d_vali_errno_from_status(status);
      }
      buffer->bytes = NULL;
   }
   buffer->view = V3D_VALI_VIEW_NONE;

   if (buffer->stage == V3D_VALI_BUFFER_GPU_MAPPED) {
      if (v3d_vali_service_release_mapping(&device->session,
                                           &buffer->mapping) != 0) {
         mesa_loge("v3d-vali: releasing a GPU mapping failed (errno %d)", errno);
         if (error == 0)
            error = errno;
      }
      buffer->stage = V3D_VALI_BUFFER_CREATED;
   }

   if (buffer->stage == V3D_VALI_BUFFER_CREATED) {
      if (v3d_vali_service_release_buffer(&device->session,
                                          &buffer->buffer) != 0) {
         mesa_loge("v3d-vali: releasing a buffer failed (errno %d)", errno);
         if (error == 0)
            error = errno;
      }
      buffer->stage = V3D_VALI_BUFFER_NOTHING;
   }

   if (error != 0) {
      errno = error;
      return -1;
   }
   return 0;
}

/*
 * Take the buffer and its GPU mapping from the service. Each create uses the
 * next creation ID of its kind, and a create that is repeated after a lost
 * reply uses the same ID (see v3d_vali_service.h). The stage records what
 * was taken, also on failure.
 * Returns 0, or -1 with errno set.
 */
static int
v3d_vali_buffer_take(struct v3d_vali_device *device,
                     struct v3d_vali_buffer *buffer)
{
   struct ctt_graphicsmappinginfo info;

   device->last_buffer_id++;
   if (v3d_vali_service_create_buffer(&device->session, device->last_buffer_id,
                                      buffer->size, &buffer->buffer) != 0) {
      mesa_loge("v3d-vali: creating a buffer of %u bytes failed (errno %d)",
                buffer->size, errno);
      return -1;
   }
   buffer->stage = V3D_VALI_BUFFER_CREATED;

   device->last_mapping_id++;
   if (v3d_vali_service_create_mapping(&device->session, device->last_mapping_id,
                                       &buffer->buffer, &buffer->mapping,
                                       &info) != 0) {
      mesa_loge("v3d-vali: mapping a buffer for the GPU failed (errno %d)", errno);
      return -1;
   }
   buffer->stage = V3D_VALI_BUFFER_GPU_MAPPED;

   if (!v3d_vali_gpu_range_fits(&info, buffer->size)) {
      mesa_loge("v3d-vali: the GPU mapping at 0x%llx with %llu bytes does not "
                "fit the 32-bit V3D address space",
                (unsigned long long)info.Address,
                (unsigned long long)info.Length);
      errno = EOVERFLOW;
      return -1;
   }
   buffer->gpu_address = (uint32_t)info.Address;
   return 0;
}

/* Undo a buffer that never got a handle. Keeps the errno of the failure. */
static void
v3d_vali_buffer_abort_create(struct v3d_vali_device *device,
                             struct v3d_vali_buffer *buffer)
{
   int error = errno;

   if (v3d_vali_buffer_give_back(device, buffer) != 0)
      mesa_loge("v3d-vali: undoing a failed buffer create failed too");
   free(buffer);
   errno = error;
}

int
v3d_vali_buffer_create(struct v3d_vali_device *device, void *arg)
{
   struct drm_v3d_create_bo *create = arg;
   struct v3d_vali_buffer *buffer;
   uint32_t handle;

   /* The V3D kernel driver has no create flags yet and refuses all of them. */
   if (create->flags != 0 || create->size == 0) {
      errno = EINVAL;
      return -1;
   }

   buffer = calloc(1, sizeof(*buffer));
   if (buffer == NULL) {
      errno = ENOMEM;
      return -1;
   }
   buffer->size = create->size;

   if (v3d_vali_buffer_take(device, buffer) != 0) {
      v3d_vali_buffer_abort_create(device, buffer);
      return -1;
   }

   handle = v3d_vali_handles_add(&device->buffers, buffer);
   if (handle == 0) {
      mesa_loge("v3d-vali: no buffer handle left (errno %d)", errno);
      v3d_vali_buffer_abort_create(device, buffer);
      return -1;
   }

   create->handle = handle;
   create->offset = buffer->gpu_address;
   return 0;
}

int
v3d_vali_buffer_close(struct v3d_vali_device *device, void *arg)
{
   struct drm_gem_close *close = arg;
   struct v3d_vali_buffer *buffer;
   int result;
   int error;

   /* DRM answers EINVAL for a handle it does not know. */
   buffer = v3d_vali_handles_remove(&device->buffers, close->handle);
   if (buffer == NULL) {
      errno = EINVAL;
      return -1;
   }

   /* The handle is gone whatever the service answers, as with close(2). */
   result = v3d_vali_buffer_give_back(device, buffer);
   error = errno;
   free(buffer);
   errno = error;
   return result;
}

void
v3d_vali_buffer_close_all(struct v3d_vali_device *device)
{
   struct v3d_vali_buffer *buffer;

   while ((buffer = v3d_vali_handles_remove_any(&device->buffers)) != NULL) {
      if (v3d_vali_buffer_give_back(device, buffer) != 0)
         mesa_loge("v3d-vali: a buffer was not given back at device close");
      free(buffer);
   }
}

/*
 * Ask the service for the view token of a buffer and check it.
 * Returns 0, or -1 with errno set. The view stage changes only on success.
 */
static int
v3d_vali_buffer_export_view(struct v3d_vali_device *device,
                            struct v3d_vali_buffer *buffer)
{
   uint64_t size;

   if (v3d_vali_service_export_view(&device->session, &buffer->buffer,
                                    &buffer->token, &size) != 0) {
      mesa_loge("v3d-vali: the service gave no view of a buffer (errno %d)",
                errno);
      return -1;
   }

   /* The token covers whole pages, so it can be longer than the buffer. */
   if (size != buffer->size ||
       buffer->token.Options.Data.SHM.Length < buffer->size) {
      mesa_loge("v3d-vali: the view of a %u byte buffer has size %llu and "
                "length %llu", buffer->size, (unsigned long long)size,
                (unsigned long long)buffer->token.Options.Data.SHM.Length);
      errno = EPROTO;
      return -1;
   }

   buffer->view = V3D_VALI_VIEW_EXPORTED;
   return 0;
}

int
v3d_vali_buffer_map_offset(struct v3d_vali_device *device, void *arg)
{
   struct drm_v3d_mmap_bo *map = arg;
   struct v3d_vali_buffer *buffer;

   /* Rules of the V3D kernel driver: no flags, ENOENT for an unknown handle. */
   if (map->flags != 0) {
      errno = EINVAL;
      return -1;
   }

   buffer = v3d_vali_handles_find(&device->buffers, map->handle);
   if (buffer == NULL) {
      errno = ENOENT;
      return -1;
   }

   if (buffer->view == V3D_VALI_VIEW_NONE &&
       v3d_vali_buffer_export_view(device, buffer) != 0)
      return -1;

   /* The offset v3d_vali_mmap takes is the buffer handle. */
   map->offset = map->handle;
   return 0;
}

/*
 * Attach the view token and map the whole token range for reads and writes.
 * Returns 0, or -1 with errno set. The view stage changes only on success.
 */
static int
v3d_vali_buffer_map_view(struct v3d_vali_buffer *buffer)
{
   oserr_t status;
   int error;

   status = SHMAttachToken(&buffer->token, &buffer->attachment);
   if (status != OS_EOK) {
      mesa_loge("v3d-vali: attaching a buffer view failed (status %u)",
                (unsigned)status);
      errno = v3d_vali_errno_from_status(status);
      return -1;
   }

   status = SHMMap(&buffer->attachment, 0, buffer->token.Options.Data.SHM.Length,
                   SHM_ACCESS_READ | SHM_ACCESS_WRITE);
   if (status != OS_EOK) {
      mesa_loge("v3d-vali: mapping a buffer view failed (status %u)",
                (unsigned)status);
      error = v3d_vali_errno_from_status(status);
      status = SHMRelease(&buffer->attachment);
      if (status != OS_EOK) {
         mesa_loge("v3d-vali: releasing the unmapped attachment failed "
                   "(status %u)", (unsigned)status);
      }
      errno = error;
      return -1;
   }

   buffer->bytes = SHMBuffer(&buffer->attachment);
   buffer->view = V3D_VALI_VIEW_MAPPED;
   return 0;
}

void *
v3d_vali_mmap(int fd, uint64_t offset, size_t size)
{
   struct v3d_vali_device *device;
   struct v3d_vali_buffer *buffer = NULL;
   void *bytes;

   device = v3d_vali_device_lock(fd);
   if (device == NULL)
      return NULL;

   if (offset <= UINT32_MAX)
      buffer = v3d_vali_handles_find(&device->buffers, (uint32_t)offset);

   /* The offset must come from MMAP_BO, which exports the view. */
   if (buffer == NULL || buffer->view == V3D_VALI_VIEW_NONE || size == 0 ||
       size > buffer->size) {
      v3d_vali_device_unlock(device);
      errno = EINVAL;
      return NULL;
   }

   if (buffer->view == V3D_VALI_VIEW_EXPORTED &&
       v3d_vali_buffer_map_view(buffer) != 0) {
      v3d_vali_device_unlock(device);
      return NULL;
   }

   bytes = buffer->bytes;
   v3d_vali_device_unlock(device);
   return bytes;
}

int
v3d_vali_munmap(void *address, size_t size)
{
   (void)size;

   /* The mapping belongs to the buffer and stays until GEM_CLOSE, so there
    * is nothing to undo here. As munmap on Linux, an address that is not
    * mapped is not an error.
    */
   if (address == NULL) {
      errno = EINVAL;
      return -1;
   }
   return 0;
}

/*
 * Rule 6: whether every job that named the buffer is known to have ended. A
 * buffer that no job named has request ID 0 and counts as ended.
 */
static bool
v3d_vali_buffer_jobs_ended(const struct v3d_vali_device *device,
                           const struct v3d_vali_buffer *buffer)
{
   return buffer->last_request_id <= device->ended_request_id;
}

/*
 * Rules 7 and 8: wait until every job up to request_id has ended, and
 * remember that they have.
 * Returns 0, or -1 with errno set.
 */
static int
v3d_vali_buffer_wait_jobs(struct v3d_vali_device *device, uint64_t request_id,
                          uint64_t deadline)
{
   uint64_t asked = request_id;

   while (v3d_vali_service_wait_jobs(&device->session, asked, deadline) != 0) {
      if (errno != EINVAL)
         return -1;

      /* Rule 8: the service accepted no job with this ID. */
      mesa_logd("v3d-vali: no job has request ID %llu, its submission "
                "failed in the transport",
                (unsigned long long)asked);
      asked--;
      if (asked <= device->ended_request_id)
         break;
   }

   /* Every job from asked + 1 up to request_id was never accepted, and the
    * jobs up to asked have ended. So every job up to request_id has.
    */
   device->ended_request_id = request_id;
   return 0;
}

int
v3d_vali_buffer_wait(struct v3d_vali_device *device, void *arg)
{
   struct drm_v3d_wait_bo *wait = arg;
   struct v3d_vali_buffer *buffer;
   uint64_t deadline;

   /* Rules of the V3D kernel driver: pad must be 0, EINVAL for an unknown
    * handle, ETIME when the timeout passes. The kernel also writes back the
    * time that is left, so an interrupted call can be restarted. Nothing
    * interrupts this call, and the driver does not read it, so timeout_ns
    * is left as it is.
    */
   if (wait->pad != 0) {
      errno = EINVAL;
      return -1;
   }

   buffer = v3d_vali_handles_find(&device->buffers, wait->handle);
   if (buffer == NULL) {
      errno = EINVAL;
      return -1;
   }

   if (v3d_vali_buffer_jobs_ended(device, buffer))
      return 0;

   if (v3d_vali_deadline_after(wait->timeout_ns, &deadline) != 0)
      return -1;
   return v3d_vali_buffer_wait_jobs(device, buffer->last_request_id, deadline);
}

int
v3d_vali_buffer_begin_cpu(int fd, uint32_t handle)
{
   struct v3d_vali_device *device;
   struct v3d_vali_buffer *buffer;
   int result = 0;

   device = v3d_vali_device_lock(fd);
   if (device == NULL)
      return -1;

   buffer = v3d_vali_handles_find(&device->buffers, handle);
   if (buffer == NULL) {
      errno = EINVAL;
      v3d_vali_device_unlock(device);
      return -1;
   }

   /* Rule 11. */
   if (device->view_rule == V3D_VALI_VIEWS_ANY_TIME) {
      v3d_vali_device_unlock(device);
      return 0;
   }

   /* Rule 10. */
   if (!v3d_vali_buffer_jobs_ended(device, buffer)) {
      result = v3d_vali_buffer_wait_jobs(device, buffer->last_request_id,
                                         V3D_VALI_NO_DEADLINE);
      if (result != 0) {
         int error = errno;

         mesa_loge("v3d-vali: waiting for the jobs of buffer %u before CPU "
                   "use failed (errno %d)", handle, error);
         errno = error;
      }
   }

   v3d_vali_device_unlock(device);
   return result;
}

void
v3d_vali_buffer_note_job(struct v3d_vali_buffer *buffer, uint64_t request_id)
{
   buffer->last_request_id = request_id;
}

int
v3d_vali_buffer_gpu_range(struct v3d_vali_device *device, uint32_t handle,
                          struct v3d_vali_buffer_range *range)
{
   struct v3d_vali_buffer *buffer;

   /* A buffer gets its handle only once its GPU mapping exists, see
    * v3d_vali_buffer_create, so a found buffer is in stage GPU_MAPPED.
    */
   buffer = v3d_vali_handles_find(&device->buffers, handle);
   if (buffer == NULL) {
      errno = ENOENT;
      return -1;
   }

   range->buffer = buffer;
   range->mapping = buffer->mapping;
   range->gpu_address = buffer->gpu_address;
   range->size = buffer->size;
   return 0;
}

int
v3d_vali_buffer_references(int fd, uint32_t handle,
                           struct ctt_graphicsobjectref *buffer,
                           struct ctt_graphicsobjectref *mapping)
{
   struct v3d_vali_device *device;
   struct v3d_vali_buffer *record;

   if (buffer == NULL || mapping == NULL) {
      errno = EINVAL;
      return -1;
   }

   device = v3d_vali_device_lock(fd);
   if (device == NULL)
      return -1;

   record = v3d_vali_handles_find(&device->buffers, handle);
   if (record == NULL) {
      v3d_vali_device_unlock(device);
      errno = EINVAL;
      return -1;
   }

   *buffer = record->buffer;
   *mapping = record->mapping;
   v3d_vali_device_unlock(device);
   return 0;
}

int
v3d_vali_buffer_import(int fd, int shared_buffer, uint32_t *handle)
{
   (void)fd;
   (void)shared_buffer;
   (void)handle;
   return v3d_vali_not_available("buffer import", "graphics buffer import (R11)");
}

int
v3d_vali_buffer_export(int fd, uint32_t handle, int *shared_buffer)
{
   (void)fd;
   (void)handle;
   (void)shared_buffer;
   return v3d_vali_not_available("buffer export", "graphics buffer export (R11)");
}
