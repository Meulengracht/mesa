/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * The Vali transport of the V3D device layer: how v3d_vali_device_open
 * reaches the graphics service on Vali. Only the Vali build compiles this
 * file. The host test supplies its own transport through
 * v3d_vali_device_open_transport, and runs the driver search of
 * v3d_vali_discovery.c over its own link.
 *
 * Opening a device takes two steps:
 * 1. Find the graphics driver. The device manager (deviced) reports the
 *    devices that serve the graphics protocol, each with the IPC handle of
 *    its driver process. See v3d_vali_find_graphics_driver.
 * 2. Connect a Gracht client of the device and hand it to the layer. Every
 *    message of the device is sent to the driver's IPC handle.
 *
 * Each device gets its own Gracht client on its own IPC link. The process
 * client from the C library (GetGrachtClient) is not used, for two reasons:
 * - The service gives each connection one session, and an open on a
 *   connection that has a session returns that same session. Two devices on
 *   the process client would share one session, and closing one of them
 *   would close the other.
 * - The process client is shared with the rest of the process. A client of
 *   its own lets a call wait for its reply on the link directly.
 *
 * State: compiled for Vali. It has not run on Vali yet. The search and the
 * layer behind it are tested on the Linux host (testing/graphics).
 */

#include "v3d_vali.h"

#include <assert.h>
#include <errno.h>
#include <io.h>
#include <ioset.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <gracht/link/vali.h>
#include <os/services/lookup.h>

#include "util/log.h"
#include "v3d_vali_convert.h"
#include "v3d_vali_discovery.h"
#include "v3d_vali_private.h"

/* The protocol ID the V3D module announces for the graphics contract: the
 * low byte of the contract's service ID (16720, so 0x50). Nothing checks
 * that this ID is unique among the protocols of the system.
 */
#define V3D_VALI_GRAPHICS_PROTOCOL ((uint8_t)(SERVICE_CTT_GRAPHICS_ID & 0xFF))

#define V3D_VALI_NSEC_PER_MSEC UINT64_C(1000000)
#define V3D_VALI_NSEC_PER_SEC  UINT64_C(1000000000)

/*
 * How long v3d_vali_device_open looks for the graphics driver: 2 seconds.
 *
 * - When the driver is up, the device manager answers the question at once,
 *   with one event for each graphics device. That is one round trip, far
 *   below this time.
 * - A program that starts during boot may ask before the driver is up. The
 *   V3D module announces the protocol once the GPU serves, a moment after
 *   the device manager loaded it. Its broadcast then ends the search.
 * - The device manager sends no "end of list" event. On a machine without a
 *   graphics device every open waits the whole time before it fails with
 *   ENODEV. A library call must not hang a program for long, so this is
 *   much shorter than the 10 seconds of the board test program
 *   (testing/target/v3dtest), which is started during boot on purpose.
 * The same time also covers the wait for the device manager itself.
 */
#define V3D_VALI_DRIVER_SEARCH_NS (UINT64_C(2) * V3D_VALI_NSEC_PER_SEC)

/*
 * The Vali side of one device's connection.
 *
 * client: The Gracht client of this device. Shutting it down also frees its
 *         link.
 * driver: IPC handle of the process that runs the graphics service. Every
 *         message is sent there.
 */
struct v3d_vali_link {
   gracht_client_t *client;
   uuid_t driver;
};

/*
 * The Vali side of one driver search.
 *
 * deviced: IPC handle of the device manager. Every message of the search is
 *          sent there.
 * set:     An I/O set that reports when messages wait on the link of the
 *          search client. The search waits on it with its deadline.
 */
struct v3d_vali_search_link {
   uuid_t deviced;
   int set;
};

static_assert(sizeof(struct vali_link_message) <= sizeof(union v3d_vali_message),
              "union v3d_vali_message has no room for a Vali link message");

static int
v3d_vali_deviced_prepare(void *data, union v3d_vali_message *message)
{
   struct v3d_vali_search_link *search_link = data;
   struct vali_link_message link_message =
      VALI_MSG_INIT_HANDLE(search_link->deviced);

   /* The Vali link reads the receiver address that follows the context. */
   memcpy(message->bytes, &link_message, sizeof(link_message));
   return 0;
}

/*
 * Turn a deadline in nanoseconds on the monotonic clock into the timespec
 * that ioset_wait takes. ioset_wait counts on the same clock.
 */
static void
v3d_vali_deadline_timespec(uint64_t deadline, struct timespec *until)
{
   until->tv_sec = (time_t)(deadline / V3D_VALI_NSEC_PER_SEC);
   until->tv_nsec = (long)(deadline % V3D_VALI_NSEC_PER_SEC);
}

/*
 * Receive on the search client. Gracht has no wait for events with a
 * deadline, so the search waits on an I/O set of the client's link with
 * ioset_wait, and handles the messages without blocking once they are there.
 */
