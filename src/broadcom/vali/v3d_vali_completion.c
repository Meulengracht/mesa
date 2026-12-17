/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Completion records of the V3D device layer for Vali. See v3d_vali_sync.h.
 *
 * Holder counts and the completion list are changed under the process lock,
 * because sync files change them without the device lock. Releasing a
 * completion in the service needs the device lock, and must not happen under
 * the process lock. So dropping a holder is split in two: the count changes
 * under the process lock, and the release follows after that lock is dropped.
 */

#include "v3d_vali_sync.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>

#include "util/log.h"

static bool
v3d_vali_same_reference(const struct ctt_graphicsobjectref *left,
                        const struct ctt_graphicsobjectref *right)
{
   return left->Slot == right->Slot && left->Generation == right->Generation &&
          left->Type == right->Type;
}

struct v3d_vali_completion *
v3d_vali_completion_hold_locked(struct v3d_vali_device *device,
                                const struct ctt_graphicsobjectref *reference,
                                struct v3d_vali_completion **spare)
{
   struct v3d_vali_completion *completion;

   /* Several sync objects can name the completion of one job. They share
    * one record, so the completion is released once.
    */
   list_for_each_entry(struct v3d_vali_completion, held, &device->completions,
                       link) {
      if (v3d_vali_same_reference(&held->reference, reference)) {
         v3d_vali_completion_add_holder_locked(held);
         return held;
      }
   }

   if (spare != NULL && *spare != NULL) {
      completion = *spare;
      *spare = NULL;
   } else {
      completion = calloc(1, sizeof(*completion));
      if (completion == NULL) {
         errno = ENOMEM;
         return NULL;
      }
   }

   completion->reference = *reference;
   completion->holders = 1;
   list_addtail(&completion->link, &device->completions);
   return completion;
}

void
v3d_vali_completion_add_holder_locked(struct v3d_vali_completion *completion)
{
   assert(completion->holders > 0);
   completion->holders++;
}

bool
v3d_vali_completion_drop_holder_locked(struct v3d_vali_completion *completion)
{
   assert(completion->holders > 0);
   completion->holders--;
   if (completion->holders > 0)
      return false;

   list_del(&completion->link);
   return true;
}

int
v3d_vali_completion_release(struct v3d_vali_device *device,
                            struct v3d_vali_completion *completion)
{
   int result = 0;

   /* The record is freed also when the release fails. The completion then
    * stays in the service until the session closes.
    */
   if (device->state == V3D_VALI_DEVICE_READY &&
       v3d_vali_service_release_completion(&device->session,
                                           &completion->reference) != 0) {
      mesa_loge("v3d-vali: releasing a completion failed (errno %d)", errno);
      result = -1;
   }
   free(completion);
   return result;
}

int
v3d_vali_completion_drop(struct v3d_vali_device *device,
                         struct v3d_vali_completion *completion)
{
   bool last;

   v3d_vali_process_lock();
   last = v3d_vali_completion_drop_holder_locked(completion);
   v3d_vali_process_unlock();

   if (!last)
      return 0;
   return v3d_vali_completion_release(device, completion);
}
