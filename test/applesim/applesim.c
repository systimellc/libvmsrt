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
 * test/applesim/applesim.c - the emulation behind test/applesim/mach/mach.h
 *
 * This is test code: it may use the C library freely. It is linked only into
 * the applesim tests and never into libvmsrt.
 */
#define _GNU_SOURCE
#include "mach/mach.h"
#undef sysconf

#include <stdio.h>
#include <stdlib.h>
#include <sys/random.h>

extern char **environ;
char ***_NSGetEnviron(void);
char ***_NSGetEnviron(void) { return &environ; }

mach_port_t mach_task_self(void) { return 0x103; }

long applesim_sysconf(int name) { return name == _SC_PAGESIZE ? 16384 : sysconf(name); }

/* arc4random_buf has no failure to report; nor has this */
void applesim_random(void *buf, size_t n)
{
    if (getrandom(buf, n, 0) != (ssize_t) n) abort();
}

/* the mapping that holds *address or, as the call of macOS answers, the
 * next one above it */
kern_return_t vm_region_64(mach_port_t task, vm_address_t *address, vm_size_t *size, vm_region_flavor_t flavor,
                           vm_region_info_t info, mach_msg_type_number_t *count, mach_port_t *object)
{
    vm_region_basic_info_data_64_t *b = (vm_region_basic_info_data_64_t *) info;
    kern_return_t r = KERN_INVALID_ADDRESS;
    char line[512], perms[8];
    unsigned long lo, hi;
    FILE *f;
    if (task != mach_task_self() || flavor != VM_REGION_BASIC_INFO_64 || *count < VM_REGION_BASIC_INFO_COUNT_64)
        return KERN_INVALID_ARGUMENT;
    f = fopen("/proc/self/maps", "r");
    if (!f) return KERN_INVALID_ARGUMENT;
    while (r != KERN_SUCCESS && fgets(line, sizeof line, f)) {
        if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perms) == 3 && hi > *address) {
            *address = lo;
            *size = hi - lo;
            b->protection = (perms[0] == 'r' ? VM_PROT_READ : 0) | (perms[1] == 'w' ? VM_PROT_WRITE : 0) |
                            (perms[2] == 'x' ? VM_PROT_EXECUTE : 0);
            *object = MACH_PORT_NULL;
            r = KERN_SUCCESS;
        }
    }
    fclose(f);
    return r;
}
