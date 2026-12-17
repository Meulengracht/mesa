/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Command list jobs of the V3D device layer for Vali. See v3d_vali_submit.h.
 *
 * DRM_IOCTL_V3D_SUBMIT_CL becomes one graphics_v3d.submit_cl call. The
 * request names buffers by handle and memory by GPU address. The contract
 * names memory by GPU mapping and offset, so the layer turns each handle
 * into the mapping of its buffer, and each address into a mapping and an
 * offset.
 *
 * The flow of one submission, in this order:
 * 1. Refuse what the layer does not serve (rules 1 and 2).
 * 2. Check bo_handles, read the GPU description and the job limits of the
 *    session (once for each device), choose the form of the job, and look
 *    up each handle (rules 3 to 5).
 * 3. Turn the GPU addresses into positions and ranges (rules 6 to 9).
 * 4. Read the input sync objects (rule 10).
 * 5. Send the job (rules 12 and 13). v3d_vali_service_submit_cl makes a
 *    store barrier right before each send (v3d_vali_service.c).
 * 6. Note the request ID on every named buffer (rule 14), give the
 *    completion to the output sync object and keep it as the newest job of
 *    the device (rule 11).
 * A failure in steps 1 to 4 sends no job and changes nothing. Step 4 comes
 * before step 6 on purpose: the driver passes the same sync object as input
 * and output (v3d_job_submit: in_sync_rcl and out_sync are both
 * v3d->out_sync), and the job must wait for the earlier job, not for itself.
 *
 * The rules. Where they follow Linux, they follow v3d_submit_cl_ioctl in
 * drivers/gpu/drm/v3d/v3d_submit.c.
 *
 * 1. pad must be 0, otherwise EINVAL. A flag other than
 *    DRM_V3D_SUBMIT_CL_FLUSH_CACHE and DRM_V3D_SUBMIT_EXTENSION fails with
 *    EINVAL.
 * 2. Not served yet. Each is refused with one log line, before anything is
 *    sent. The driver never asks for them while GET_PARAM answers 0 for
 *    their feature (see v3d_vali_param.c):
 *    - DRM_V3D_SUBMIT_CL_FLUSH_CACHE fails with EINVAL, as on a kernel that
 *      does not know the flag. v3d_job_submit sets it only when
 *      SUPPORTS_CACHE_FLUSH answered 1.
 *    - DRM_V3D_SUBMIT_EXTENSION (the multisync extension) fails with EINVAL
 *      in the same way. The gallium driver never sets it on SUBMIT_CL. As on
 *      Linux, extensions is only read with this flag, so without it the
 *      field is not looked at.
 *    - A perfmon_id other than 0 fails with ENOENT, which Linux answers for
 *      a performance monitor that does not exist. None can exist here:
 *      PERFMON_CREATE fails with ENOSYS. The driver sets perfmon_id only for
 *      an active monitor, which needs SUPPORTS_PERFMON.
 * 3. bo_handle_count 0 fails with EINVAL, as in v3d_lookup_bos. A missing
 *    bo_handles array fails with EFAULT. Then the first submission of a
 *    device reads the GPU description (describe_gpu), unless GET_PARAM did
 *    already, and the job limits. A failure there fails the submission.
 * 4. The form of the job. When the service sets feature bit 9 the layer
 *    sends a session job: Flags bit 0, no access list. The job counts as a
 *    writer of every buffer the device has mapped, so it needs no list, and
 *    the number of handles has no limit. When the bit is clear the layer
 *    sends a list job, and more handles than the job limit of the session
 *    (MaxAccesses of get_job_limits) fail with E2BIG and a log line that
 *    gives both numbers. DRM has no such limit. The list form does: a V3D
 *    service allows at most 64 accesses, so that the request fits one
 *    message.
 * 5. Every handle must name a buffer of the device, in both forms. An
 *    unknown handle fails with ENOENT, as in drm_gem_objects_lookup. In the
 *    list form each handle becomes one access of the GPU mapping of its
 *    buffer, in the order of bo_handles, with mode write. Why write: DRM
 *    names buffers without a mode. The Linux driver adds the fence of the
 *    job to every buffer of the job as a write (DMA_RESV_USAGE_WRITE in
 *    v3d_attach_fences_and_unlock_reservation), so later jobs and WAIT_BO
 *    wait for the job as for a writer. Write for every buffer gives the same
 *    order here. It also meets the rules of the contract: write lets the GPU
 *    read the command lists and write the tile memory. The request does not
 *    tell which buffers a job only reads, so the layer cannot do better
 *    without guessing. A session job is a writer of every buffer, which is
 *    the same order.
 * 6. A start address (bcl_start, rcl_start, qma, qts) belongs to the named
 *    buffer that holds the byte at that address. An end address (bcl_end,
 *    rcl_end) is the address just after the last command. It belongs to the
 *    named buffer that holds the byte before it, so an end at the very end of
 *    a buffer names that buffer, not a buffer that starts there. Only the
 *    buffers in bo_handles count, never other buffers of the device: the
 *    contract wants each list and each tile range inside a mapping the job
 *    names. A session job could reach every buffer, but the layer still
 *    looks only among the buffers the job names, so a driver bug that
 *    leaves a buffer out stays visible. The lookup goes through the named
 *    buffers once for each of the six addresses. An address that no named
 *    buffer holds fails with EINVAL. The two positions of a list may lie in
 *    different buffers, because the driver branches into a new buffer when
 *    a list grows (v3d_cl.c).
 * 7. A binning list is there when bcl_start differs from bcl_end, as on
 *    Linux. Without one, qma, qms, qts and in_sync_bcl are not looked at, as
 *    on Linux, where only the binning job uses them. The driver sets qma and
 *    qts for every job, and the tile buffers stay accesses of the job.
 * 8. The tile allocation is the qms bytes from qma. It must have at least
 *    one byte and lie inside the buffer that holds qma, otherwise EINVAL.
 * 9. The tile state starts at qts. DRM gives no length for it, and the
 *    contract asks for the size of the array. The layer gives the rest of
 *    the buffer that holds qts. The driver allocates one buffer for the
 *    array, of the array size rounded up to whole pages (alloc_tile_state in
 *    v3d_job.c with v3d_tile_alloc_sizes), and passes its start as qts. So
 *    the rest of the buffer is the whole buffer, and it covers the array.
 * 10. in_sync_rcl gives the rendering dependency and in_sync_bcl the
 *     binning dependency. v3d_vali_syncobj_read_dependency has the rules:
 *     0 or an unknown handle adds nothing, as on Linux, a signaled sync
 *     object adds nothing, a sync object without a fence fails with EINVAL.
 *     A sync object that imported a sync file names that one completion,
 *     which always belongs to this device, because an import from another
 *     device fails. A sync file of several completions cannot be imported
 *     (ENOSYS). v3d_job_submit then logs the failed import and submits the
 *     job without that fence. More dependencies than MaxDependencies of the
 *     session fail with E2BIG. A V3D service allows 16, and a job has at
 *     most 2. The service waits for both lists before binning starts, which
 *     orders the job more strictly than DRM does and is always safe.
 * 11. When out_sync names a sync object of the device, it names the
 *     completion of the job afterwards, and lets go of what it named before.
 *     When out_sync is 0 or names no sync object, nothing is replaced, as on
 *     Linux. In both cases the device itself is one holder of the
 *     completion of its newest job (device->newest_job). The completion is
 *     released in the service when its last holder lets go: when a later
 *     job becomes the newest, when rule 12 waits for it, or at device close,
 *     unless a sync object or a sync file still holds it. So no completion
 *     is left in the service, also with out_sync 0.
 * 12. The service has a fixed number of job slots for each session
 *     (MaxJobs). A slot is free again once its job has ended and its
 *     completion has been released. A submission that finds no free slot is
 *     answered EBUSY. DRM never refuses a submission for that. So the layer
 *     waits for the newest job of the device to end, lets go of its own hold
 *     on that completion, and sends the same request once more with the
 *     same request ID. That is allowed, because a rejected job uses no
 *     request ID. All jobs of the device run in its one context, and a job
 *     starts only after the earlier jobs of its context have ended. So once
 *     the newest job has ended, all of them have, and every slot is free
 *     except those whose completions a sync object or a sync file still
 *     holds. The oldest job is not the one to wait for, because the layer
 *     usually cannot name it: the driver replaces out_sync with every job,
 *     so the completions of older jobs are released already. When the second
 *     attempt is answered EBUSY too, sync objects and sync files hold every
 *     slot, and the request fails with EBUSY. The layer never takes CPU
 *     access to a buffer, the other reason for EBUSY.
 * 13. Each submission takes the next request ID of the device. A call that
 *     fails in the transport is sent once more with the same bytes
 *     (v3d_vali_call.c). When the service had accepted the first one, it
 *     answers the second one with the same completion and does not run the
 *     job twice. When both attempts fail, the request fails with EIO. The
 *     job may have been accepted then, and its completion stays in the
 *     service until the session closes.
 * 14. Once the service accepted the job, every buffer the job names
 *     remembers its request ID, in both forms. WAIT_BO waits for that job
 *     (see v3d_vali_buffer.c). The same happens after a submission that
 *     failed with EIO, because the service may have accepted that job.
 *     Nothing here can fail: every handle was looked up before the job was
 *     sent, and the device lock kept the buffers in place since.
 *
 * Where a submission can block. All of it happens under the device lock:
 * - The first submission of a device reads the GPU description, unless
 *   GET_PARAM did, and the job limits (one call each).
 * - The submission itself (one call, and one more after a transport failure).
 * - Releasing the completions that the output sync object and the newest job
 *   let go of (one call each, when it was the last holder).
 * - A full job table: a wait without deadline for the newest job of the
 *   device, a release, and the second submission. Only this step waits for
 *   the GPU, as WAIT_BO and sync object waits do.
 */

