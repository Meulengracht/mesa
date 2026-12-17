/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Finding a driver through the device manager, for the V3D device layer for
 * Vali. See v3d_vali_discovery.h.
 */

#include "v3d_vali_discovery.h"

#include <errno.h>
#include <string.h>

#include "util/log.h"
#include "v3d_vali_convert.h"

#include "sys_device_service_client.h"

/*
 * A protocol_device event. The context is the search, see
 * v3d_vali_discovery.h. Only the first event for the protocol during the
 * search is taken. A driver can be reported twice, once in the answer to the
 * question and once in the broadcast of its announcement.
 */
static void
v3d_vali_discovery_on_device(gracht_client_t *client, void *context,
                             const uuid_t device, const uuid_t driver,
                             const uint8_t protocol)
{
   struct v3d_vali_discovery *search = context;

   (void)client;
   search->events++;
   if (search->state != V3D_VALI_DISCOVERY_WAITING ||
       protocol != search->protocol)
      return;

   search->device = device;
   search->driver = driver;
   search->state = V3D_VALI_DISCOVERY_FOUND;
}

/* The search only listens for protocol_device. device_update is dropped. */
static const struct sys_device_client_events v3d_vali_discovery_events = {
   .protocol_device = v3d_vali_discovery_on_device,
};

/*
 * Prepare the message context of one message to the device manager.
 * Returns 0, or -1 with errno set.
 */
static int
v3d_vali_discovery_prepare(const struct v3d_vali_discovery_ops *ops,
                           void *data, const char *name,
                           union v3d_vali_message *message)
{
   memset(message, 0, sizeof(*message));
   if (ops->prepare(data, message) != 0) {
      mesa_logw("v3d-vali: %s: the message to the device manager could not "
                "be prepared (errno %d)", name, errno);
      return -1;
   }
   return 0;
}

/* Subscribe to the device manager's events. Returns 0, or -1 with errno EIO. */
static int
v3d_vali_discovery_subscribe(gracht_client_t *client,
                             const struct v3d_vali_discovery_ops *ops,
                             void *data)
{
   union v3d_vali_message message;

   if (v3d_vali_discovery_prepare(ops, data, "subscribe", &message) != 0) {
      errno = EIO;
      return -1;
   }
   if (sys_device_subscribe(client, &message.base) != 0) {
      mesa_loge("v3d-vali: subscribing to the device manager's events failed "
                "(errno %d)", errno);
      errno = EIO;
      return -1;
   }
   return 0;
}

/*
 * Stop the device manager's events. A failure is only logged: the search is
 * over either way, and the event table is removed right after, so a late
 * event is dropped by the client.
 */
static void
v3d_vali_discovery_unsubscribe(gracht_client_t *client,
                               const struct v3d_vali_discovery_ops *ops,
                               void *data)
{
   union v3d_vali_message message;

   if (v3d_vali_discovery_prepare(ops, data, "unsubscribe", &message) != 0)
      return;
   if (sys_device_unsubscribe(client, &message.base) != 0) {
      mesa_logw("v3d-vali: unsubscribing from the device manager's events "
                "failed (errno %d)", errno);
   }
}

/*
 * Ask the device manager for the devices of the protocol. It answers with
 * events. Returns 0, or -1 with errno EIO.
 */
static int
v3d_vali_discovery_ask(struct v3d_vali_discovery *search,
                       gracht_client_t *client,
                       const struct v3d_vali_discovery_ops *ops, void *data)
{
   union v3d_vali_message message;

   if (v3d_vali_discovery_prepare(ops, data, "get_devices_by_protocol",
                                  &message) != 0) {
      errno = EIO;
      return -1;
   }
   if (sys_device_get_devices_by_protocol(client, &message.base,
                                          search->protocol) != 0) {
      mesa_loge("v3d-vali: asking the device manager for the devices of "
                "protocol %u failed (errno %d)", search->protocol, errno);
      errno = EIO;
      return -1;
   }
   return 0;
}

/*
 * Receive until the handler has found a device or the deadline has passed.
 * Returns 0 when a device was found, or -1 with errno set.
 */
static int
v3d_vali_discovery_wait(struct v3d_vali_discovery *search,
                        gracht_client_t *client,
                        const struct v3d_vali_discovery_ops *ops, void *data,
                        uint64_t deadline)
{
   uint64_t now;

   while (search->state == V3D_VALI_DISCOVERY_WAITING) {
      if (v3d_vali_monotonic_now(&now) != 0)
         return -1;

      if (now >= deadline) {
         mesa_loge("v3d-vali: no device of protocol %u was announced before "
                   "the deadline (%u device events of other protocols)",
                   search->protocol, search->events);
         errno = ENODEV;
         return -1;
      }

      if (ops->receive(data, client, deadline) != 0) {
         mesa_loge("v3d-vali: receiving the device manager's events failed "
                   "(errno %d)", errno);
         errno = EIO;
         return -1;
      }
   }
   return 0;
}

/*
 * The steps between registering the event table and removing it again: see
 * v3d_vali_discovery.h. Returns 0 when a device was found, or -1 with errno
 * set.
 */
static int
v3d_vali_discovery_search(struct v3d_vali_discovery *search,
                          gracht_client_t *client,
                          const struct v3d_vali_discovery_ops *ops, void *data,
                          uint64_t deadline)
{
   /* Subscribe before asking, so a driver that announces the protocol
    * between the two messages is reported by its broadcast.
    */
   if (v3d_vali_discovery_subscribe(client, ops, data) != 0)
      return -1;
   if (v3d_vali_discovery_ask(search, client, ops, data) != 0)
      return -1;
   return v3d_vali_discovery_wait(search, client, ops, data, deadline);
}

int
v3d_vali_discovery_run(struct v3d_vali_discovery *search,
                       gracht_client_t *client,
                       const struct v3d_vali_discovery_ops *ops, void *data,
                       uint8_t protocol, uint64_t deadline, uuid_t *device,
                       uuid_t *driver)
{
   int result;
   int error;

   search->protocol = protocol;
   search->state = V3D_VALI_DISCOVERY_WAITING;
   search->events = 0;
   search->device = UUID_INVALID;
   search->driver = UUID_INVALID;

   if (sys_device_client_register(client, &v3d_vali_discovery_events) != 0) {
      error = errno;
      mesa_loge("v3d-vali: registering the device manager's events failed "
                "(errno %d)", error);
      search->state = V3D_VALI_DISCOVERY_ENDED;
      errno = error;
      return -1;
   }

   result = v3d_vali_discovery_search(search, client, ops, data, deadline);
   error = errno;

   /* Unsubscribe also when the subscribe failed. A send that reported a
    * failure may still have reached the device manager, and an unsubscribe
    * without a subscription does no harm there. Then remove the event table,
    * so an event that is still on its way is dropped by the client and never
    * reaches the search, whose storage the caller may free after this.
    */
   v3d_vali_discovery_unsubscribe(client, ops, data);
   sys_device_client_unregister(client);
   search->state = V3D_VALI_DISCOVERY_ENDED;

   if (result != 0) {
      errno = error;
      return -1;
   }

   mesa_logd("v3d-vali: device %u serves protocol %u, its driver is %u",
             search->device, search->protocol, search->driver);
   *device = search->device;
   *driver = search->driver;
   return 0;
}