static int
v3d_vali_deviced_receive(void *data, gracht_client_t *client,
                         uint64_t deadline)
{
   struct v3d_vali_search_link *search_link = data;
   struct ioset_event event;
   struct timespec until;
   unsigned handled = 0;
   uint64_t now;

   /* Without GRACHT_MESSAGE_BLOCK the call returns -1 as soon as the link
    * has nothing more. It also returns -1 for a message the client dropped,
    * which may leave messages behind it. The set is level triggered, so the
    * wait below returns at once for those.
    */
   while (gracht_client_wait_message(client, NULL, 0) == 0)
      handled++;
   if (handled > 0)
      return 0;

   if (v3d_vali_monotonic_now(&now) != 0)
      return -1;
   if (now >= deadline)
      return 0;
   v3d_vali_deadline_timespec(deadline, &until);

   if (ioset_wait(search_link->set, &event, 1, &until) < 0) {
      /* A passed deadline is not a failure. The search checks the deadline
       * itself.
       */
      if (errno == ETIME || errno == ETIMEDOUT || errno == EINTR)
         return 0;
      mesa_loge("v3d-vali: waiting for the device manager's events failed "
                "(errno %d)", errno);
      return -1;
   }
   return 0;
}

static const struct v3d_vali_discovery_ops v3d_vali_deviced_ops = {
   .prepare = v3d_vali_deviced_prepare,
   .receive = v3d_vali_deviced_receive,
};

/*
 * Make sure the device manager has registered its IPC handle, and wait for
 * it until the deadline if it has not. Returns its handle, or UUID_INVALID
 * with errno set.
 */
static uuid_t
v3d_vali_find_deviced(uint64_t deadline)
{
   uuid_t deviced;
   uint64_t now;
   uint64_t wait_ms;
   oserr_t status;

   deviced = OSServiceGetDevice();
   if (deviced != UUID_INVALID)
      return deviced;

   if (v3d_vali_monotonic_now(&now) != 0)
      return UUID_INVALID;

   /* A wait of 0 milliseconds means "forever" to OSServiceWaitForDevice. */
   wait_ms = now < deadline ? (deadline - now) / V3D_VALI_NSEC_PER_MSEC : 0;
   if (wait_ms == 0)
      wait_ms = 1;

   status = OSServiceWaitForDevice((size_t)wait_ms);
   if (status != OS_EOK) {
      mesa_loge("v3d-vali: the device manager did not appear (status %u)",
                (unsigned)status);
      errno = ENODEV;
      return UUID_INVALID;
   }

   deviced = OSServiceGetDevice();
   if (deviced == UUID_INVALID) {
      mesa_loge("v3d-vali: the device manager has no IPC handle");
      errno = ENODEV;
   }
   return deviced;
}

/*
 * Create and connect a Gracht client on a new IPC link.
 *
 * \param context Passed to every event handler of the client. See
 *                gracht_client_configuration_set_context.
 * \return The client, or NULL with errno set.
 */
static gracht_client_t *
v3d_vali_link_connect(void *context)
{
   gracht_client_configuration_t configuration;
   struct gracht_link_vali *link;
   gracht_client_t *client;

   if (gracht_link_vali_create(&link) != 0) {
      mesa_loge("v3d-vali: creating an IPC link failed (errno %d)", errno);
      return NULL;
   }

   gracht_client_configuration_init(&configuration);
   gracht_client_configuration_set_link(&configuration,
                                        (struct gracht_link *)link);
   gracht_client_configuration_set_context(&configuration, context);
   if (gracht_client_create(&configuration, &client) != 0) {
      /* Gracht has no public call that frees a link without its client, so
       * the link is lost here.
       */
      mesa_loge("v3d-vali: creating a Gracht client failed (errno %d)", errno);
      return NULL;
   }

   if (gracht_client_connect(client) != 0) {
      mesa_loge("v3d-vali: connecting the Gracht client failed (errno %d)",
                errno);
      gracht_client_shutdown(client);
      return NULL;
   }
   return client;
}

/*
 * Run the search on a connected search client: watch its link with an I/O
 * set, then search. Returns 0 with the driver's IPC handle, or -1 with errno
 * set.
 */