#include "v3d_vali_submit.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>

#include "drm-uapi/v3d_drm.h"
#include "util/log.h"
#include "v3d_vali_buffer.h"
#include "v3d_vali_convert.h"
#include "v3d_vali_param.h"
#include "v3d_vali_sync.h"

/* The flags a SUBMIT_CL can carry. Rule 1. */
#define V3D_VALI_SUBMIT_CL_FLAGS \
   (DRM_V3D_SUBMIT_CL_FLUSH_CACHE | DRM_V3D_SUBMIT_EXTENSION)

/*
 * The access mode of every buffer of a job (GraphicsV3dAccess.Mode in
 * protocols/contracts/graphics_v3d.gr: 1 read, 2 write, 3 overwrite). Rule 5.
 */
#define V3D_VALI_ACCESS_WRITE 2

/*
 * Flags bit 0 of a command list: the job is a session job
 * (GraphicsV3dCommandList.Flags in protocols/contracts/graphics_v3d.gr).
 * Rule 4.
 */
#define V3D_VALI_COMMAND_LIST_SESSION_JOB 1u

/* The two forms of a job. Rule 4. */
enum v3d_vali_job_form {
   /* The job names its buffers in an access list. */
   V3D_VALI_JOB_LIST,
   /* The job names no buffers and uses every buffer of the device. */
   V3D_VALI_JOB_SESSION,
};

