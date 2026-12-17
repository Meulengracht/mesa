/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Calls into the graphics service, for the V3D device layer for Vali.
 *
 * Each function makes one call of the graphics contract through the
 * generated client bindings and waits for its reply. The contracts are
 * protocols/contracts/graphics.gr and, for the V3D calls at the end of this
 * file, protocols/contracts/graphics_v3d.gr in the Vali repository.
 *
 * Every function returns 0 when the service answered OS_EOK. Otherwise it
 * returns -1 with errno set: the converted status of the service, or EIO
 * when the service could not be reached. Outputs are only written on success.
 *
 * A call that fails in the transport is sent once more, unchanged, before
 * the function gives up. The contract makes this safe:
 * - A create repeated with the same creation ID returns the same object.
 *   Callers must therefore give each create a new ID, and use that same ID
 *   for the whole call.
 * - Waits and queries are questions. Asking again changes nothing.
 * - A release or close that is repeated after its first reply was lost
 *   answers ENOENT. The object is gone either way, so that counts as success.
 * - A job submission repeated with the same request ID and the same bytes
 *   returns the completion of the job the first one started. The job does
 *   not run twice.
 */

#ifndef V3D_VALI_SERVICE_H
#define V3D_VALI_SERVICE_H

#include <stdint.h>

#include <os/types/grants.h>

#include "ctt_graphics_v3d_service.h"
#include "v3d_vali_private.h"

/* What every call in a session needs: the way to the service and the session. */
struct v3d_vali_session {
   struct v3d_vali_transport transport;
   struct ctt_graphicssessionref reference;
};

/**
 * Store barrier on the calling core, right before a job is sent. The bytes
 * the driver wrote into buffers reach memory before the GPU can start the
 * job. v3d_vali_service_submit_cl calls it. See v3d_vali_service.c.
 */
void v3d_vali_barrier_before_job(void);

/**
 * Read barrier on the calling core, after the layer learned that a job ended
 * and before the driver reads what the job wrote. The waits that answer that
 * a job ended (v3d_vali_service_wait_jobs and
 * v3d_vali_service_wait_completion) call it. See v3d_vali_service.c.
 */
void v3d_vali_barrier_after_job(void);

/** graphics.get_device for index 0, the device of this service. */
int v3d_vali_service_get_device(struct v3d_vali_transport *transport,
                                struct ctt_graphicsdeviceinfo *info);

/** graphics.open with the version the device reports. */
int v3d_vali_service_open(struct v3d_vali_transport *transport,
                          const struct ctt_graphicsdeviceinfo *device,
                          uint64_t features,
                          struct ctt_graphicssessionref *session);

/**
 * graphics.close. A session with jobs that have not ended answers EBUSY. It
 * stays closing in the service, and the service finishes the close when the
 * client disconnects.
 */
int v3d_vali_service_close(struct v3d_vali_session *session);

/** graphics.create_context with flags 0. */
int v3d_vali_service_create_context(struct v3d_vali_session *session,
                                    uint64_t creation_id,
                                    struct ctt_graphicsobjectref *context);

/** graphics.release_context. A context with jobs that have not ended answers EBUSY. */
int v3d_vali_service_release_context(struct v3d_vali_session *session,
                                     const struct ctt_graphicsobjectref *context);

/** graphics.create_buffer. The storage is zeroed. */
int v3d_vali_service_create_buffer(struct v3d_vali_session *session,
                                   uint64_t creation_id, uint64_t size,
                                   struct ctt_graphicsobjectref *buffer);

/** graphics.release_buffer. Also revokes the view token of the buffer. */
int v3d_vali_service_release_buffer(struct v3d_vali_session *session,
                                    const struct ctt_graphicsobjectref *buffer);

/** graphics.create_mapping. info receives the GPU address and length. */
int v3d_vali_service_create_mapping(struct v3d_vali_session *session,
                                    uint64_t creation_id,
                                    const struct ctt_graphicsobjectref *buffer,
                                    struct ctt_graphicsobjectref *mapping,
                                    struct ctt_graphicsmappinginfo *info);

/** graphics.release_mapping. */
int v3d_vali_service_release_mapping(struct v3d_vali_session *session,
                                     const struct ctt_graphicsobjectref *mapping);

/**
 * graphics.export_buffer_view with read and write access.
 *
 * \param token Receives the grant token, converted to the libos type and
 *              checked field by field. Fails with EPROTO when it is invalid.
 * \param size Receives the buffer size the service reports.
 */
int v3d_vali_service_export_view(struct v3d_vali_session *session,
                                 const struct ctt_graphicsobjectref *buffer,
                                 GrantToken_t *token, uint64_t *size);

/**
 * graphics.wait_jobs. Answers once every job of the session that was
 * accepted with a request ID at or below request_id has ended. Fails with
 * ETIME when the deadline passed first, and with EINVAL for 0 or a request
 * ID above that of the newest job the service accepted.
 */
int v3d_vali_service_wait_jobs(struct v3d_vali_session *session,
                               uint64_t request_id, uint64_t deadline);

/**
 * graphics.wait_completion. Fails with ETIME when the deadline passed before
 * the job ended.
 *
 * \param result Receives the result of the job when it has ended. A failed
 *               job has ended too, so this can be an error while the
 *               function returns 0.
 */
int v3d_vali_service_wait_completion(struct v3d_vali_session *session,
                                     const struct ctt_graphicsobjectref *completion,
                                     uint64_t deadline, oserr_t *result);

/** graphics.release_completion. */
int v3d_vali_service_release_completion(struct v3d_vali_session *session,
                                        const struct ctt_graphicsobjectref *completion);

/**
 * graphics.get_job_limits. limits receives the longest access list and the
 * longest dependency list one job may have in this session.
 */
int v3d_vali_service_get_job_limits(struct v3d_vali_session *session,
                                    struct ctt_graphicsjoblimits *limits);

/*
 * The calls of the graphics_v3d contract. Each one asks for version
 * V3D_VALI_V3D_VERSION. A service without the V3D extension answers
 * ENOTSUPPORTED, which becomes EOPNOTSUPP.
 */
#define V3D_VALI_V3D_VERSION 1

/** graphics_v3d.describe_gpu. info receives the identity registers and features. */
int v3d_vali_service_describe_gpu(struct v3d_vali_session *session,
                                  struct ctt_graphicsv3dinfo *info);

/**
 * graphics_v3d.submit_cl. On success the job was accepted, not run.
 *
 * \param request_id The request ID of the job. It must be larger than the
 *                   request ID of every job the session accepted before. A
 *                   rejected job uses no request ID, so the same ID can be
 *                   used again.
 * \param completion Receives the completion of the job. The caller holds it
 *                   and must release it in the service.
 */
int v3d_vali_service_submit_cl(struct v3d_vali_session *session,
                               const struct ctt_graphicsobjectref *context,
                               uint64_t request_id,
                               const struct ctt_graphicsv3dcommandlist *commands,
                               struct ctt_graphicsobjectref *completion);

#endif /* V3D_VALI_SERVICE_H */
