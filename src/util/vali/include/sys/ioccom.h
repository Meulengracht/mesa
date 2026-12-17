/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * sys/ioccom.h for Mesa on Vali.
 *
 * The DRM headers in include/drm-uapi build their request numbers with the
 * BSD _IO macros from this header. Vali has no ioctl system call for graphics
 * devices. A driver still fills in the DRM request structures, and its Vali
 * device layer reads the request number to pick the native operation. The
 * numbers never leave the process, so only two things matter: every request
 * gets a different number, and the number is the same in every Mesa file.
 *
 * The layout is the BSD one. Bits 29 to 31 hold the direction, bits 16 to 28
 * the parameter size, bits 8 to 15 the group and bits 0 to 7 the number.
 */

#ifndef MESA_VALI_SYS_IOCCOM_H
#define MESA_VALI_SYS_IOCCOM_H

#define MESA_VALI_IOC_SIZE_MASK 0x1fffUL
#define MESA_VALI_IOC_VOID      0x20000000UL
#define MESA_VALI_IOC_OUT       0x40000000UL
#define MESA_VALI_IOC_IN        0x80000000UL

#define MESA_VALI_IOC(direction, group, number, size)             \
   ((unsigned long)((direction) |                                 \
                    (((size) & MESA_VALI_IOC_SIZE_MASK) << 16) |  \
                    ((unsigned long)(group) << 8) | (number)))

#define _IO(group, number) \
   MESA_VALI_IOC(MESA_VALI_IOC_VOID, group, number, 0)
#define _IOR(group, number, type) \
   MESA_VALI_IOC(MESA_VALI_IOC_OUT, group, number, sizeof(type))
#define _IOW(group, number, type) \
   MESA_VALI_IOC(MESA_VALI_IOC_IN, group, number, sizeof(type))
#define _IOWR(group, number, type) \
   MESA_VALI_IOC(MESA_VALI_IOC_IN | MESA_VALI_IOC_OUT, group, number, sizeof(type))

#endif /* MESA_VALI_SYS_IOCCOM_H */