/* How a GPU address relates to the bytes around it. Rule 6. */
enum v3d_vali_address_kind {
   /* The address of a first byte. */
   V3D_VALI_ADDRESS_START,
   /* The address just after a last byte. */
   V3D_VALI_ADDRESS_END,
};

/*
 * Everything one submission sends, and the arrays it points into.
 *
 * form: List or session job.
 * buffer_count: Number of entries in ranges, bo_handle_count.
 * accesses: One access for each handle, in the order of bo_handles. NULL in
 *           a session job, which sends no access list.
 * ranges: Where each named buffer lies in the GPU address space, in the
 *         order of bo_handles.
 * binning_dependency, rendering_dependency: Room for one completion each.
 *            commands points to them.
 * commands: The command list. Accesses and the dependency lists point into
 *           this structure.
 */
struct v3d_vali_job {
   enum v3d_vali_job_form form;
   uint32_t buffer_count;
   struct ctt_graphicsv3daccess *accesses;
   struct v3d_vali_buffer_range *ranges;
   struct ctt_graphicsobjectref binning_dependency;
   struct ctt_graphicsobjectref rendering_dependency;
   struct ctt_graphicsv3dcommandlist commands;
};

/* Rules 1 and 2. Returns 0, or -1 with errno set. */
static int
v3d_vali_submit_check_fields(const struct drm_v3d_submit_cl *submit)
{
   if (submit->pad != 0 || (submit->flags & ~V3D_VALI_SUBMIT_CL_FLAGS) != 0) {
      errno = EINVAL;
      return -1;
   }

   if ((submit->flags & DRM_V3D_SUBMIT_CL_FLUSH_CACHE) != 0) {
      mesa_loge("v3d-vali: SUBMIT_CL: the cache flush flag is not served "
                "yet (SUPPORTS_CACHE_FLUSH is 0)");
      errno = EINVAL;
      return -1;
   }

   if ((submit->flags & DRM_V3D_SUBMIT_EXTENSION) != 0) {
      mesa_loge("v3d-vali: SUBMIT_CL: extensions are not served yet "
                "(SUPPORTS_MULTISYNC_EXT is 0)");
      errno = EINVAL;
      return -1;
   }

   if (submit->perfmon_id != 0) {
      mesa_loge("v3d-vali: SUBMIT_CL: performance monitor %u does not "
                "exist, they are not served yet", submit->perfmon_id);
      errno = ENOENT;
      return -1;
   }
   return 0;
}

