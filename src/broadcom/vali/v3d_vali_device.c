/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Devices of the V3D device layer for Vali: open, close, the device table
 * and the locks. See v3d_vali_device.h for the lock rules.
 *
 * Opening a device takes three things from the graphics service, in this
 * order: the device description, a session and a context in that session.
 * The device state records how far it got, and v3d_vali_device_give_back
 * gives back exactly that much, in the reverse order.
 */

#include "v3d_vali_device.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>

#include "util/log.h"
#include "v3d_vali.h"
#include "v3d_vali_buffer.h"
#include "v3d_vali_submit.h"
#include "v3d_vali_sync.h"

/*
 * Feature bits of the graphics contract the layer needs. The meaning is
 * given in protocols/contracts/graphics.gr:
 *    bit 0: managed buffers, stable completion references and waits
 *    bit 1: GPU mappings at fixed addresses
 *    bit 2: client views of buffers
 * Bit 3 is not needed, but the layer reads it:
 *    bit 3: the client views need no CPU access calls and no wait for jobs
 *           before CPU use (enum v3d_vali_view_rule)
 */
#define V3D_VALI_FEATURE_BUFFERS        (UINT64_C(1) << 0)
#define V3D_VALI_FEATURE_MAPPINGS       (UINT64_C(1) << 1)
#define V3D_VALI_FEATURE_CLIENT_VIEWS   (UINT64_C(1) << 2)
#define V3D_VALI_FEATURE_VIEWS_ANY_TIME (UINT64_C(1) << 3)
#define V3D_VALI_REQUIRED_FEATURES                                  \
   (V3D_VALI_FEATURE_BUFFERS | V3D_VALI_FEATURE_MAPPINGS |          \
    V3D_VALI_FEATURE_CLIENT_VIEWS)

/* Creation ID of the one context of a session. */
#define V3D_VALI_CONTEXT_CREATION_ID 1

static once_flag v3d_vali_process_once = ONCE_FLAG_INIT;
static mtx_t v3d_vali_process_mutex;
/* All open devices. Process lock. */
static struct v3d_vali_handle_table v3d_vali_devices;

static void
v3d_vali_process_init(void)
{
   /* call_once cannot report a failure. A plain mutex does not fail to
    * initialize on Vali or with pthreads, so a failure is only logged.
    */
   if (mtx_init(&v3d_vali_process_mutex, mtx_plain) != thrd_success)
      mesa_loge("v3d-vali: the process lock could not be initialized");
}

void
v3d_vali_process_lock(void)
{
   call_once(&v3d_vali_process_once, v3d_vali_process_init);
   mtx_lock(&v3d_vali_process_mutex);
}

void
v3d_vali_process_unlock(void)
{
   mtx_unlock(&v3d_vali_process_mutex);
}

/* Allocate a device that holds nothing yet. Returns NULL with errno set. */
static struct v3d_vali_device *
v3d_vali_device_create(const struct v3d_vali_transport *transport)
{
   struct v3d_vali_device *device;

   device = calloc(1, sizeof(*device));
   if (device == NULL) {
      errno = ENOMEM;
      return NULL;
   }

   if (mtx_init(&device->lock, mtx_plain) != thrd_success) {
      free(device);
      errno = ENOMEM;
      return NULL;
   }

   device->state = V3D_VALI_DEVICE_CLOSED;
   device->references = 1;
   device->session.transport = *transport;
   device->view_rule = V3D_VALI_VIEWS_AFTER_JOBS;
   device->gpu_state = V3D_VALI_GPU_UNKNOWN;
   device->job_limits_state = V3D_VALI_JOB_LIMITS_UNKNOWN;
   device->newest_job = NULL;
   v3d_vali_handles_init(&device->buffers);
   v3d_vali_handles_init(&device->syncobjs);
   list_inithead(&device->completions);
   return device;
}

