/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * One call of the graphics contract through the transport, for the V3D
 * device layer for Vali. See v3d_vali_call.h.
 */

#include "v3d_vali_call.h"

#include <errno.h>
#include <string.h>

#include "util/log.h"
#include "v3d_vali_convert.h"

/* A call is sent at most this often: once, and once more after a transport failure. */
#define V3D_VALI_CALL_ATTEMPTS 2

/*
 * Drop the local record of a call that failed after it was sent, so the
 * client does not keep its reply. ENOENT means there is nothing to drop.
 */
static void
v3d_vali_call_abandon(struct v3d_vali_transport *transport,
                      const struct v3d_vali_call *call,
                      struct gracht_message_context *context)
{
   if (gracht_client_abandon(transport->client, context) != 0 &&
       errno != ENOENT) {
      mesa_logw("v3d-vali: %s: the failed call could not be dropped (errno %d)",
                call->name, errno);
   }
}

/* Send one call and read its reply. Returns 0, or -1 when the transport failed. */
static int
v3d_vali_call_once(struct v3d_vali_transport *transport,
                   const struct v3d_vali_call *call, void *args)
{
   union v3d_vali_message message;
   int status;

   memset(&message, 0, sizeof(message));
   if (transport->ops->prepare(transport->data, &message) != 0) {
      mesa_logw("v3d-vali: %s: the transport could not prepare the call (errno %d)",
                call->name, errno);
      return -1;
   }

   /* A failed send leaves nothing behind in the client. */
   if (call->send(transport->client, &message.base, args) != 0) {
      mesa_logw("v3d-vali: %s: the request could not be sent (errno %d)",
                call->name, errno);
      return -1;
   }

   if (transport->ops->await(transport->data, transport->client,
                             &message.base) != 0) {
      mesa_logw("v3d-vali: %s: waiting for the reply failed (errno %d)",
                call->name, errno);
      v3d_vali_call_abandon(transport, call, &message.base);
      return -1;
   }

   status = gracht_client_get_status(transport->client, &message.base);
   if (status != GRACHT_MESSAGE_COMPLETED) {
      mesa_logw("v3d-vali: %s: no reply arrived (message status %d)",
                call->name, status);
      v3d_vali_call_abandon(transport, call, &message.base);
      return -1;
   }

   if (call->read(transport->client, &message.base, args) != 0) {
      mesa_logw("v3d-vali: %s: the reply could not be read (errno %d)",
                call->name, errno);
      v3d_vali_call_abandon(transport, call, &message.base);
      return -1;
   }
   return 0;
}

int
v3d_vali_call_run(struct v3d_vali_transport *transport,
                  const struct v3d_vali_call *call, void *args,
                  unsigned *attempts)
{
   for (unsigned attempt = 1; attempt <= V3D_VALI_CALL_ATTEMPTS; attempt++) {
      if (v3d_vali_call_once(transport, call, args) == 0) {
         *attempts = attempt;
         return 0;
      }
   }

   mesa_loge("v3d-vali: %s: the graphics service did not answer", call->name);
   errno = EIO;
   return -1;
}

int
v3d_vali_call_status(const struct v3d_vali_call *call, oserr_t status)
{
   if (status == OS_EOK)
      return 0;

   mesa_logd("v3d-vali: %s: the graphics service answered status %u",
             call->name, (unsigned)status);
   errno = v3d_vali_errno_from_status(status);
   return -1;
}

int
v3d_vali_call_release_status(const struct v3d_vali_call *call, oserr_t status,
                             unsigned attempts)
{
   if (status == OS_ENOENT && attempts > 1) {
      mesa_logd("v3d-vali: %s: the repeated call found nothing, the first one "
                "was carried out", call->name);
      return 0;
   }
   return v3d_vali_call_status(call, status);
}
