/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * fcntl.h for Mesa on Vali.
 *
 * The Vali C library declares open and the O_* flags in io.h. There is no
 * fcntl call and no close-on-exec flag: a Vali process only passes on the
 * files it names when it starts a child. Code that calls fcntl needs its own
 * Vali path.
 */

#ifndef MESA_VALI_FCNTL_H
#define MESA_VALI_FCNTL_H

#include <io.h>

#endif /* MESA_VALI_FCNTL_H */