/*
 * Read the job limits of the session, once for each device.
 * Returns 0, or -1 with errno set.
 */
static int
v3d_vali_submit_read_limits(struct v3d_vali_device *device)
{
   if (device->job_limits_state == V3D_VALI_JOB_LIMITS_READ)
      return 0;

   if (v3d_vali_service_get_job_limits(&device->session,
                                       &device->job_limits) != 0) {
      mesa_loge("v3d-vali: SUBMIT_CL: the job limits could not be read "
                "(errno %d)", errno);
      return -1;
   }
   device->job_limits_state = V3D_VALI_JOB_LIMITS_READ;
   return 0;
}

/* Free the arrays of a job. */
static void
v3d_vali_submit_free_job(struct v3d_vali_job *job)
{
   free(job->accesses);
   free(job->ranges);
   job->accesses = NULL;
   job->ranges = NULL;
}

/*
 * Rules 3 and 4: read what the device must know before its first job, and
 * choose the form of the job.
 * Returns 0, or -1 with errno set.
 */
static int
v3d_vali_submit_choose_form(struct v3d_vali_device *device, uint32_t count,
                            struct v3d_vali_job *job)
{
   if (v3d_vali_param_read_gpu(device) != 0)
      return -1;
   if (v3d_vali_submit_read_limits(device) != 0)
      return -1;

   if (v3d_vali_param_session_jobs(device)) {
      job->form = V3D_VALI_JOB_SESSION;
      return 0;
   }

   if (count > device->job_limits.MaxAccesses) {
      mesa_loge("v3d-vali: SUBMIT_CL: the job names %u buffers, the graphics "
                "service allows %u", count, device->job_limits.MaxAccesses);
      errno = E2BIG;
      return -1;
   }
   job->form = V3D_VALI_JOB_LIST;
   return 0;
}

/*
 * Rules 3 to 5: look up each buffer handle, and in the list form make one
 * access for it.
 * Returns 0 with the arrays of job allocated, or -1 with errno set and
 * nothing allocated.
 */
static int
v3d_vali_submit_read_buffers(struct v3d_vali_device *device,
                             const struct drm_v3d_submit_cl *submit,
                             struct v3d_vali_job *job)
{
   const uint32_t *handles = (const uint32_t *)(uintptr_t)submit->bo_handles;
   uint32_t count = submit->bo_handle_count;

   if (count == 0) {
      errno = EINVAL;
      return -1;
   }
   if (handles == NULL) {
      errno = EFAULT;
      return -1;
   }

   if (v3d_vali_submit_choose_form(device, count, job) != 0)
      return -1;

