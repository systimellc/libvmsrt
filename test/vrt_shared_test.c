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
 * vrt_shared_test.c - the shared library, used as a program uses it
 *
 * The other tests are linked with the library's objects and say nothing of
 * the library itself: whether it loads, whether every routine is exported,
 * whether both spellings of a name reach the same code. This one includes
 * the public header alone and is linked with libvmsrt.dylib, vmsrt.dll or
 * libvmsrt.so. The address of every exported routine is taken, so a name
 * that is missing fails the link. VRT$BUILD keeps the headers from mapping
 * the upper-case names to the lower-case ones by macros.
 */
#include <stdio.h>
#define VRT$BUILD 1
#include "vmsrt.h"

static int g_checks, g_fails;
#define CHECK(c, what) do { \
    g_checks++; \
    if (!(c)) { g_fails++; printf("  FAIL %s  (%s:%d)\n", what, __FILE__, __LINE__); } \
    else printf("  ok   %s\n", what); } while (0)

/* the upper-case names, as a program in another language refers to them */
extern unsigned int LIB$GET_VM(const int *, void *, const unsigned int *);
extern unsigned int STR$COPY_DX(struct dsc$descriptor *, const struct dsc$descriptor *);
extern unsigned int VRT$ZONE_CHECK_NX(const unsigned int *);

typedef void (*any_rtn)(void);
static const any_rtn g_all[] = {
    (any_rtn) lib$create_vm_zone,
    (any_rtn) lib$delete_vm_zone,
    (any_rtn) lib$find_vm_zone,
    (any_rtn) lib$free_vm,
    (any_rtn) lib$free_vm_64,
    (any_rtn) lib$free_vm_page,
    (any_rtn) lib$get_vm,
    (any_rtn) lib$get_vm_64,
    (any_rtn) lib$get_vm_page,
    (any_rtn) lib$movc3,
    (any_rtn) lib$movc5,
    (any_rtn) lib$movc5_64,
    (any_rtn) lib$reset_vm_zone,
    (any_rtn) lib$show_vm_zone,
    (any_rtn) lib$verify_vm_zone,
    (any_rtn) str$analyze_sdesc,
    (any_rtn) str$analyze_sdesc_64,
    (any_rtn) str$append,
    (any_rtn) str$case_blind_compare,
    (any_rtn) str$compare,
    (any_rtn) str$compare_eql,
    (any_rtn) str$concat,
    (any_rtn) str$copy_dx,
    (any_rtn) str$copy_r,
    (any_rtn) str$dupl_char,
    (any_rtn) str$element,
    (any_rtn) str$find_first_in_set,
    (any_rtn) str$find_first_not_in_set,
    (any_rtn) str$free1_dx,
    (any_rtn) str$get1_dx,
    (any_rtn) str$left,
    (any_rtn) str$len_extr,
    (any_rtn) str$match_wild,
    (any_rtn) str$pos_extr,
    (any_rtn) str$position,
    (any_rtn) str$prefix,
    (any_rtn) str$replace,
    (any_rtn) str$right,
    (any_rtn) str$translate,
    (any_rtn) str$trim,
    (any_rtn) str$upcase,
    (any_rtn) ots$move3,
    (any_rtn) ots$move5,
    (any_rtn) vrt$array_alloc,
    (any_rtn) vrt$array_bounds,
    (any_rtn) vrt$array_copy,
    (any_rtn) vrt$array_count,
    (any_rtn) vrt$array_elem,
    (any_rtn) vrt$array_free,
    (any_rtn) vrt$array_init,
    (any_rtn) vrt$array_iterate,
    (any_rtn) vrt$array_section,
    (any_rtn) vrt$set_fatal_handler,
    (any_rtn) vrt$str_check,
    (any_rtn) vrt$vm_check,
    (any_rtn) vrt$zone_check_nx,
    (any_rtn) vrt$zone_stats
};

int main(void)
{
    static const char abc[] = "OpenVMS";
    unsigned int zid = 0, st;
    int alg = LIB$K_VM_FIRST_FIT, n = 1000, i, same = 1;
    unsigned int k, missing = 0;
    char *p = NULL;
    struct dsc$descriptor s, d;

    for (k = 0; k < sizeof g_all / sizeof g_all[0]; k++) if (!g_all[k]) missing++;
    CHECK(missing == 0, "every routine of the export list is there");

    st = lib$create_vm_zone(&zid, &alg, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    CHECK(st == SS$_NORMAL, "a zone of the library");
    CHECK(LIB$GET_VM(&n, &p, &zid) == SS$_NORMAL && p, "LIB$GET_VM by its upper-case name");
    for (i = 0; i < n; i++) p[i] = (char) i;
    CHECK(VRT$ZONE_CHECK_NX(&zid) == SS$_NORMAL, "the system confirms: read/write, no execute, guarded");
    CHECK(lib$verify_vm_zone(&zid) == SS$_NORMAL, "the zone verifies");
    CHECK(lib$free_vm(&n, &p, &zid) == SS$_NORMAL, "lib$free_vm takes the block of LIB$GET_VM: one library, one state");

    s.dsc$w_length = (unsigned short) (sizeof abc - 1);
    s.dsc$b_dtype = DSC$K_DTYPE_T;
    s.dsc$b_class = DSC$K_CLASS_S;
    s.dsc$a_pointer = (char *) (uintptr_t) abc;
    d.dsc$w_length = 0;
    d.dsc$b_dtype = DSC$K_DTYPE_T;
    d.dsc$b_class = DSC$K_CLASS_D;
    d.dsc$a_pointer = NULL;
    CHECK((STR$COPY_DX(&d, &s) & 1) != 0 && d.dsc$w_length == sizeof abc - 1, "STR$COPY_DX into a dynamic string");
    for (i = 0; i < (int) sizeof abc - 1; i++) if (d.dsc$a_pointer[i] != abc[i]) same = 0;
    CHECK(same && str$compare(&d, &s) == 0, "... which holds the bytes and compares equal");
    CHECK((str$free1_dx(&d) & 1) != 0 && !d.dsc$a_pointer, "str$free1_dx");
    CHECK(lib$delete_vm_zone(&zid) == SS$_NORMAL, "the zone is given back");
    printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
