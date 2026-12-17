/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Finding a driver through the device manager, for the V3D device layer for
 * Vali.
 *
 * The device manager (deviced, contract sys_device) has no call that answers
 * "which driver serves this protocol" with a reply. It answers
 * get_devices_by_protocol with one protocol_device event for each device it
 * knows now that serves the protocol. It sends the same event to every
 * subscriber when a driver announces a protocol later. Each event carries the
 * device ID and the IPC handle of the driver process.
 *
 * A search on one Gracht client:
 * 1. Register the sys_device event table on the client.
 * 2. Subscribe to the device manager's events. This comes before the
 *    question, so a driver that announces the protocol between the two
 *    messages is still reported.
 * 3. Ask for the devices of the protocol.
 * 4. Receive on the client until the first event for the protocol arrives,
 *    or the deadline passes. Events for other protocols are counted and
 *    dropped.
 * 5. Unsubscribe and unregister the event table. Both happen on every path
 *    after the table was registered, also when a step failed.
 *
 * There is no "end of list" event. A search for a protocol that no device
 * serves ends only at the deadline.
 *
 * The search keeps no global state. Its state is struct v3d_vali_discovery,
 * which the event handler reaches through the context of the client. So the
 * client must be created with that structure as its context
 * (gracht_client_configuration_set_context). Gracht passes the context to
 * every event handler of the client.
 */

#ifndef V3D_VALI_DISCOVERY_H
#define V3D_VALI_DISCOVERY_H

#include <stdint.h>

#include <gracht/client.h>
#include <os/osdefs.h>

#include "v3d_vali_private.h"

/* Where one search stands. */
enum v3d_vali_discovery_state {
   /* Events for the protocol are taken. */
   V3D_VALI_DISCOVERY_WAITING,
   /* The first event for the protocol has arrived. Later events are dropped. */
   V3D_VALI_DISCOVERY_FOUND,
   /* The search has returned. Every event is dropped. */
   V3D_VALI_DISCOVERY_ENDED,
};

/*
 * The state of one search. v3d_vali_discovery_run fills in every field. The
 * caller only provides the storage, which must stay valid while the search
 * runs.
 *
 * protocol: The protocol ID searched for.
 * state:    See enum v3d_vali_discovery_state.
 * events:   protocol_device events received during the search, for every
 *           protocol. Used in the log message of a search that finds
 *           nothing.
 * device:   The device of the first event for the protocol.
 * driver:   The IPC handle of the driver process of that device.
 */
struct v3d_vali_discovery {
   uint8_t protocol;
   enum v3d_vali_discovery_state state;
   unsigned events;
   uuid_t device;
   uuid_t driver;
};

/*
 * How a search reaches the device manager and receives its events. The two
 * functions depend on the link of the client: on Vali the IPC link, in the
 * host test a socket.
 */
struct v3d_vali_discovery_ops {
   /**
    * Prepare the message context of one message to the device manager, so
    * the message reaches it. The context is zeroed before this is called.
    *
    * \return 0, or -1 with errno set. The message is then not sent.
    */
   int (*prepare)(void *data, union v3d_vali_message *message);

   /**
    * Receive and handle the messages that arrive on the client, until at
    * least one was handled or the deadline has passed. Events reach the
    * handlers of the client while this runs. The search checks the deadline
    * itself afterwards, so this may also return early, for example after a
    * message that the client dropped.
    *
    * \param deadline Absolute time on the monotonic clock in nanoseconds.
    * \return 0, or -1 with errno set when the link failed.
    */
   int (*receive)(void *data, gracht_client_t *client, uint64_t deadline);
};

/**
 * Find the first device of a protocol and the IPC handle of its driver.
 *
 * The client must be connected, and created with search as its context. No
 * other sys_device event table may be registered on it, because the search
 * replaces it and removes it again at the end. Only this search may receive
 * on the client while it runs.
 *
 * \param search   Storage for the state of the search. See
 *                 struct v3d_vali_discovery.
 * \param client   The client the messages are sent and the events received on.
 * \param ops      See struct v3d_vali_discovery_ops.
 * \param data     Passed to the functions in ops.
 * \param protocol The protocol ID. A driver announces the low byte of the
 *                 service ID of the contract it serves.
 * \param deadline Absolute time on the monotonic clock in nanoseconds at
 *                 which the search gives up.
 * \param device   Receives the device ID on success.
 * \param driver   Receives the IPC handle of the driver on success.
 * \return 0 when a device was found. -1 with errno ENODEV when none was
 *         found before the deadline, EIO when a message could not be sent or
 *         the link failed, or the errno of a clock or registration failure.
 */
int v3d_vali_discovery_run(struct v3d_vali_discovery *search,
                           gracht_client_t *client,
                           const struct v3d_vali_discovery_ops *ops,
                           void *data, uint8_t protocol, uint64_t deadline,
                           uuid_t *device, uuid_t *driver);

#endif /* V3D_VALI_DISCOVERY_H */
