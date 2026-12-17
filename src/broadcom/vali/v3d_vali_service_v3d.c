/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Calls into the V3D extension of the graphics service, for the V3D device
 * layer for Vali. See v3d_vali_service.h for the rules every call follows,
 * and v3d_vali_service.c for the shape of each call.
 */

#include "v3d_vali_service.h"

#include "ctt_graphics_v3d_service_client.h"
#include "v3d_vali_call.h"

/* describe_gpu */

struct v3d_vali_describe_gpu_args {
   const struct ctt_graphicssessionref *session;
   oserr_t status;
   struct ctt_graphicsv3dinfo info;
};

static int
v3d_vali_send_describe_gpu(gracht_client_t *client,
                           struct gracht_message_context *context, void *data)
{
   struct v3d_vali_describe_gpu_args *args = data;

   return ctt_graphics_v3d_describe_gpu(client, context, args->session,
                                        V3D_VALI_V3D_VERSION);
}

static int
v3d_vali_read_describe_gpu(gracht_client_t *client,
                           struct gracht_message_context *context, void *data)
{
   struct v3d_vali_describe_gpu_args *args = data;

   return ctt_graphics_v3d_describe_gpu_result(client, context, &args->status,
                                               &args->info);
}

static const struct v3d_vali_call v3d_vali_describe_gpu_call = {
   "describe_gpu", v3d_vali_send_describe_gpu, v3d_vali_read_describe_gpu,
};

int
v3d_vali_service_describe_gpu(struct v3d_vali_session *session,
                              struct ctt_graphicsv3dinfo *info)
{
   struct v3d_vali_describe_gpu_args args = {
      .session = &session->reference,
   };
   unsigned attempts;

   if (v3d_vali_call_run(&session->transport, &v3d_vali_describe_gpu_call,
                         &args, &attempts) != 0)
      return -1;
   if (v3d_vali_call_status(&v3d_vali_describe_gpu_call, args.status) != 0)
      return -1;
   *info = args.info;
   return 0;
}

/* submit_cl */

struct v3d_vali_submit_cl_args {
   const struct ctt_graphicssessionref *session;
   const struct ctt_graphicsobjectref *context;
   uint64_t request_id;
   const struct ctt_graphicsv3dcommandlist *commands;
   oserr_t status;
   struct ctt_graphicsobjectref completion;
};

static int
v3d_vali_send_submit_cl(gracht_client_t *client,
                        struct gracht_message_context *context, void *data)
{
   struct v3d_vali_submit_cl_args *args = data;

   return ctt_graphics_v3d_submit_cl(client, context, args->session,
                                     V3D_VALI_V3D_VERSION, args->context,
                                     args->request_id, args->commands);
}

static int
v3d_vali_read_submit_cl(gracht_client_t *client,
                        struct gracht_message_context *context, void *data)
{
   struct v3d_vali_submit_cl_args *args = data;

   return ctt_graphics_v3d_submit_cl_result(client, context, &args->status,
                                            &args->completion);
}

static const struct v3d_vali_call v3d_vali_submit_cl_call = {
   "submit_cl", v3d_vali_send_submit_cl, v3d_vali_read_submit_cl,
};

int
v3d_vali_service_submit_cl(struct v3d_vali_session *session,
                           const struct ctt_graphicsobjectref *context,
                           uint64_t request_id,
                           const struct ctt_graphicsv3dcommandlist *commands,
                           struct ctt_graphicsobjectref *completion)
{
   struct v3d_vali_submit_cl_args args = {
      .session = &session->reference,
      .context = context,
      .request_id = request_id,
      .commands = commands,
   };
   unsigned attempts;

   /* What the driver wrote must be in memory before the GPU can start. */
   v3d_vali_barrier_before_job();

   /* A repeated call sends the same request ID and the same command list.
    * When the service accepted the first one and only its reply was lost,
    * it answers with the completion of that job and does not run it again.
    */
   if (v3d_vali_call_run(&session->transport, &v3d_vali_submit_cl_call,
                         &args, &attempts) != 0)
      return -1;
   if (v3d_vali_call_status(&v3d_vali_submit_cl_call, args.status) != 0)
      return -1;
   *completion = args.completion;
   return 0;
}
