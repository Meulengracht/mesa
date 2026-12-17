/*
 * Copyright © 2021 Raspberry Pi Ltd
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#ifndef V3D_UTIL_H
#define V3D_UTIL_H

#include "util/macros.h"
#include "common/v3d_device_info.h"
#include "compiler/shader_enums.h"
#include "util/format/u_formats.h"

#include "util/detect_os.h"

#if USE_V3D_SIMULATOR
#  include "simulator/v3d_simulator.h"
#elif DETECT_OS_VALI
#  include "vali/v3d_vali.h"
#else
#  include "xf86drm.h"
#endif

/* Helper to call hw ver specific functions */
#define v3d_X(devinfo, thing) ({                                \
        __typeof(&v3d42_##thing) v3d_X_thing;                   \
        switch (devinfo->ver) {                                 \
        case 42:                                                \
                v3d_X_thing = &v3d42_##thing;                   \
                break;                                          \
        case 71:                                                \
                v3d_X_thing = &v3d71_##thing;                   \
                break;                                          \
        default:                                                \
                UNREACHABLE("Unsupported hardware generation"); \
        }                                                       \
        v3d_X_thing;                                            \
})

uint32_t
v3d_csd_choose_workgroups_per_supergroup(struct v3d_device_info *devinfo,
                                         bool can_use_supergroups,
                                         bool has_tsy_barrier,
                                         uint32_t threads,
                                         uint32_t num_wgs,
                                         uint32_t wg_size);

void
v3d_choose_tile_size(const struct v3d_device_info *devinfo,
                     uint32_t color_attachment_count,
                     uint32_t max_internal_bpp,
                     uint32_t total_color_bpp,
                     bool msaa,
                     bool double_buffer,
                     uint32_t *width,
                     uint32_t *height);

uint32_t
v3d_translate_pipe_swizzle(enum pipe_swizzle swizzle);

uint32_t
v3d_hw_prim_type(enum mesa_prim prim_type);

uint32_t
v3d_internal_bpp_words(uint32_t internal_bpp);

/* Some configuration packets want the size on log2, but starting at 0 for
 * size 8.
 */
static inline uint8_t
log2_tile_size(uint32_t size)
{
        switch(size) {
        case 8:
                return 0;
        case 16:
                return 1;
        case 32:
                return 2;
        case 64:
                return 3;
        default:
                UNREACHABLE("Unsupported tile width/height");
        }
}

void
v3d_tile_alloc_sizes(uint32_t layers,
                     uint32_t tiles_x,
                     uint32_t tiles_y,
                     uint32_t draws,
                     uint32_t page_size,
                     uint32_t *tile_alloc_size,
                     uint32_t *tile_state_size);

uint32_t
v3d_compute_rt_row_row_stride_128_bits(uint32_t tile_width,
                                       uint32_t bpp);

static inline int
v3d_ioctl(int fd, unsigned long request, void *arg)
{
#if USE_V3D_SIMULATOR
        return v3d_simulator_ioctl(fd, request, arg);
#elif DETECT_OS_VALI
        return v3d_vali_ioctl(fd, request, arg);
#else
        return drmIoctl(fd, request, arg);
#endif
}

/*
 * The rest of the kernel interface of the V3D drivers.
 *
 * Drivers call these helpers instead of libdrm, libsync, mmap and close, so
 * the same driver code runs on DRM and on Vali. On DRM each helper is one
 * libdrm or libc call. On Vali each helper is one call into the device layer
 * in vali/v3d_vali.h, where device, sync file and shared buffer handles are
 * not file handles.
 *
 * All helpers return 0 on success and a nonzero value on failure, except
 * where noted.
 */
#if DETECT_OS_VALI

static inline int
v3d_device_close(int fd)
{
        return v3d_vali_device_close(fd);
}

/* Returns the address of the mapping, or NULL on failure. */
static inline void *
v3d_device_mmap(int fd, uint64_t offset, size_t size)
{
        return v3d_vali_mmap(fd, offset, size);
}

static inline int
v3d_device_munmap(void *address, size_t size)
{
        return v3d_vali_munmap(address, size);
}

/* Waits until the CPU may read and write the buffer through its mapping. It
 * returns at once when the graphics service sets feature bit 3. See
 * v3d_vali_buffer_begin_cpu for the rules the caller follows.
 */
static inline int
v3d_device_begin_cpu_access(int fd, uint32_t handle)
{
        return v3d_vali_buffer_begin_cpu(fd, handle);
}

static inline int
v3d_syncobj_create(int fd, uint32_t flags, uint32_t *handle)
{
        return v3d_vali_syncobj_create(fd, flags, handle);
}

