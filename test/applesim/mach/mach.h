/*
 * Copyright (C) Bruli, 2026-2027
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see
 * <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
/*
 * test/applesim/mach/mach.h - a tiny emulation of the calls of macOS and iOS
 * the VMSRT core uses, so that its VRT$APPLE code can be compiled and run
 * on Linux (CMakeLists.txt, vrt_core_test_applesim).
 *
 * What it is for: without a Mac the Apple branches of vm_zone.c would only
 * be compiled, never executed. As in test/winsim, only the declarations the
 * core needs are here, with Apple's names and values.
 *
 * A page is 16 KiB here, as on Apple's own processors (sysconf below): code
 * that takes 4096 for granted, or a guard that begins inside a page, shows.
 *
 * What it is not: a test of macOS or iOS. The kernel underneath is Linux.
 */
#ifndef VRT_APPLESIM_MACH_H
#define VRT_APPLESIM_MACH_H

#include <stddef.h>
#include <stdint.h>
#include <unistd.h>       /* before sysconf is replaced below */

typedef uintptr_t     vm_address_t;
typedef uintptr_t     vm_size_t;
typedef int           vm_prot_t;
typedef int           kern_return_t;
typedef unsigned int  mach_port_t;
typedef unsigned int  mach_msg_type_number_t;
typedef int          *vm_region_info_t;
typedef int           vm_region_flavor_t;

#define KERN_SUCCESS          0
#define KERN_INVALID_ADDRESS  1
#define KERN_INVALID_ARGUMENT 4
#define MACH_PORT_NULL        0
#define VM_PROT_NONE          0
#define VM_PROT_READ          1
#define VM_PROT_WRITE         2
#define VM_PROT_EXECUTE       4
#define VM_REGION_BASIC_INFO_64          9
#define VM_MEMORY_APPLICATION_SPECIFIC_1 240

/* packed to 4 bytes, as Apple's header has it */
#pragma pack(push, 4)
typedef struct {
    vm_prot_t          protection, max_protection;
    unsigned int       inheritance;
    int                shared, reserved;
    unsigned long long offset;
    int                behavior;
    unsigned short     user_wired_count;
} vm_region_basic_info_data_64_t;
#pragma pack(pop)
#define VM_REGION_BASIC_INFO_COUNT_64 \
    ((mach_msg_type_number_t) (sizeof(vm_region_basic_info_data_64_t) / sizeof(int)))

mach_port_t   mach_task_self(void);
kern_return_t vm_region_64(mach_port_t task, vm_address_t *address, vm_size_t *size, vm_region_flavor_t flavor,
                           vm_region_info_t info, mach_msg_type_number_t *count, mach_port_t *object);

long applesim_sysconf(int name);
void applesim_random(void *buf, size_t n);
#define sysconf        applesim_sysconf
#define arc4random_buf applesim_random

#endif
