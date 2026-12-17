/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Error and time conversion of the V3D device layer for Vali.
 *
 * The graphics service answers with oserr_t status codes. The drivers expect
 * errno values. The service takes absolute deadlines on the monotonic clock.
 * The drivers give either an absolute time or a relative timeout.
 */

#ifndef V3D_VALI_CONVERT_H
#define V3D_VALI_CONVERT_H

#include <stdint.h>

#include <os/osdefs.h>

/*
 * The deadline that means "no deadline" in the graphics contract: the
 * largest 64-bit value. A deadline of 0 means "answer now", like a poll.
 */
#define V3D_VALI_NO_DEADLINE UINT64_MAX

/**
 * Convert a status code of the graphics service to an errno value.
 *
 * \return 0 for OS_EOK, otherwise a positive errno value.
 */
int v3d_vali_errno_from_status(oserr_t status);

/**
 * Read the monotonic clock in nanoseconds. Deadlines of the layer and of the
 * graphics service are times on this clock.
 *
 * \param now Receives the time.
 * \return 0, or -1 with errno set when the clock cannot be read.
 */
int v3d_vali_monotonic_now(uint64_t *now);

/**
 * Turn a relative timeout into a service deadline.
 *
 * A timeout of 0 becomes deadline 0, so the service answers at once. A
 * timeout that would pass the largest time becomes V3D_VALI_NO_DEADLINE.
 *
 * \param timeout_ns Nanoseconds from now.
 * \param deadline Receives the deadline.
 * \return 0, or -1 with errno set when the clock cannot be read.
 */
int v3d_vali_deadline_after(uint64_t timeout_ns, uint64_t *deadline);

/**
 * Turn an absolute time on the monotonic clock into a service deadline.
 *
 * A time that is 0, negative or already passed becomes deadline 0, so the
 * service answers at once. This is how DRM treats such times: it polls.
 *
 * \param time_ns Monotonic time in nanoseconds.
 * \param deadline Receives the deadline.
 * \return 0, or -1 with errno set when the clock cannot be read.
 */
int v3d_vali_deadline_at(int64_t time_ns, uint64_t *deadline);

/**
 * Report an operation the graphics service cannot perform yet.
 * Logs which native operation is missing.
 *
 * \return -1 with errno ENOSYS, the libdrm failure convention.
 */
int v3d_vali_not_available(const char *operation, const char *native_operation);

#endif /* V3D_VALI_CONVERT_H */
