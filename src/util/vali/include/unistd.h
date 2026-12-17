/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * unistd.h for Mesa on Vali.
 *
 * Vali has no POSIX headers on purpose. Its C library keeps the file calls in
 * io.h, and they take the same arguments as the POSIX ones. This header
 * forwards to io.h and adds the few calls Mesa uses that io.h does not have.
 * It is on the include path for Vali builds only. See the top meson.build.
 */

#ifndef MESA_VALI_UNISTD_H
#define MESA_VALI_UNISTD_H

#include <io.h>        /* open, close, read, write, lseek, unlink, isatty */
#include <sys/types.h> /* ssize_t, off_t */
#include <os/services/file.h>    /* GetFileInformationFromPath */
#include <os/services/process.h> /* OSProcessCurrentID */

#ifdef __cplusplus
extern "C" {
#endif

#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4

/*
 * Checks that path exists. Vali has no per-user file permissions, so the
 * requested mode is not checked any further.
 * Returns 0 if the path exists and -1 if it does not.
 */
static inline int
access(const char *path, int mode)
{
   OSFileDescriptor_t info;

   (void)mode;
   return GetFileInformationFromPath(path, 1, &info) == OS_EOK ? 0 : -1;
}

/* Returns the ID of the current process. Vali process IDs fit in an int. */
static inline int
getpid(void)
{
   return (int)OSProcessCurrentID();
}

#ifdef __cplusplus
}
#endif

#endif /* MESA_VALI_UNISTD_H */
