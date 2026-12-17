/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * V3D winsys for Vali.
 *
 * The DRM winsys gets a device file from the loader. Vali has no device files
 * for graphics. This winsys opens a session with the V3D graphics service
 * through the device layer and hands the device handle to the driver.
 */

#include "v3d_vali_public.h"

#include "broadcom/vali/v3d_vali.h"
#include "util/log.h"
#include "v3d/v3d_screen.h"

struct pipe_screen *
v3d_vali_screen_create(const struct pipe_screen_config *config)
{
   struct pipe_screen *screen;
   int device;

   device = v3d_vali_device_open();
   if (device < 0) {
      mesa_loge("v3d-vali: no session with the V3D graphics service");
      return NULL;
   }

   /* v3d_screen_create closes the device handle itself when it fails. */
   screen = v3d_screen_create(device, config, NULL);
   if (screen == NULL)
      mesa_loge("v3d-vali: screen creation failed");
   return screen;
}
