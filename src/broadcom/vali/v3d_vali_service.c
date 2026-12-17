/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Calls into the graphics service, for the V3D device layer for Vali.
 * See v3d_vali_service.h for the rules every call follows.
 *
 * Every operation has the same shape. An args structure holds the inputs
 * and the outputs of one call. A send function passes the inputs to the
 * generated request function, and a read function passes the outputs to the
 * generated result function. v3d_vali_call_run in v3d_vali_call.c runs the
 * call through the transport.
 */

#include "v3d_vali_service.h"

#include <errno.h>

#include <os/barrier.h>
#include <os/convert/grants.h>

#include "ctt_graphics_service_client.h"
#include "util/log.h"
#include "v3d_vali_call.h"
#include "v3d_vali_convert.h"

/*
 * Barriers around jobs.
 *
 * Every CPU mapping of a buffer may be uncached (feature bit 3 of the device
 * description, see v3d_vali_buffer.c). A store to uncached memory can wait in
 * the write buffer of the core that made it, and a load can be made early.
 * Neither is a matter of the CPU cache, so the layer orders them itself, on
 * the core of the thread that writes and reads the buffers:
 *
 * - v3d_vali_barrier_before_job: dma_wmb of os/barrier.h (on AArch64
 *   "dmb oshst"). Every store before it reaches memory before every store
 *   after it, and the request that sends the job is one of those.
 * - v3d_vali_barrier_after_job: dma_rmb of os/barrier.h (on AArch64
 *   "dmb oshld"). The load of the reply that says the job ended completes
 *   before every load and store after it, so the driver reads what the job
 *   wrote and not something loaded early.
 *
 * Both run with and without bit 3. On x86 both macros are compiler barriers
 * only.
 *
 * What Linux does (6.8): Mesa makes no such barrier, and neither do
 * v3d_bin_job_run and v3d_render_job_run in the V3D kernel driver. The only
 * barrier is inside the register accesses of the kernel driver, on the core
 * that starts the GPU: on arm64, writel makes dma_wmb before its store, and
 * readl makes dma_rmb after its load. On Vali the kernel makes dma_mb on the
 * core of the graphics driver when the device uses of a job begin and end
 * (kernel/memory/shm/device/device.c). A barrier on the driver's core says
 * nothing formal about the stores another core made, so the layer makes its
 * own on the client's core.
 */
void
v3d_vali_barrier_before_job(void)
{
   dma_wmb();
}

void
v3d_vali_barrier_after_job(void)
{
   dma_rmb();
}

/* get_device */

struct v3d_vali_get_device_args {
   oserr_t status;
   struct ctt_graphicsdeviceinfo info;
};

static int
v3d_vali_send_get_device(gracht_client_t *client,
                         struct gracht_message_context *context, void *data)
{
   (void)data;
   return ctt_graphics_get_device(client, context, 0);
}

static int
v3d_vali_read_get_device(gracht_client_t *client,
                         struct gracht_message_context *context, void *data)
{
   struct v3d_vali_get_device_args *args = data;

   return ctt_graphics_get_device_result(client, context, &args->status,
                                         &args->info);
}

static const struct v3d_vali_call v3d_vali_get_device_call = {
   "get_device", v3d_vali_send_get_device, v3d_vali_read_get_device,
};

int
v3d_vali_service_get_device(struct v3d_vali_transport *transport,
                            struct ctt_graphicsdeviceinfo *info)
{
   struct v3d_vali_get_device_args args = { 0 };
   unsigned attempts;

   if (v3d_vali_call_run(transport, &v3d_vali_get_device_call, &args,
                             &attempts) != 0)
      return -1;
   if (v3d_vali_call_status(&v3d_vali_get_device_call, args.status) != 0)
      return -1;
   *info = args.info;
   return 0;
}

/* open */

struct v3d_vali_open_args {
   const struct ctt_graphicsdeviceinfo *device;
   uint64_t features;
   oserr_t status;
   struct ctt_graphicssessionref session;
};

static int
v3d_vali_send_open(gracht_client_t *client,
                   struct gracht_message_context *context, void *data)
{
   struct v3d_vali_open_args *args = data;

   return ctt_graphics_open(client, context, args->device->DeviceId,
                            args->device->CommonVersion, args->features);
}

static int
v3d_vali_read_open(gracht_client_t *client,
                   struct gracht_message_context *context, void *data)
{
   struct v3d_vali_open_args *args = data;

   return ctt_graphics_open_result(client, context, &args->status,
                                   &args->session);
}