   job->ranges = calloc(count, sizeof(*job->ranges));
   if (job->ranges == NULL) {
      errno = ENOMEM;
      return -1;
   }
   if (job->form == V3D_VALI_JOB_LIST) {
      job->accesses = calloc(count, sizeof(*job->accesses));
      if (job->accesses == NULL) {
         v3d_vali_submit_free_job(job);
         errno = ENOMEM;
         return -1;
      }
   }

   for (uint32_t i = 0; i < count; i++) {
      if (v3d_vali_buffer_gpu_range(device, handles[i], &job->ranges[i]) != 0) {
         mesa_logd("v3d-vali: SUBMIT_CL: buffer handle %u does not exist",
                   handles[i]);
         v3d_vali_submit_free_job(job);
         errno = ENOENT;
         return -1;
      }
      if (job->form == V3D_VALI_JOB_LIST) {
         job->accesses[i].Mapping = job->ranges[i].mapping;
         job->accesses[i].Mode = V3D_VALI_ACCESS_WRITE;
      }
   }

   job->buffer_count = count;
   if (job->form == V3D_VALI_JOB_LIST) {
      job->commands.Accesses = job->accesses;
      job->commands.Accesses_count = count;
   } else {
      job->commands.Flags = V3D_VALI_COMMAND_LIST_SESSION_JOB;
   }
   return 0;
}

/*
 * Rule 6: find the named buffer that holds a GPU address.
 *
 * \param name The DRM field, for the log.
 * \param position Receives the mapping and the offset into it.
 * \param index Receives the position of the buffer in the job.
 * \return 0, or -1 with errno EINVAL when no named buffer holds the address.
 */
static int
v3d_vali_submit_find_address(const struct v3d_vali_job *job, uint32_t address,
                             enum v3d_vali_address_kind kind, const char *name,
                             struct ctt_graphicsv3dposition *position,
                             uint32_t *index)
{
   for (uint32_t i = 0; i < job->buffer_count; i++) {
      uint64_t first = job->ranges[i].gpu_address;
      uint64_t limit = first + job->ranges[i].size;
      bool holds;

      if (kind == V3D_VALI_ADDRESS_START)
         holds = address >= first && address < limit;
      else
         holds = address > first && address <= limit;

      if (holds) {
         position->Mapping = job->ranges[i].mapping;
         position->Offset = address - first;
         *index = i;
         return 0;
      }
   }

   mesa_loge("v3d-vali: SUBMIT_CL: no buffer of the job holds %s 0x%x",
             name, address);
   errno = EINVAL;
   return -1;
}

/*
 * Rules 6 to 9: the command lists and the tile memory.
 * Returns 0, or -1 with errno EINVAL.
 */
static int
v3d_vali_submit_read_lists(const struct drm_v3d_submit_cl *submit,
                           struct v3d_vali_job *job)
{
   struct ctt_graphicsv3dcommandlist *commands = &job->commands;
   struct ctt_graphicsv3dposition position;
   uint32_t index;
   uint32_t size;

   if (v3d_vali_submit_find_address(job, submit->rcl_start,
                                    V3D_VALI_ADDRESS_START, "rcl_start",
                                    &commands->RenderingStart, &index) != 0 ||
       v3d_vali_submit_find_address(job, submit->rcl_end, V3D_VALI_ADDRESS_END,
                                    "rcl_end", &commands->RenderingEnd,
                                    &index) != 0)
      return -1;

   /* Rule 7. Without a binning list everything below stays all zero, which
    * the contract reads as absent.
    */
   if (submit->bcl_start == submit->bcl_end)
      return 0;

   if (v3d_vali_submit_find_address(job, submit->bcl_start,
                                    V3D_VALI_ADDRESS_START, "bcl_start",
                                    &commands->BinningStart, &index) != 0 ||
       v3d_vali_submit_find_address(job, submit->bcl_end, V3D_VALI_ADDRESS_END,
                                    "bcl_end", &commands->BinningEnd,
                                    &index) != 0)
      return -1;