/* Free a device that holds nothing any more. */
static void
v3d_vali_device_free(struct v3d_vali_device *device)
{
   assert(device->state == V3D_VALI_DEVICE_CLOSED);
   assert(device->newest_job == NULL);
   assert(list_is_empty(&device->completions));

   v3d_vali_handles_fini(&device->buffers);
   v3d_vali_handles_fini(&device->syncobjs);
   mtx_destroy(&device->lock);
   free(device);
}

/*
 * Take the device description, the session and the context from the
 * service. On failure the state tells what was taken.
 * Returns 0, or -1 with errno set.
 */
static int
v3d_vali_device_start(struct v3d_vali_device *device)
{
   struct ctt_graphicsdeviceinfo info;

   if (v3d_vali_service_get_device(&device->session.transport, &info) != 0) {
      mesa_loge("v3d-vali: the graphics service did not describe its device "
                "(errno %d)", errno);
      return -1;
   }

   if ((info.Features & V3D_VALI_REQUIRED_FEATURES) != V3D_VALI_REQUIRED_FEATURES) {
      mesa_loge("v3d-vali: the graphics device lacks buffers, GPU mappings or "
                "client views (features 0x%llx)",
                (unsigned long long)info.Features);
      errno = ENODEV;
      return -1;
   }

   /* Bit 3 is not asked for in the open: a device works without it. */
   if ((info.Features & V3D_VALI_FEATURE_VIEWS_ANY_TIME) != 0)
      device->view_rule = V3D_VALI_VIEWS_ANY_TIME;
   else
      device->view_rule = V3D_VALI_VIEWS_AFTER_JOBS;

   if (v3d_vali_service_open(&device->session.transport, &info,
                             V3D_VALI_REQUIRED_FEATURES,
                             &device->session.reference) != 0) {
      mesa_loge("v3d-vali: the graphics service refused a session (errno %d)",
                errno);
      return -1;
   }
   device->state = V3D_VALI_DEVICE_SESSION_OPEN;

   if (v3d_vali_service_create_context(&device->session,
                                       V3D_VALI_CONTEXT_CREATION_ID,
                                       &device->context) != 0) {
      mesa_loge("v3d-vali: the graphics service refused a context (errno %d)",
                errno);
      return -1;
   }
   device->state = V3D_VALI_DEVICE_READY;
   return 0;
}

/*
 * Give back what the device state says the device holds, and let go of the
 * transport. Called once for each device: when the open fails, or when the
 * device closes.
 *
 * Jobs that have not ended keep the context and the session busy, and the
 * service answers EBUSY. That is not a failure. The session stays closing in
 * the service, and the service finishes the close when the transport
 * disconnects. Buffers and completions such jobs use stay alive until then.
 *
 * Returns 0, or -1 with errno set from the first failure.
 */
static int
v3d_vali_device_give_back(struct v3d_vali_device *device)
{
   int error = 0;

   if (device->state == V3D_VALI_DEVICE_READY) {
      if (v3d_vali_service_release_context(&device->session,
                                           &device->context) != 0) {
         if (errno == EBUSY) {
            mesa_logd("v3d-vali: the context still has jobs, the session "
                      "close finishes it");
         } else {
            mesa_loge("v3d-vali: releasing the context failed (errno %d)", errno);
            error = errno;
         }
      }
      device->state = V3D_VALI_DEVICE_SESSION_OPEN;
   }

   if (device->state == V3D_VALI_DEVICE_SESSION_OPEN) {
      if (v3d_vali_service_close(&device->session) != 0) {
         if (errno == EBUSY) {
            mesa_logd("v3d-vali: the session still has jobs, the service "
                      "closes it when they end");
         } else {
            mesa_loge("v3d-vali: closing the session failed (errno %d)", errno);
            if (error == 0)
               error = errno;
         }
      }
      device->state = V3D_VALI_DEVICE_CLOSED;
   }

   device->session.transport.ops->close(device->session.transport.data);

   if (error != 0) {
      errno = error;
      return -1;
   }
   return 0;
}

/*
 * Undo a device open that failed after the device was created.
 * Keeps the errno of the failure that stopped the open.
 */
