/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

#ifndef V3D_VALI_PUBLIC_H
#define V3D_VALI_PUBLIC_H

struct pipe_screen;
struct pipe_screen_config;

/**
 * Create a V3D screen on Vali.
 *
 * Opens a session with the V3D graphics service and builds the screen on it.
 * The screen owns the session and closes it when the screen is destroyed.
 *
 * \param config Screen configuration from the frontend. May be NULL.
 * \return The screen, or NULL if no V3D device is present or the service
 *         refuses the session.
 */
struct pipe_screen *
v3d_vali_screen_create(const struct pipe_screen_config *config);

#endif /* V3D_VALI_PUBLIC_H */