static inline int
v3d_syncobj_destroy(int fd, uint32_t handle)
{
        return v3d_vali_syncobj_destroy(fd, handle);
}

static inline int
v3d_syncobj_wait(int fd, uint32_t *handles, unsigned count,
                 int64_t timeout_nsec, unsigned flags,
                 uint32_t *first_signaled)
{
        return v3d_vali_syncobj_wait(fd, handles, count, timeout_nsec, flags,
                                     first_signaled);
}

static inline int
v3d_syncobj_export_sync_file(int fd, uint32_t handle, int *sync_file)
{
        return v3d_vali_syncobj_export_sync_file(fd, handle, sync_file);
}

static inline int
v3d_syncobj_import_sync_file(int fd, uint32_t handle, int sync_file)
{
        return v3d_vali_syncobj_import_sync_file(fd, handle, sync_file);
}

static inline int
v3d_sync_file_close(int sync_file)
{
        return v3d_vali_sync_file_close(sync_file);
}

/* Returns the new sync file, or -1 on failure. */
static inline int
v3d_sync_file_dup(int sync_file)
{
        return v3d_vali_sync_file_dup(sync_file);
}

static inline int
v3d_sync_file_merge(const char *name, int *merged, int sync_file)
{
        (void)name;
        return v3d_vali_sync_file_merge(merged, sync_file);
}

static inline int
v3d_shared_buffer_import(int fd, int shared_buffer, uint32_t *handle)
{
        return v3d_vali_buffer_import(fd, shared_buffer, handle);
}

static inline int
v3d_shared_buffer_export(int fd, uint32_t handle, int *shared_buffer)
{
        return v3d_vali_buffer_export(fd, handle, shared_buffer);
}

#else /* DRM */

#include <fcntl.h> /* O_CLOEXEC and O_RDWR behind DRM_CLOEXEC and DRM_RDWR */
#include <sys/mman.h>
#include <unistd.h>
#include "xf86drm.h"
#include "util/libsync.h"
#include "util/os_file.h"

static inline int
v3d_device_close(int fd)
{
        return close(fd);
}

/* Returns the address of the mapping, or NULL on failure. */
static inline void *
v3d_device_mmap(int fd, uint64_t offset, size_t size)
{
        void *address = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED,
                             fd, offset);
        return address == MAP_FAILED ? NULL : address;
}

static inline int
v3d_device_munmap(void *address, size_t size)
{
        return munmap(address, size);
}

/* Nothing to do on DRM. The driver waits for the jobs of a buffer itself
 * where it must (v3d_bo_map).
 */
static inline int
v3d_device_begin_cpu_access(int fd, uint32_t handle)
{
        (void)fd;
        (void)handle;
        return 0;
}

static inline int
v3d_syncobj_create(int fd, uint32_t flags, uint32_t *handle)
{
        return drmSyncobjCreate(fd, flags, handle);
}

static inline int
v3d_syncobj_destroy(int fd, uint32_t handle)
{
        return drmSyncobjDestroy(fd, handle);
}

static inline int
v3d_syncobj_wait(int fd, uint32_t *handles, unsigned count,
                 int64_t timeout_nsec, unsigned flags,
                 uint32_t *first_signaled)
{
        return drmSyncobjWait(fd, handles, count, timeout_nsec, flags,
                              first_signaled);
}

static inline int
v3d_syncobj_export_sync_file(int fd, uint32_t handle, int *sync_file)
{
        return drmSyncobjExportSyncFile(fd, handle, sync_file);
}

static inline int
v3d_syncobj_import_sync_file(int fd, uint32_t handle, int sync_file)
{
        return drmSyncobjImportSyncFile(fd, handle, sync_file);
}

static inline int
v3d_sync_file_close(int sync_file)
{
        return close(sync_file);
}

/* Returns the new sync file, or -1 on failure. */
static inline int
v3d_sync_file_dup(int sync_file)
{
        return os_dupfd_cloexec(sync_file);
}

static inline int
v3d_sync_file_merge(const char *name, int *merged, int sync_file)
{
        return sync_accumulate(name, merged, sync_file);
}

static inline int
v3d_shared_buffer_import(int fd, int shared_buffer, uint32_t *handle)
{
        return drmPrimeFDToHandle(fd, shared_buffer, handle);
}

static inline int
v3d_shared_buffer_export(int fd, uint32_t handle, int *shared_buffer)
{
        return drmPrimeHandleToFD(fd, handle, DRM_CLOEXEC | DRM_RDWR,
                                  shared_buffer);
}

#endif /* DETECT_OS_VALI */
#endif
