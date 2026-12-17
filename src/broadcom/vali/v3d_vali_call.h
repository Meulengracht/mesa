/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * One call of the graphics contract through the transport, for the V3D
 * device layer for Vali.
 *
 * A call is sent, its reply is awaited and read. A call that fails in the
 * transport is sent once more, unchanged. See v3d_vali_service.h for why the
 * graphics contract makes that safe.
 */

#ifndef V3D_VALI_CALL_H
#define V3D_VALI_CALL_H

#include <os/osdefs.h>

#include "v3d_vali_private.h"

/*
 * The two halves of one call of the graphics contract. args points to a
 * structure of the operation, with its inputs and room for its outputs.
 */
struct v3d_vali_call {
   const char *name;
   /* Send the request. Returns 0 when it was sent. */
   int (*send)(gracht_client_t *client, struct gracht_message_context *context,
               void *args);
   /* Read the reply into args. Returns 0 when it was read. */
   int (*read)(gracht_client_t *client, struct gracht_message_context *context,
               void *args);
};

/**
 * Make a call and read its reply. A call that fails in the transport is sent
 * once more, unchanged.
 *
 * \param attempts Receives the number of attempts it took. Release functions
 *                 use it to tell a repeated release from a release of an
 *                 unknown object.
 * \return 0 when a reply was read, or -1 with errno EIO.
 */
int v3d_vali_call_run(struct v3d_vali_transport *transport,
                      const struct v3d_vali_call *call, void *args,
                      unsigned *attempts);

/**
 * Turn the status of a reply into the libdrm convention.
 *
 * \return 0 for OS_EOK, otherwise -1 with errno set to the converted status.
 */
int v3d_vali_call_status(const struct v3d_vali_call *call, oserr_t status);

/**
 * The status of a release or close. When the first attempt was lost, the
 * service may already have carried it out, and the repeated call then
 * answers ENOENT. The object is gone in both cases, so that counts as 0.
 *
 * \return 0, or -1 with errno set as v3d_vali_call_status does.
 */
int v3d_vali_call_release_status(const struct v3d_vali_call *call,
                                 oserr_t status, unsigned attempts);

#endif /* V3D_VALI_CALL_H */
