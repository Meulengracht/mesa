/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Devices of the V3D device layer for Vali, and the locks of the layer.
 *
 * Locks:
 *
 * - The process lock protects what several devices share: the device table,
 *   the sync file table, the reference count of each device, the holder count
 *   of each completion and the completion list of each device. It is held
 *   only for short table changes. Nothing waits for the service while it is
 *   held, and no other lock is taken while it is held.
 * - Each device has one mutex. It protects everything else of the device and
 *   serializes every call into the service for that device. A request that
 *   needs both locks takes the device mutex first.
 *
 * One mutex per device is a first, simple choice. A thread that waits in
 * WAIT_BO or in a sync object wait holds the device lock for the whole wait,
 * so every other request on that device, also a submit from another context,
 * waits behind it. A SUBMIT_CL that finds every job slot of the service in
 * use waits for its newest job in the same way. That is a known limit of
 * this stage. Requests on other devices are not held back.
 */

#ifndef V3D_VALI_DEVICE_H
#define V3D_VALI_DEVICE_H

#include <stdint.h>

#include "c11/threads.h"
#include "util/list.h"
#include "v3d_vali_handles.h"
#include "v3d_vali_service.h"

/* What the device holds in the service. Requests are served only when READY. */
enum v3d_vali_device_state {
   /* Nothing is held in the service. A device is in this state before its
    * session opens, and again after it has been closed.
    */
   V3D_VALI_DEVICE_CLOSED,
   /* The session is open. The context is not created yet. */
   V3D_VALI_DEVICE_SESSION_OPEN,
   /* The session and the context exist. */
   V3D_VALI_DEVICE_READY,
};

/* Whether the device has asked the service which GPU it drives. */
enum v3d_vali_gpu_state {
   V3D_VALI_GPU_UNKNOWN,
   /* The answer of graphics_v3d.describe_gpu is kept in gpu. */
   V3D_VALI_GPU_DESCRIBED,
};

/* Whether the device has asked the service for its job limits. */
enum v3d_vali_job_limits_state {
   V3D_VALI_JOB_LIMITS_UNKNOWN,
   /* The answer of graphics.get_job_limits is kept in job_limits. */
   V3D_VALI_JOB_LIMITS_READ,
};

/*
 * When the CPU may use the client view of a buffer. Feature bit 3 of the
 * device description (graphics.get_device) decides, see rules 10 and 11 of
 * v3d_vali_buffer.c.
 */
enum v3d_vali_view_rule {
   /* Bit 3 is clear. Before CPU use of a buffer the layer waits for every
    * job that named it.
    */
   V3D_VALI_VIEWS_AFTER_JOBS,
   /* Bit 3 is set. The CPU may use a view at any time. */
   V3D_VALI_VIEWS_ANY_TIME,
};

struct v3d_vali_completion;

/*
 * One open device: a session with the graphics service and a context in it.
 *
 * lock: Serializes all requests on the device. See the top of this file.
 * state: What the device holds in the service. Device lock.
 * references: The device table holds one reference while the device is open.
 *             Each sync file holds one, and each request in progress holds
 *             one. The device is freed when the count reaches 0. Process lock.
 * session: The transport and the session reference. Device lock.
 * context: The context the device created. Valid in state READY. Device lock.
 * view_rule: When the CPU may use a client view. Read once from the device
 *             description at open. Device lock.
 * last_buffer_id, last_mapping_id: The last creation IDs used. Each create
 *             takes the next one. The contract wants them to increase within
 *             the session, each kind on its own. Device lock.
 * last_request_id: The last request ID a job submission used. Each new
 *             submission takes the next one. Device lock.
 * ended_request_id: Every job with a request ID at or below this one is
 *             known to have ended. WAIT_BO raises it, see v3d_vali_buffer.c.
 *             Device lock.
 * gpu_state, gpu: The GPU description, read once by the first GET_PARAM.
 *             The registers and features do not change while the service
 *             runs, so later requests answer from the copy. Device lock.
 * job_limits_state, job_limits: The job limits of the session, read once by
 *             the first SUBMIT_CL. Device lock.
 * newest_job: The completion of the newest job the device submitted, or
 *             NULL. The device is one holder of it. See v3d_vali_submit.c
 *             for why. The pointer is protected by the device lock, the
 *             holder count by the process lock.
 * buffers: Buffer handles, see v3d_vali_buffer.c. Device lock.
 * syncobjs: Sync object handles, see v3d_vali_syncobj.c. Device lock.
 * completions: The completion records of the device, see
 *             v3d_vali_completion.c. Process lock.
 */
struct v3d_vali_device {
   mtx_t lock;
   enum v3d_vali_device_state state;
   uint32_t references;
   struct v3d_vali_session session;
   struct ctt_graphicsobjectref context;
   enum v3d_vali_view_rule view_rule;
   uint64_t last_buffer_id;
   uint64_t last_mapping_id;
   uint64_t last_request_id;
   uint64_t ended_request_id;
   enum v3d_vali_gpu_state gpu_state;
   struct ctt_graphicsv3dinfo gpu;
   enum v3d_vali_job_limits_state job_limits_state;
   struct ctt_graphicsjoblimits job_limits;
   struct v3d_vali_completion *newest_job;
   struct v3d_vali_handle_table buffers;
   struct v3d_vali_handle_table syncobjs;
   struct list_head completions;
};

void v3d_vali_process_lock(void);
void v3d_vali_process_unlock(void);

/**
 * Find an open device and lock it for one request.
 *
 * \return The locked device, or NULL with errno EBADF for an unknown or
 *         closed device handle. Give it back with v3d_vali_device_unlock.
 */
struct v3d_vali_device *v3d_vali_device_lock(int fd);

/** End a request that v3d_vali_device_lock started. Keeps errno as it was. */
void v3d_vali_device_unlock(struct v3d_vali_device *device);

/** Add a reference to a device. The caller holds the process lock. */
void v3d_vali_device_add_reference_locked(struct v3d_vali_device *device);

/**
 * Drop a reference to a device. The last one frees the device.
 * The caller holds neither the process lock nor the device lock.
 */
void v3d_vali_device_drop_reference(struct v3d_vali_device *device);

#endif /* V3D_VALI_DEVICE_H */