static int
v3d_vali_search_on_client(struct v3d_vali_discovery *search,
                          gracht_client_t *client, uuid_t deviced,
                          uint64_t deadline, uuid_t *driver)
{
   struct v3d_vali_search_link search_link;
   struct ioset_event watch;
   uuid_t device;
   int result;
   int error;

   search_link.deviced = deviced;
   search_link.set = ioset(0);
   if (search_link.set < 0) {
      mesa_loge("v3d-vali: creating an I/O set failed (errno %d)", errno);
      return -1;
   }

   /* Level triggered: the wait returns at once while bytes wait on the link. */
   memset(&watch, 0, sizeof(watch));
   watch.events = IOSETIN | IOSETLVT;
   watch.data.iod = gracht_client_iod(client);
   if (ioset_ctrl(search_link.set, IOSET_ADD, gracht_client_iod(client),
                  &watch) != 0) {
      error = errno;
      mesa_loge("v3d-vali: watching the search link failed (errno %d)", error);
      close(search_link.set);
      errno = error;
      return -1;
   }

   result = v3d_vali_discovery_run(search, client, &v3d_vali_deviced_ops,
                                   &search_link, V3D_VALI_GRAPHICS_PROTOCOL,
                                   deadline, &device, driver);
   error = errno;
   if (close(search_link.set) != 0) {
      mesa_logw("v3d-vali: closing the I/O set of the search failed "
                "(errno %d)", errno);
   }

   if (result != 0) {
      errno = error;
      return -1;
   }
   mesa_logd("v3d-vali: graphics device %u found, driver %u", device, *driver);
   return 0;
}

/*
 * Find the IPC handle of the process that runs the graphics service, through
 * the device manager's events. See v3d_vali_discovery.h for the steps.
 *
 * The search runs on a Gracht client of its own, created here and shut down
 * when the search ends. The device gets a second client afterwards. Why:
 * - The context of a Gracht client is set once, when the client is created,
 *   and it is how an event handler reaches its state. The search client's
 *   context is the search. The device's client keeps its context free, for
 *   events the layer may receive from the graphics service later.
 * - When the search client is shut down, its link goes with it. An event of
 *   the device manager that is still on its way then has no receiver at all,
 *   and can never reach the device's client or the search state, which lives
 *   on this stack.
 * - The device's client only ever talks to the graphics driver.
 * The cost is one more IPC link for each device open, which is rare.
 *
 * Returns 0, or -1 with errno set: ENODEV when no graphics device was
 * announced before the deadline or the device manager cannot be reached.
 */
static int
v3d_vali_find_graphics_driver(uuid_t *driver)
{
   struct v3d_vali_discovery search;
   gracht_client_t *client;
   uint64_t deadline;
   uuid_t deviced;
   int result;
   int error;

   if (v3d_vali_deadline_after(V3D_VALI_DRIVER_SEARCH_NS, &deadline) != 0)
      return -1;

   deviced = v3d_vali_find_deviced(deadline);
   if (deviced == UUID_INVALID)
      return -1;

   client = v3d_vali_link_connect(&search);
   if (client == NULL)
      return -1;

   result = v3d_vali_search_on_client(&search, client, deviced, deadline,
                                      driver);
   error = errno;

   /* Shutting the client down also closes and frees its link. */
   gracht_client_shutdown(client);
   if (result != 0) {
      errno = error;
      return -1;
   }
   return 0;
}

static int
v3d_vali_link_prepare(void *data, union v3d_vali_message *message)
{
   struct v3d_vali_link *link = data;
   struct vali_link_message link_message = VALI_MSG_INIT_HANDLE(link->driver);

   /* The Vali link reads the receiver address that follows the context. */
   memcpy(message->bytes, &link_message, sizeof(link_message));
   return 0;
}

static int
v3d_vali_link_await(void *data, gracht_client_t *client,
                    struct gracht_message_context *context)
{
   (void)data;

   /* The device lock lets one call at a time use this client, so the call
    * itself receives from the link until its reply is in. That is the
    * synchronous mode, without GRACHT_AWAIT_ASYNC.
    */
   return gracht_client_await(client, context, 0);
}

static void
v3d_vali_link_close(void *data)
{
   struct v3d_vali_link *link = data;

   /* Shutting the client down also closes and frees its link. */
   gracht_client_shutdown(link->client);
   free(link);
}

static const struct v3d_vali_transport_ops v3d_vali_link_ops = {
   .prepare = v3d_vali_link_prepare,
   .await = v3d_vali_link_await,
   .close = v3d_vali_link_close,
};

int
v3d_vali_device_open(void)
{
   struct v3d_vali_transport transport;
   struct v3d_vali_link *link;
   uuid_t driver;

   if (v3d_vali_find_graphics_driver(&driver) != 0)
      return -1;

   link = calloc(1, sizeof(*link));
   if (link == NULL) {
      errno = ENOMEM;
      return -1;
   }

   /* The device's client gets no context. See
    * v3d_vali_find_graphics_driver.
    */
   link->driver = driver;
   link->client = v3d_vali_link_connect(NULL);
   if (link->client == NULL) {
      free(link);
      return -1;
   }

   /* The layer takes the transport over and closes it, also on failure. */
   transport.client = link->client;
   transport.ops = &v3d_vali_link_ops;
   transport.data = link;
   return v3d_vali_device_open_transport(&transport);
}