   /* Rule 8. The offset lies inside the buffer, so the subtraction holds. */
   if (v3d_vali_submit_find_address(job, submit->qma, V3D_VALI_ADDRESS_START,
                                    "qma", &position, &index) != 0)
      return -1;
   size = job->ranges[index].size;
   if (submit->qms == 0 || submit->qms > size - position.Offset) {
      mesa_loge("v3d-vali: SUBMIT_CL: the tile allocation of %u bytes at "
                "0x%x does not fit its buffer", submit->qms, submit->qma);
      errno = EINVAL;
      return -1;
   }
   commands->TileAllocation.Mapping = position.Mapping;
   commands->TileAllocation.Offset = position.Offset;
   commands->TileAllocation.Length = submit->qms;

   /* Rule 9. */
   if (v3d_vali_submit_find_address(job, submit->qts, V3D_VALI_ADDRESS_START,
                                    "qts", &position, &index) != 0)
      return -1;
   size = job->ranges[index].size;
   commands->TileState.Mapping = position.Mapping;
   commands->TileState.Offset = position.Offset;
   commands->TileState.Length = size - position.Offset;
   return 0;
}

/*
 * Rule 10: the dependencies from the input sync objects.
 * Returns 0, or -1 with errno set.
 */
static int
v3d_vali_submit_read_inputs(struct v3d_vali_device *device,
                            const struct drm_v3d_submit_cl *submit,
                            struct v3d_vali_job *job)
{
   struct ctt_graphicsv3dcommandlist *commands = &job->commands;
   uint32_t binning = 0;
   uint32_t rendering = 0;

   if (submit->bcl_start != submit->bcl_end &&
       v3d_vali_syncobj_read_dependency(device, submit->in_sync_bcl,
                                        &job->binning_dependency,
                                        &binning) != 0)
      return -1;

   if (v3d_vali_syncobj_read_dependency(device, submit->in_sync_rcl,
                                        &job->rendering_dependency,
                                        &rendering) != 0)
      return -1;

   if (binning + rendering > device->job_limits.MaxDependencies) {
      mesa_loge("v3d-vali: SUBMIT_CL: the job waits for %u jobs, the "
                "graphics service allows %u", binning + rendering,
                device->job_limits.MaxDependencies);
      errno = E2BIG;
      return -1;
   }

   commands->BinningDependencies = &job->binning_dependency;
   commands->BinningDependencies_count = binning;
   commands->RenderingDependencies = &job->rendering_dependency;
   commands->RenderingDependencies_count = rendering;
   return 0;
}

/*
 * Rule 12: report a job table that waiting cannot free.
 * Returns -1 with errno EBUSY.
 */
static int
v3d_vali_submit_table_full(void)
{
   mesa_loge("v3d-vali: SUBMIT_CL: every job slot of the graphics service "
             "belongs to a job that a sync object or sync file still names");
   errno = EBUSY;
   return -1;
}

/*
 * Rule 12, after an EBUSY answer: wait for the newest job of the device and
 * let go of the device's hold on its completion.
 * Returns 0 when the job has ended, or -1 with errno set.
 */
static int
v3d_vali_submit_wait_newest(struct v3d_vali_device *device)
{
   struct v3d_vali_completion *newest = device->newest_job;
   oserr_t result;

   /* Without a newest job, every job of the device has ended and been let
    * go of by the device already.
    */
   if (newest == NULL)
      return v3d_vali_submit_table_full();

   mesa_logd("v3d-vali: SUBMIT_CL: no free job slot, waiting for the newest "
             "job of the device");
   if (v3d_vali_service_wait_completion(&device->session, &newest->reference,
                                        V3D_VALI_NO_DEADLINE, &result) != 0) {
      mesa_loge("v3d-vali: SUBMIT_CL: waiting for the newest job failed "
                "(errno %d)", errno);
      return -1;
   }

   /* The job has ended, whatever its result. Without other holders, the
    * release frees its slot.
    */
   device->newest_job = NULL;
   if (v3d_vali_completion_drop(device, newest) != 0) {
      mesa_loge("v3d-vali: SUBMIT_CL: releasing the newest job failed "
                "(errno %d)", errno);
   }
   return 0;
}

/*
 * Rule 14: every buffer the job names remembers its request ID.
 * Cannot fail.
 */