static const struct v3d_vali_call v3d_vali_open_call = {
   "open", v3d_vali_send_open, v3d_vali_read_open,
};

int
v3d_vali_service_open(struct v3d_vali_transport *transport,
                      const struct ctt_graphicsdeviceinfo *device,
                      uint64_t features,
                      struct ctt_graphicssessionref *session)
{
   struct v3d_vali_open_args args = { .device = device, .features = features };
   unsigned attempts;

   /* An identical open on the same connection returns the same session, so
    * a repeated open after a lost reply opens nothing new.
    */
   if (v3d_vali_call_run(transport, &v3d_vali_open_call, &args,
                             &attempts) != 0)
      return -1;
   if (v3d_vali_call_status(&v3d_vali_open_call, args.status) != 0)
      return -1;
   *session = args.session;
   return 0;
}

/* close */

struct v3d_vali_close_args {
   const struct ctt_graphicssessionref *session;
   oserr_t status;
};

static int
v3d_vali_send_close(gracht_client_t *client,
                    struct gracht_message_context *context, void *data)
{
   struct v3d_vali_close_args *args = data;

   return ctt_graphics_close(client, context, args->session);
}

static int
v3d_vali_read_close(gracht_client_t *client,
                    struct gracht_message_context *context, void *data)
{
   struct v3d_vali_close_args *args = data;

   return ctt_graphics_close_result(client, context, &args->status);
}

static const struct v3d_vali_call v3d_vali_close_call = {
   "close", v3d_vali_send_close, v3d_vali_read_close,
};

int
v3d_vali_service_close(struct v3d_vali_session *session)
{
   struct v3d_vali_close_args args = { .session = &session->reference };
   unsigned attempts;

   if (v3d_vali_call_run(&session->transport, &v3d_vali_close_call, &args,
                             &attempts) != 0)
      return -1;
   return v3d_vali_call_release_status(&v3d_vali_close_call, args.status, attempts);
}

/* create_context */

struct v3d_vali_create_context_args {
   const struct ctt_graphicssessionref *session;
   uint64_t creation_id;
   oserr_t status;
   struct ctt_graphicsobjectref context;
};

static int
v3d_vali_send_create_context(gracht_client_t *client,
                             struct gracht_message_context *context, void *data)
{
   struct v3d_vali_create_context_args *args = data;

   return ctt_graphics_create_context(client, context, args->session,
                                      args->creation_id, 0);
}

static int
v3d_vali_read_create_context(gracht_client_t *client,
                             struct gracht_message_context *context, void *data)
{
   struct v3d_vali_create_context_args *args = data;

   return ctt_graphics_create_context_result(client, context, &args->status,
                                             &args->context);
}

static const struct v3d_vali_call v3d_vali_create_context_call = {
   "create_context", v3d_vali_send_create_context, v3d_vali_read_create_context,
};

int
v3d_vali_service_create_context(struct v3d_vali_session *session,
                                uint64_t creation_id,
                                struct ctt_graphicsobjectref *context)
{
   struct v3d_vali_create_context_args args = {
      .session = &session->reference,
      .creation_id = creation_id,
   };
   unsigned attempts;

   if (v3d_vali_call_run(&session->transport, &v3d_vali_create_context_call,
                             &args, &attempts) != 0)
      return -1;
   if (v3d_vali_call_status(&v3d_vali_create_context_call, args.status) != 0)
      return -1;
   *context = args.context;
   return 0;
}

/* Releases that only name a session and one object. */

struct v3d_vali_release_args {
   const struct ctt_graphicssessionref *session;
   const struct ctt_graphicsobjectref *object;
   oserr_t status;
};

static int
v3d_vali_send_release_context(gracht_client_t *client,
                              struct gracht_message_context *context, void *data)
{
   struct v3d_vali_release_args *args = data;

   return ctt_graphics_release_context(client, context, args->session,
                                       args->object);
}

static int
v3d_vali_read_release_context(gracht_client_t *client,
                              struct gracht_message_context *context, void *data)
{
   struct v3d_vali_release_args *args = data;

   return ctt_graphics_release_context_result(client, context, &args->status);
}

static const struct v3d_vali_call v3d_vali_release_context_call = {
   "release_context", v3d_vali_send_release_context,
   v3d_vali_read_release_context,
};

static int
v3d_vali_send_release_buffer(gracht_client_t *client,
                             struct gracht_message_context *context, void *data)
{
   struct v3d_vali_release_args *args = data;

   return ctt_graphics_release_buffer(client, context, args->session,
                                      args->object);
}