static void
v3d_vali_device_abort_open(struct v3d_vali_device *device)
{
   int error = errno;

   if (v3d_vali_device_give_back(device) != 0)
      mesa_loge("v3d-vali: undoing a failed open failed too (errno %d)", errno);
   v3d_vali_device_free(device);
   errno = error;
}

int
v3d_vali_device_open_transport(const struct v3d_vali_transport *transport)
{
   struct v3d_vali_device *device;
   uint32_t handle;

   device = v3d_vali_device_create(transport);
   if (device == NULL) {
      mesa_loge("v3d-vali: no memory for a device");
      transport->ops->close(transport->data);
      return -1;
   }

   if (v3d_vali_device_start(device) != 0) {
      v3d_vali_device_abort_open(device);
      return -1;
   }

   v3d_vali_process_lock();
   handle = v3d_vali_handles_add(&v3d_vali_devices, device);
   v3d_vali_process_unlock();
   if (handle == 0) {
      mesa_loge("v3d-vali: no device handle left (errno %d)", errno);
      v3d_vali_device_abort_open(device);
      return -1;
   }
   return (int)handle;
}

int
v3d_vali_device_close(int fd)
{
   struct v3d_vali_device *device;
   int result;
   int error;

   /* Remove the handle first, so no new request can find the device. */
   v3d_vali_process_lock();
   device = v3d_vali_handles_remove(&v3d_vali_devices, (uint32_t)fd);
   v3d_vali_process_unlock();
   if (device == NULL) {
      errno = EBADF;
      return -1;
   }

   /* Requests that found the device earlier finish before this lock is taken.
    * Buffers, sync objects and the newest job go first, while the session
    * still exists to release them in.
    */
   mtx_lock(&device->lock);
   v3d_vali_buffer_close_all(device);
   v3d_vali_syncobj_destroy_all(device);
   v3d_vali_submit_close(device);
   result = v3d_vali_device_give_back(device);
   error = errno;
   mtx_unlock(&device->lock);

   /* Drop the reference of the device table. Sync files that still name
    * completions of this device keep it until they are closed.
    */
   v3d_vali_device_drop_reference(device);
   errno = error;
   return result;
}

struct v3d_vali_device *
v3d_vali_device_lock(int fd)
{
   struct v3d_vali_device *device;

   v3d_vali_process_lock();
   device = v3d_vali_handles_find(&v3d_vali_devices, (uint32_t)fd);
   if (device != NULL)
      v3d_vali_device_add_reference_locked(device);
   v3d_vali_process_unlock();

   if (device == NULL) {
      errno = EBADF;
      return NULL;
   }

   /* This check only matters when another thread closes the device while
    * this request waits for its lock. Close removes the handle first, so a
    * single thread never gets here with a closed device. No test covers it.
    */
   mtx_lock(&device->lock);
   if (device->state != V3D_VALI_DEVICE_READY) {
      mtx_unlock(&device->lock);
      v3d_vali_device_drop_reference(device);
      errno = EBADF;
      return NULL;
   }
   return device;
}

void
v3d_vali_device_unlock(struct v3d_vali_device *device)
{
   /* Callers unlock right after a failure, and return its errno. */
   int error = errno;

   mtx_unlock(&device->lock);
   v3d_vali_device_drop_reference(device);
   errno = error;
}

void
v3d_vali_device_add_reference_locked(struct v3d_vali_device *device)
{
   device->references++;
}

void
v3d_vali_device_drop_reference(struct v3d_vali_device *device)
{
   uint32_t references;

   v3d_vali_process_lock();
   references = --device->references;
   v3d_vali_process_unlock();

   if (references == 0)
      v3d_vali_device_free(device);
}

int
v3d_vali_device_references(int fd, struct ctt_graphicssessionref *session,
                           struct ctt_graphicsobjectref *context)
{
   struct v3d_vali_device *device;

   if (session == NULL || context == NULL) {
      errno = EINVAL;
      return -1;
   }

   device = v3d_vali_device_lock(fd);
   if (device == NULL)
      return -1;

   *session = device->session.reference;
   *context = device->context;
   v3d_vali_device_unlock(device);
   return 0;
}
