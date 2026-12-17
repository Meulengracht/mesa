/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Private surface of the V3D device layer for Vali.
 *
 * The drivers never include this header. It exists for the host test in
 * testing/graphics. The test opens devices over its own connection to the
 * service. It reads the service references of the session, the context and
 * the buffers to check what the layer sent, and it submits test jobs on the
 * session of the layer and hands their completions to sync objects. The
 * layer's own submit path (v3d_vali_submit.c) uses the internal functions
 * behind this surface.
 *
 * Keep this surface small. Everything else stays inside the layer.
 */

#ifndef V3D_VALI_PRIVATE_H
#define V3D_VALI_PRIVATE_H

#include <stddef.h>
#include <stdint.h>

#include <gracht/client.h>

#include "ctt_graphics_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Bytes of room for one message context, see union v3d_vali_message. */
#define V3D_VALI_MESSAGE_SIZE 64

/*
 * Room for the message context of one call. Gracht reads the context through
 * its first member. A link may keep more data right behind it. The Vali link
 * keeps the address of the receiver there (struct vali_link_message). The
 * layer does not know which link is used, so it gives every call this much
 * room and lets the transport fill it in.
 */
union v3d_vali_message {
   struct gracht_message_context base;
   max_align_t alignment;
   unsigned char bytes[V3D_VALI_MESSAGE_SIZE];
};

/*
 * How the layer reaches the graphics service. The layer calls the generated
 * graphics bindings on the client, and asks the transport for the two things
 * that depend on where the service runs and how replies arrive.
 */
struct v3d_vali_transport_ops {
   /**
    * Prepare the message context of one call, so the call reaches the
    * graphics service. The context is zeroed before this is called.
    *
    * \return 0, or -1 with errno set. The call is then not sent.
    */
   int (*prepare)(void *data, union v3d_vali_message *message);

   /**
    * Wait until the reply of a sent call has arrived, or the transport knows
    * it will not arrive. The layer checks the message status afterwards.
    *
    * \return 0, or -1 with errno set when the transport failed.
    */
   int (*await)(void *data, gracht_client_t *client,
                struct gracht_message_context *context);

   /**
    * Let go of the transport. Called once, when the device closes or when
    * opening the device fails. The client must not be used afterwards.
    */
   void (*close)(void *data);
};

/* A connection to the graphics service. See struct v3d_vali_transport_ops. */
struct v3d_vali_transport {
   gracht_client_t *client;
   const struct v3d_vali_transport_ops *ops;
   void *data;
};

/**
 * Open a device over the given transport.
 *
 * Each device needs its own transport. The service gives each connection
 * one session, and an open on a connection that already has a session
 * returns that same session.
 *
 * \param transport Copied by the layer. The layer calls its close function
 *                  once, also when the open fails.
 * \return A device handle of 0 or more, or -1 with errno set.
 */
int v3d_vali_device_open_transport(const struct v3d_vali_transport *transport);

/**
 * Read the service references of a device: its session and the context the
 * layer created for it. Jobs of the device run on that context.
 *
 * \return 0, or -1 with errno EBADF for an unknown or closed device.
 */
int v3d_vali_device_references(int fd, struct ctt_graphicssessionref *session,
                               struct ctt_graphicsobjectref *context);

/**
 * Read the service references of a buffer: the buffer and its GPU mapping.
 *
 * \return 0, or -1 with errno EBADF for an unknown device, or EINVAL for an
 *         unknown buffer handle.
 */
int v3d_vali_buffer_references(int fd, uint32_t handle,
                               struct ctt_graphicsobjectref *buffer,
                               struct ctt_graphicsobjectref *mapping);

/**
 * Make a sync object name a completion of the session of this device. This is
 * the step a submission takes for its output sync object. The completion the
 * sync object named before is let go.
 *
 * The completion must come from a job the caller submitted on the session of
 * this device. On success the layer takes over the completion reference. It
 * releases it in the service when the last sync object or sync file that
 * names it lets go. Calling this again with the same completion, also for
 * another sync object, shares that one reference, as long as one of them
 * still names it. On failure the caller still holds the reference.
 *
 * \return 0, or -1 with errno EBADF for an unknown device, ENOENT for an
 *         unknown sync object, EINVAL for a reference that is not a
 *         completion, or ENOMEM.
 */
int v3d_vali_syncobj_set_completion(int fd, uint32_t handle,
                                    const struct ctt_graphicsobjectref *completion);

#ifdef __cplusplus
}
#endif

#endif /* V3D_VALI_PRIVATE_H */