static int
v3d_vali_read_release_buffer(gracht_client_t *client,
                             struct gracht_message_context *context, void *data)
{
   struct v3d_vali_release_args *args = data;

   return ctt_graphics_release_buffer_result(client, context, &args->status);
}

static const struct v3d_vali_call v3d_vali_release_buffer_call = {
   "release_buffer", v3d_vali_send_release_buffer, v3d_vali_read_release_buffer,
};

static int
v3d_vali_send_release_mapping(gracht_client_t *client,
                              struct gracht_message_context *context, void *data)
{
   struct v3d_vali_release_args *args = data;

   return ctt_graphics_release_mapping(client, context, args->session,
                                       args->object);
}

static int
v3d_vali_read_release_mapping(gracht_client_t *client,
                              struct gracht_message_context *context, void *data)
{
   struct v3d_vali_release_args *args = data;

   return ctt_graphics_release_mapping_result(client, context, &args->status);
}

static const struct v3d_vali_call v3d_vali_release_mapping_call = {
   "release_mapping", v3d_vali_send_release_mapping,
   v3d_vali_read_release_mapping,
};

static int
v3d_vali_send_release_completion(gracht_client_t *client,
                                 struct gracht_message_context *context,
                                 void *data)
{
   struct v3d_vali_release_args *args = data;

   return ctt_graphics_release_completion(client, context, args->session,
                                          args->object);
}

static int
v3d_vali_read_release_completion(gracht_client_t *client,
                                 struct gracht_message_context *context,
                                 void *data)
{
   struct v3d_vali_release_args *args = data;

   return ctt_graphics_release_completion_result(client, context, &args->status);
}

static const struct v3d_vali_call v3d_vali_release_completion_call = {
   "release_completion", v3d_vali_send_release_completion,
   v3d_vali_read_release_completion,
};

/* Run one of the release calls above for one object. */
static int
v3d_vali_service_release(struct v3d_vali_session *session,
                         const struct v3d_vali_call *call,
                         const struct ctt_graphicsobjectref *object)
{
   struct v3d_vali_release_args args = {
      .session = &session->reference,
      .object = object,
   };
   unsigned attempts;

   if (v3d_vali_call_run(&session->transport, call, &args, &attempts) != 0)
      return -1;
   return v3d_vali_call_release_status(call, args.status, attempts);
}

int
v3d_vali_service_release_context(struct v3d_vali_session *session,
                                 const struct ctt_graphicsobjectref *context)
{
   return v3d_vali_service_release(session, &v3d_vali_release_context_call,
                                   context);
}

int
v3d_vali_service_release_buffer(struct v3d_vali_session *session,
                                const struct ctt_graphicsobjectref *buffer)
{
   return v3d_vali_service_release(session, &v3d_vali_release_buffer_call,
                                   buffer);
}

int
v3d_vali_service_release_mapping(struct v3d_vali_session *session,
                                 const struct ctt_graphicsobjectref *mapping)
{
   return v3d_vali_service_release(session, &v3d_vali_release_mapping_call,
                                   mapping);
}

int
v3d_vali_service_release_completion(struct v3d_vali_session *session,
                                    const struct ctt_graphicsobjectref *completion)
{
   return v3d_vali_service_release(session, &v3d_vali_release_completion_call,
                                   completion);
}

/* create_buffer */

struct v3d_vali_create_buffer_args {
   const struct ctt_graphicssessionref *session;
   uint64_t creation_id;
   uint64_t size;
   oserr_t status;
   struct ctt_graphicsobjectref buffer;
};

static int
v3d_vali_send_create_buffer(gracht_client_t *client,
                            struct gracht_message_context *context, void *data)
{
   struct v3d_vali_create_buffer_args *args = data;

   return ctt_graphics_create_buffer(client, context, args->session,
                                     args->creation_id, args->size);
}

static int
v3d_vali_read_create_buffer(gracht_client_t *client,
                            struct gracht_message_context *context, void *data)
{
   struct v3d_vali_create_buffer_args *args = data;

   return ctt_graphics_create_buffer_result(client, context, &args->status,
                                            &args->buffer);
}

static const struct v3d_vali_call v3d_vali_create_buffer_call = {
   "create_buffer", v3d_vali_send_create_buffer, v3d_vali_read_create_buffer,
};

int
v3d_vali_service_create_buffer(struct v3d_vali_session *session,
                               uint64_t creation_id, uint64_t size,
                               struct ctt_graphicsobjectref *buffer)
{
   struct v3d_vali_create_buffer_args args = {
      .session = &session->reference,
      .creation_id = creation_id,
      .size = size,
   };
   unsigned attempts;