static void
v3d_vali_submit_note_job(const struct v3d_vali_job *job, uint64_t request_id)
{
   for (uint32_t i = 0; i < job->buffer_count; i++)
      v3d_vali_buffer_note_job(job->ranges[i].buffer, request_id);
}

/*
 * Rules 12 and 13: send the job, and once more after a full job table.
 * Returns 0 with the completion, or -1 with errno set.
 */
static int
v3d_vali_submit_send(struct v3d_vali_device *device,
                     const struct v3d_vali_job *job,
                     struct ctt_graphicsobjectref *completion)
{
   uint64_t request_id = device->last_request_id + 1;

   device->last_request_id = request_id;
   if (v3d_vali_service_submit_cl(&device->session, &device->context,
                                  request_id, &job->commands,
                                  completion) == 0)
      return 0;
   if (errno != EBUSY)
      return -1;

   if (v3d_vali_submit_wait_newest(device) != 0)
      return -1;

   if (v3d_vali_service_submit_cl(&device->session, &device->context,
                                  request_id, &job->commands,
                                  completion) == 0)
      return 0;
   if (errno == EBUSY)
      return v3d_vali_submit_table_full();
   return -1;
}

/*
 * Rule 11: keep the completion of an accepted job. Nothing here can fail.
 * A release of a completion that a holder let go of is logged on failure.
 *
 * \param spare A record allocated before the job was sent. Freed when not used.
 */
static void
v3d_vali_submit_keep(struct v3d_vali_device *device, uint32_t out_sync,
                     const struct ctt_graphicsobjectref *completion,
                     struct v3d_vali_completion *spare)
{
   struct v3d_vali_completion *previous = device->newest_job;
   struct v3d_vali_completion *record;

   v3d_vali_process_lock();
   record = v3d_vali_completion_hold_locked(device, completion, &spare);
   v3d_vali_process_unlock();
   free(spare);

   device->newest_job = record;
   if (v3d_vali_syncobj_give_completion(device, out_sync, record) != 0 &&
       out_sync != 0) {
      mesa_logd("v3d-vali: SUBMIT_CL: output sync object %u does not exist",
                out_sync);
   }

   if (previous != NULL && v3d_vali_completion_drop(device, previous) != 0) {
      mesa_loge("v3d-vali: SUBMIT_CL: releasing the previous newest job "
                "failed (errno %d)", errno);
   }
}

int
v3d_vali_submit_cl(struct v3d_vali_device *device, void *arg)
{
   struct drm_v3d_submit_cl *submit = arg;
   struct v3d_vali_job job = { 0 };
   struct ctt_graphicsobjectref completion;
   struct v3d_vali_completion *spare;
   int error;

   if (v3d_vali_submit_check_fields(submit) != 0)
      return -1;
   if (v3d_vali_submit_read_buffers(device, submit, &job) != 0)
      return -1;

   /* The record of the completion is allocated before the job is sent, so
    * nothing can fail once the service has accepted the job.
    */
   spare = calloc(1, sizeof(*spare));
   if (spare == NULL) {
      errno = ENOMEM;
      goto fail;
   }

   if (v3d_vali_submit_read_lists(submit, &job) != 0 ||
       v3d_vali_submit_read_inputs(device, submit, &job) != 0)
      goto fail;

   if (v3d_vali_submit_send(device, &job, &completion) != 0) {
      /* Rule 14: after EIO the service may have accepted the job. */
      if (errno == EIO)
         v3d_vali_submit_note_job(&job, device->last_request_id);
      goto fail;
   }

   v3d_vali_submit_note_job(&job, device->last_request_id);
   v3d_vali_submit_free_job(&job);
   v3d_vali_submit_keep(device, submit->out_sync, &completion, spare);
   return 0;

fail:
   error = errno;
   v3d_vali_submit_free_job(&job);
   free(spare);
   errno = error;
   return -1;
}

void
v3d_vali_submit_close(struct v3d_vali_device *device)
{
   struct v3d_vali_completion *newest = device->newest_job;

   if (newest == NULL)
      return;

   device->newest_job = NULL;
   if (v3d_vali_completion_drop(device, newest) != 0)
      mesa_loge("v3d-vali: the newest job was not released at device close");
}
