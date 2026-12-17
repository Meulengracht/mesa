/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Pipe loader backend for Vali.
 *
 * The DRM backend (pipe_loader_drm.c) gets an open device file, asks the
 * kernel for the driver name and looks up the driver descriptor of that
 * name. Vali has no DRM device files, and V3D is the only Vali GPU driver. So
 * this backend always names "v3d" and uses the V3D driver descriptor of the
 * gallium target (target-helpers/drm_helper.h). On Vali that descriptor
 * creates the screen through v3d_vali_screen_create, which opens its own
 * session with the graphics service. The file descriptor argument of the
 * descriptor is not used there, and this backend passes -1.
 */

#include "pipe_loader_priv.h"

#include "target-helpers/drm_helper_public.h"
#include "util/u_memory.h"

static struct pipe_screen *
pipe_loader_vali_create_screen(struct pipe_loader_device *dev,
                               const struct pipe_screen_config *config,
                               bool sw_vk)
{
   (void)dev;
   (void)sw_vk;
   return v3d_driver_descriptor.create_screen(-1, config);
}

static const struct driOptionDescription *
pipe_loader_vali_get_driconf(struct pipe_loader_device *dev, unsigned *count)
{
   (void)dev;
   *count = v3d_driver_descriptor.driconf_count;
   return v3d_driver_descriptor.driconf;
}

static void
pipe_loader_vali_release(struct pipe_loader_device **dev)
{
   /* driver_name points to a string constant, see pipe_loader_vali_probe. */
   pipe_loader_base_release(dev);
}

static const struct pipe_loader_ops pipe_loader_vali_ops = {
   .create_screen = pipe_loader_vali_create_screen,
   .get_driconf = pipe_loader_vali_get_driconf,
   .release = pipe_loader_vali_release,
};

bool
pipe_loader_vali_probe(struct pipe_loader_device **dev)
{
   struct pipe_loader_device *vdev = CALLOC_STRUCT(pipe_loader_device);

   if (vdev == NULL)
      return false;

   vdev->type = PIPE_LOADER_DEVICE_PLATFORM;
   vdev->driver_name = "v3d";
   vdev->ops = &pipe_loader_vali_ops;
   *dev = vdev;
   return true;
}