   if (v3d_vali_call_run(&session->transport, &v3d_vali_create_buffer_call,
                             &args, &attempts) != 0)
      return -1;
   if (v3d_vali_call_status(&v3d_vali_create_buffer_call, args.status) != 0)
      return -1;
   *buffer = args.buffer;
   return 0;
}

/* create_mapping */

struct v3d_vali_create_mapping_args {
   const struct ctt_graphicssessionref *session;
   uint64_t creation_id;
   const struct ctt_graphicsobjectref *buffer;
   oserr_t status;
   struct ctt_graphicsobjectref mapping;
   struct ctt_graphicsmappinginfo info;
};

static int
v3d_vali_send_create_mapping(gracht_client_t *client,
                             struct gracht_message_context *context, void *data)
{
   struct v3d_vali_create_mapping_args *args = data;

   return ctt_graphics_create_mapping(client, context, args->session,
                                      args->creation_id, args->buffer);
}

static int
v3d_vali_read_create_mapping(gracht_client_t *client,
                             struct gracht_message_context *context, void *data)
{
   struct v3d_vali_create_mapping_args *args = data;

   return ctt_graphics_create_mapping_result(client, context, &args->status,
                                             &args->mapping, &args->info);
}

static const struct v3d_vali_call v3d_vali_create_mapping_call = {
   "create_mapping", v3d_vali_send_create_mapping, v3d_vali_read_create_mapping,
};

int
v3d_vali_service_create_mapping(struct v3d_vali_session *session,
                                uint64_t creation_id,
                                const struct ctt_graphicsobjectref *buffer,
                                struct ctt_graphicsobjectref *mapping,
                                struct ctt_graphicsmappinginfo *info)
{
   struct v3d_vali_create_mapping_args args = {
      .session = &session->reference,
      .creation_id = creation_id,
      .buffer = buffer,
   };
   unsigned attempts;

   if (v3d_vali_call_run(&session->transport, &v3d_vali_create_mapping_call,
                             &args, &attempts) != 0)
      return -1;
   if (v3d_vali_call_status(&v3d_vali_create_mapping_call, args.status) != 0)
      return -1;
   *mapping = args.mapping;
   *info = args.info;
   return 0;
}

/* export_buffer_view */

struct v3d_vali_export_view_args {
   const struct ctt_graphicssessionref *session;
   const struct ctt_graphicsobjectref *buffer;
   oserr_t status;
   struct sys_grant_token token;
   uint64_t size;
};

static int
v3d_vali_send_export_view(gracht_client_t *client,
                          struct gracht_message_context *context, void *data)
{
   struct v3d_vali_export_view_args *args = data;

   return ctt_graphics_export_buffer_view(client, context, args->session,
                                          args->buffer,
                                          CTT_GRAPHICSVIEWACCESS_READ_WRITE);
}

static int
v3d_vali_read_export_view(gracht_client_t *client,
                          struct gracht_message_context *context, void *data)
{
   struct v3d_vali_export_view_args *args = data;

   return ctt_graphics_export_buffer_view_result(client, context, &args->status,
                                                 &args->token, &args->size);
}

static const struct v3d_vali_call v3d_vali_export_view_call = {
   "export_buffer_view", v3d_vali_send_export_view, v3d_vali_read_export_view,
};

int
v3d_vali_service_export_view(struct v3d_vali_session *session,
                             const struct ctt_graphicsobjectref *buffer,
                             GrantToken_t *token, uint64_t *size)
{
   struct v3d_vali_export_view_args args = {
      .session = &session->reference,
      .buffer = buffer,
   };
   unsigned attempts;

   /* A repeated export with the same access returns the same token, so a
    * lost reply does not create a second view.
    */
   if (v3d_vali_call_run(&session->transport, &v3d_vali_export_view_call,
                             &args, &attempts) != 0)
      return -1;
   if (v3d_vali_call_status(&v3d_vali_export_view_call, args.status) != 0)
      return -1;

   if (__FromSysGrantToken(&args.token, token) != OS_EOK) {
      mesa_loge("v3d-vali: export_buffer_view: the service sent an invalid token");
      errno = EPROTO;
      return -1;
   }
   *size = args.size;
   return 0;
}

/* wait_jobs */

struct v3d_vali_wait_jobs_args {
   const struct ctt_graphicssessionref *session;
   uint64_t request_id;
   uint64_t deadline;
   oserr_t status;
};

static int
v3d_vali_send_wait_jobs(gracht_client_t *client,
                        struct gracht_message_context *context, void *data)
{
   struct v3d_vali_wait_jobs_args *args = data;

   return ctt_graphics_wait_jobs(client, context, args->session,
                                 args->request_id, args->deadline);
}

static int
v3d_vali_read_wait_jobs(gracht_client_t *client,
                        struct gracht_message_context *context, void *data)
{
   struct v3d_vali_wait_jobs_args *args = data;

   return ctt_graphics_wait_jobs_result(client, context, &args->status);
}

static const struct v3d_vali_call v3d_vali_wait_jobs_call = {
   "wait_jobs", v3d_vali_send_wait_jobs, v3d_vali_read_wait_jobs,
};

int
v3d_vali_service_wait_jobs(struct v3d_vali_session *session,
                           uint64_t request_id, uint64_t deadline)
{
   struct v3d_vali_wait_jobs_args args = {
      .session = &session->reference,
      .request_id = request_id,
      .deadline = deadline,
   };
   unsigned attempts;

   if (v3d_vali_call_run(&session->transport, &v3d_vali_wait_jobs_call,
                         &args, &attempts) != 0)
      return -1;
   if (v3d_vali_call_status(&v3d_vali_wait_jobs_call, args.status) != 0)
      return -1;

   /* The jobs have ended. */
   v3d_vali_barrier_after_job();
   return 0;
}

/* wait_completion */

struct v3d_vali_wait_completion_args {
   const struct ctt_graphicssessionref *session;
   const struct ctt_graphicsobjectref *completion;
   uint64_t deadline;
   oserr_t status;
   oserr_t result;
};

static int
v3d_vali_send_wait_completion(gracht_client_t *client,
                              struct gracht_message_context *context, void *data)
{
   struct v3d_vali_wait_completion_args *args = data;

   return ctt_graphics_wait_completion(client, context, args->session,
                                       args->completion, args->deadline);
}

static int
v3d_vali_read_wait_completion(gracht_client_t *client,
                              struct gracht_message_context *context, void *data)
{
   struct v3d_vali_wait_completion_args *args = data;

   return ctt_graphics_wait_completion_result(client, context, &args->status,
                                              &args->result);
}

static const struct v3d_vali_call v3d_vali_wait_completion_call = {
   "wait_completion", v3d_vali_send_wait_completion,
   v3d_vali_read_wait_completion,
};

int
v3d_vali_service_wait_completion(struct v3d_vali_session *session,
                                 const struct ctt_graphicsobjectref *completion,
                                 uint64_t deadline, oserr_t *result)
{
   struct v3d_vali_wait_completion_args args = {
      .session = &session->reference,
      .completion = completion,
      .deadline = deadline,
   };
   unsigned attempts;

   if (v3d_vali_call_run(&session->transport, &v3d_vali_wait_completion_call,
                             &args, &attempts) != 0)
      return -1;
   if (v3d_vali_call_status(&v3d_vali_wait_completion_call, args.status) != 0)
      return -1;

   /* The job has ended, also when its result is an error. */
   v3d_vali_barrier_after_job();
   *result = args.result;
   return 0;
}

/* get_job_limits */

struct v3d_vali_get_job_limits_args {
   const struct ctt_graphicssessionref *session;
   oserr_t status;
   struct ctt_graphicsjoblimits limits;
};

static int
v3d_vali_send_get_job_limits(gracht_client_t *client,
                             struct gracht_message_context *context, void *data)
{
   struct v3d_vali_get_job_limits_args *args = data;

   return ctt_graphics_get_job_limits(client, context, args->session);
}

static int
v3d_vali_read_get_job_limits(gracht_client_t *client,
                             struct gracht_message_context *context, void *data)
{
   struct v3d_vali_get_job_limits_args *args = data;

   return ctt_graphics_get_job_limits_result(client, context, &args->status,
                                             &args->limits);
}

static const struct v3d_vali_call v3d_vali_get_job_limits_call = {
   "get_job_limits", v3d_vali_send_get_job_limits, v3d_vali_read_get_job_limits,
};

int
v3d_vali_service_get_job_limits(struct v3d_vali_session *session,
                                struct ctt_graphicsjoblimits *limits)
{
   struct v3d_vali_get_job_limits_args args = {
      .session = &session->reference,
   };
   unsigned attempts;

   if (v3d_vali_call_run(&session->transport, &v3d_vali_get_job_limits_call,
                         &args, &attempts) != 0)
      return -1;
   if (v3d_vali_call_status(&v3d_vali_get_job_limits_call, args.status) != 0)
      return -1;
   *limits = args.limits;
   return 0;
}
