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
 * vm_zone.c - LIB$ virtual memory zones on Linux, macOS, iOS and Windows
 *
 * Every zone is a set of "areas" obtained with mmap(PROT_READ|PROT_WRITE)
 * on Linux, macOS and iOS and VirtualAlloc(PAGE_READWRITE) on Windows -
 * never with execute permission, so all pages carry the NX bit. On Linux
 * each area is named in the kernel (PR_SET_VMA_ANON_NAME, visible as
 * [anon:VMS:<zone>] in /proc/<pid>/maps); macOS and iOS mark a mapping
 * with a number and not with a name (nx_map); Windows has no names for
 * private memory. On every system each mapping VMSRT makes - a zone's areas, its control block,
 * the pages of LIB$GET_VM_PAGE - is followed by a guard page that allows
 * no access at all: PROT_NONE on Linux, macOS and iOS, reserved and never
 * committed on Windows. The CPU's page translation has no valid entry for it, so the
 * first byte written (or read) past the end of a mapping faults in the
 * MMU: SIGSEGV on Linux, SIGBUS on macOS and iOS (their signal for a page
 * that is mapped and refuses the access; SIGSEGV is theirs for an address
 * that is not mapped), an access violation on Windows - an ordinary
 * one, which nothing in VMSRT catches. A write there is a software fault
 * to be found and fixed, and the process ends as with any other: the
 * program's fault report if it has one, else the default action, a core
 * dump. The guard allows no reads either, rather than being read-only: a
 * read running past the end of a buffer is the same fault as a write and
 * would otherwise go on, unseen, into whatever lies behind the guard.
 * (Windows' PAGE_GUARD is not used for it: that raises one exception and
 * then turns into an ordinary page - a guard that is gone after its first
 * hit.) The one exception: a zone with its own get_page routine gets its
 * memory from that routine, with whatever protection the routine gives it.
 *
 * Allocator: boundary-tag first fit with immediate coalescing; QUICK_FIT,
 * FREQ_SIZES and FIXED add lookaside lists on top. No malloc is used:
 * also the zone control blocks live in named mmap pages.
 *
 * Every allocated block is framed by a HEADER and a TRAILER:
 *   header  (32 bytes before the user data, more if the zone's alignment
 *           is larger): block size and flags, zone id, magic, requested
 *           size, checksum over these fields keyed with a random
 *           per-zone secret and the block address;
 *   trailer (16 bytes directly after the requested bytes): two keyed
 *           canary words.
 * They are verified by every memory function that touches the block:
 * LIB$FREE_VM (block and its neighbours), LIB$GET_VM (neighbours of the
 * new block), LIB$VERIFY_VM_ZONE (all blocks), LIB$SHOW_VM_ZONE,
 * VRT$VM_CHECK, and the STR$ routines for dynamic strings. A damaged
 * header or trailer yields LIB$_BADTAGVAL and the block is not touched.
 * A block that is not allocated - free, or parked on a lookaside list -
 * keeps the links of its list in its header and carries a keyed sum of
 * its own. An entry of a list is examined, its place and its sum, before
 * the allocator takes it, follows its links or merges it with a
 * neighbour (fnode_ok, la_ok, neighbours_ok); one that does not pass
 * yields LIB$_BADTAGVAL too, and nothing is read or written where its
 * links point. The free list as a whole is held to its form as well: its
 * head has no node before it, and it ends at the last of the nodes the
 * zone counts.
 *
 * Memory that was given back holds one value in every zone, the zone's
 * free fill: 0, or 0xFF for a zone made with LIB$M_VM_FREE_FILL1. A block
 * is filled when it is freed - nothing of what it held is handed to the
 * next owner or read through an old pointer - and it does not go back to
 * the zone's lists at once: it waits in the zone's quarantine (F_QUAR,
 * below), where a second free of it is LIB$_MEMALRFRE and no request gets
 * it. When it leaves the quarantine, when memory of it is handed out
 * again, and when the zone is verified, deleted or reset, its memory is
 * held against the fill. A byte that differs was written through a
 * pointer to memory already given back. That is an error of the program,
 * not of its data, and it is not answered with a status: wherever the
 * allocator comes across it, it reports it and ends the process
 * (freed_written) - "%LIB-F-BADTAGVAL, bad tag value - LIB$GET_VM: zone
 * "NAME": freed memory was written to at 0x..., in the freed block at
 * 0x...", then the call stack. LIB$VERIFY_VM_ZONE alone, the routine a
 * program asks about its zone, answers it with LIB$_BADTAGVAL and goes
 * on. Fill and quarantine are part of every zone and neither can be
 * switched off; they cost a pass over each block when it is freed, one
 * when it leaves the quarantine and one when it is handed out, and up to
 * QUAR_BYTES of memory a zone. Safe comes before fast.
 *
 * VRT_VM_CHECK=full verifies the whole zone on every LIB$GET/FREE_VM,
 * VRT_VM_CHECK=abort aborts the process on the first damaged block.
 *
 * Why this design, compared with OpenVMS and with malloc:
 *
 *  - On OpenVMS a zone is an administrative unit: its memory comes from P0
 *    space with the protection of the process, and an overrun damages the
 *    next block silently until some later LIB$FREE_VM trips over it. Here
 *    a zone is also a protection unit: its own mappings, never executable,
 *    guard pages at the end, a name in the kernel's view of the process.
 *    A buffer overflow cannot plant code in zone memory, cannot run past
 *    an area into foreign memory, and shows up with its zone name in
 *    /proc/<pid>/maps, in core dumps and in pmap.
 *  - Damage is detected where it is cheapest to explain: at the next call
 *    that touches the block or its neighbours, not at exit or never. The
 *    caller gets a VMS status (LIB$_BADTAGVAL), so programs written for
 *    OpenVMS handle it like any other condition value.
 *  - The checks are keyed (random secret per zone, block address). Random
 *    data, a stale copy of a header or a header moved to another address
 *    do not pass; this is detection of accidents, not a cryptographic
 *    protection against an attacker who can already read the process.
 *  - A block that was freed is not the next one handed out. malloc and
 *    LIB$GET_VM on OpenVMS give the block freed last to the next request
 *    of its size: an old pointer then points into somebody else's data,
 *    and a second free through it frees somebody else's block - with a
 *    valid header, so that no check of the block can tell. Here the block
 *    waits first, and what is written into it meanwhile is found.
 *  - Nothing comes from malloc. A program that corrupts the libc heap does
 *    not reach the zone metadata, and zone damage does not corrupt the libc
 *    heap; both fail separately and can be told apart.
 *  - Sizes in the interface stay in VMS units (pagelets of 512 bytes), so
 *    code ported from OpenVMS passes its arguments unchanged.
 */
#include "vrt_int.h"

#include <stdlib.h>         /* abort */
#include <errno.h>
#include <time.h>

#ifdef _WIN32
#include <bcrypt.h>
#ifdef _MSC_VER
#pragma comment(lib, "bcrypt")       /* MinGW: link with -lbcrypt */
#endif
#elif defined(VRT$APPLE)
#include <sys/mman.h>
#include <unistd.h>
#include <mach/mach.h>      /* vm_region_64, the numbers for ZONE_TAG */

/* The environment of the process (vrt$$env_value below). A shared library
 * of macOS or iOS cannot refer to "environ" itself: the variable is in the
 * program, and the linker leaves it undefined. This routine of the system
 * gives its address. Declared here because the header that declares it,
 * crt_externs.h, is not in every SDK of iOS. */
extern char ***_NSGetEnviron(void);
#else
#include <fcntl.h>          /* open */
#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>
#include <sys/random.h>

/* The environment of the process, as the system hands it to every program
 * and as the program keeps it (vrt$$env_value below). */
extern char **environ;

#ifndef PR_SET_VMA
#define PR_SET_VMA            0x53564d41
#define PR_SET_VMA_ANON_NAME  0
#endif
#endif

/*
 * PAGELET: OpenVMS sizes extend, initial size, page limit and page routines
 * in 512-byte pagelets on every architecture; the kernel page size only
 * matters inside this file (areas are rounded up to it).
 * MAX_ZONES: a zone id is an index into g_zones, not a pointer. An id from
 * the caller is checked against the registry, so a stale or forged id
 * returns LIB$_BADZONE instead of dereferencing garbage.
 * F_CINUSE / F_PINUSE: boundary tags (this block / the previous block in
 * use). PINUSE lets free() find out in O(1) whether it can merge backwards
 * without a footer in allocated blocks: only free blocks carry a footer.
 * F_LOOKASIDE: the block sits on a lookaside list. For the boundary tags it
 * is still in use (it never merges); the flag tells free(), get() and the
 * verifier that it belongs to no caller.
 * HDR_MIN: the header occupies at least the zone alignment, so the user
 * data that follows it keeps that alignment.
 * TRAILER_LEN: two keyed words directly after the requested bytes. One
 * word could match a user pattern by chance; two dependent words cannot.
 */
#define PAGELET        512u
#define MAX_ZONES      1024
#define ZNAME_MAX      64
#define BLK_MAGIC      0x564D5A42u        /* "VMZB" */
#define F_CINUSE       ((size_t) 1)
#define F_PINUSE       ((size_t) 2)
#define F_LOOKASIDE    ((size_t) 4)
/*
 * F_QUAR: the block was given back and waits in the zone's quarantine. It
 * carries F_CINUSE and F_LOOKASIDE as well, so everything that knows a
 * parked block - no merging with it, LIB$_MEMALRFRE for a second free, no
 * tags to check - knows this one; it is on no lookaside list.
 *
 * The quarantine. A block that was given back is not handed out again at
 * once. Handed out at once, it has a new owner while an old pointer to it
 * may still be in use: a write through that pointer changes the new
 * owner's data, a free through it frees the new owner's block, and no
 * allocator can tell the two owners apart by the address. So a freed block
 * waits, filled with the zone's free fill, until QUAR_SLOTS - 1 blocks
 * were freed after it or the blocks that wait, itself among them, are
 * more than QUAR_BYTES bytes (a single block larger than that does not
 * wait: quar_in). While it waits a second free is LIB$_MEMALRFRE, and
 * when it leaves, the fill is looked at: a byte that changed was written
 * through a pointer to memory already given back, and the process ends
 * with a report (freed_written). The two limits are a
 * matter of memory, not of time - they say how much a zone may hold back.
 * Which blocks wait is noted in the zone's control block, in a ring of
 * addresses and sizes; it is no list threaded through the blocks, so a
 * write into freed memory cannot reach it. A zone that can get no more
 * memory lets its waiting blocks go before it refuses a request
 * (ff_alloc).
 */
#define F_QUAR         ((size_t) 8)
#define QUAR_SLOTS     256
#define QUAR_BYTES     ((size_t) 4 << 20)
#define QUAR_LINK      0x5155415221ULL            /* "QUAR!": for list_sum, in place of a link */
#define FILL_STEP      ((size_t) 64)              /* bytes all_fill looks at without a way out */
#define F_MASK         ((size_t) 15)
#define MAX_LISTS      128
#define HDR_MIN        32                 /* header bytes (>= alignment) */
#define TRAILER_LEN    16
#define CHK_FULL       1
#define CHK_ABORT      2

/*
 * nbytes keeps the size the caller asked for, not the block size: the
 * trailer starts right after the requested bytes (an overrun of one byte
 * hits it, not the alignment padding), and LIB$FREE_VM can refuse a wrong
 * size with LIB$_BADBLOSIZ as OpenVMS does.
 */
typedef struct blkhdr {
    size_t   head;                /* block size | flags                 */
    uint32_t zone;
    uint32_t magic;
    uint64_t nbytes;              /* requested size (allocated blocks)  */
    uint64_t hcheck;              /* keyed checksum of the header       */
} blkhdr;

/*
 * A free block keeps the links of the free list in its header, where an
 * allocated block has its requested size and its checksum, and ends with
 * two words: a keyed sum of its address and its size (FSUM; fnode_ok says
 * what it is for) and a footer, its size, so the next block can find its
 * start when merging.
 */
typedef struct fblk {             /* free block in the first-fit list   */
    size_t       head;
    uint32_t     zone;
    uint32_t     magic;
    struct fblk *next;
    struct fblk *prev;
} fblk;                           /* + FSUM and FOOT at the block end    */

/*
 * An area is one mapping. Its control data sits at the start of the mapping
 * itself, so a zone needs no memory outside its own mappings.
 */
typedef struct area {
    struct area *next;
    char        *map;             /* mapping base (== this header)      */
    size_t       len;             /* usable mapping length (no guard)   */
    size_t       maplen;          /* including guard page               */
    char        *first;           /* first block                        */
    char        *end;             /* sentinel header                    */
    int          user_pages;      /* obtained through get_page routine  */
    int          named;           /* kernel knows the zone name         */
} area;

typedef struct lalist {
    size_t   bsize;               /* block size held by this list       */
    char    *head;
    uint64_t count;
} lalist;

/*
 * The zone control block lives in its own named, non-executable mapping
 * ("<zone>:CTL"), not in malloc memory. Each zone has its own mutex: zones
 * are independent, only the registry (g_reg) is shared.
 */
typedef struct zone {
    uint32_t        id;
    char            name[ZNAME_MAX + 1];
    char            kname[81];
    int             alg, alg_arg;
    unsigned int    flags;
    size_t          extend, initial, qsize, align, hdr, minblk, page_limit;
    size_t          fixed_bs;
    lib$vm_page_rtn get_page, free_page;
    area           *areas;
    fblk           *free_head;
    uint64_t        nfree;            /* nodes in the free list         */
    lalist          la[MAX_LISTS];
    int             nla;
    uint64_t        mapped, inuse_bytes, inuse_blocks, gets, frees;
    uint64_t        secret;           /* key for header/trailer checks  */
    uint64_t        bad_tags;         /* damaged blocks detected        */
    unsigned char   ffill;            /* what freed memory is filled with */
    char           *quar[QUAR_SLOTS]; /* the blocks that wait, a ring    */
    size_t          qsz[QUAR_SLOTS];  /* ... and the size of each        */
    unsigned int    qhead, qn;        /* the oldest, and how many        */
    size_t          qbytes;           /* their sizes together            */
    uint64_t        qlost;            /* found damaged: never handed out */
    char           *last_bad;
    int             check;            /* CHK_FULL / CHK_ABORT           */
    size_t          ctl_len;
    vrt$$mutex      mtx;
} zone;

static zone           *g_zones[MAX_ZONES + 1];
static vrt$$mutex      g_reg = VRT$MUTEX_INITIALIZER;
static size_t          g_pagesize;

/* ================================================================== */
/* low level helpers                                                  */
/* ================================================================== */
#define HEAD(b)     (((blkhdr *) (b))->head)
#define BSIZE(b)    (HEAD(b) & ~F_MASK)
#define FOOT(b, s)  (*(size_t *) ((char *) (b) + (s) - sizeof(size_t)))
/* The keyed sum of a free block, sixteen bytes before its end: the word in
 * front of the footer, and aligned in every zone (a block's address and its
 * size are multiples of the zone's alignment, which is at least 16). Both
 * words lie where an allocated block has its trailer or the bytes behind
 * it, never in the bytes a caller was given - what a free fill left there
 * stays as it is. */
#define FTAIL       16
#define FSUM(b, s)  (*(uint64_t *) ((char *) (b) + (s) - FTAIL))

/* ---- header / trailer --------------------------------------------- */
/*
* Function: mix64
*
* Description: 64-bit finalizer (MurmurHash3/splitmix): every input bit changes
*              about half of the output bits. It is fast enough to run on every
*              LIB$GET_VM and LIB$FREE_VM; its purpose is that damaged or
*              copied tags do not verify by chance, not secrecy.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       x          uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static uint64_t mix64(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

/*
 * PINUSE and LOOKASIDE are left out of the checksum: PINUSE is changed by
 * the neighbour (when the previous block is allocated or freed), and
 * including it would mean rewriting the checksum of a block that the
 * current operation does not otherwise touch. LOOKASIDE is set and cleared
 * while the block belongs to no caller, and its checksum is 0 then anyway
 * (cleared by LIB$FREE_VM, rewritten by LIB$GET_VM).
 */
#define TAGGED_FLAGS (~(F_PINUSE | F_LOOKASIDE))

static uint64_t hdr_sum(const struct zone *z, const char *b);
static void trailer_vals(const struct zone *z, const char *b, uint64_t n,
                         uint64_t t[2]);

/*
* Function: pagesize
*
* Description: The size of a memory page of the system, asked for once and then
*              kept.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static size_t pagesize(void)
{
#ifdef _WIN32
    if (!g_pagesize) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        g_pagesize = (size_t) si.dwPageSize;
    }
#else
    if (!g_pagesize) g_pagesize = (size_t) sysconf(_SC_PAGESIZE);
#endif
    return g_pagesize;
}

/*
* Function: make_kname
*
* Description: The kernel name of a zone ("VMS:<zone>") appears in
*              /proc/<pid>/maps, pmap and core dumps, so memory can be
*              attributed to a zone with standard Linux tools.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       out        char *    -               IN/OUT
*       name       char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void make_kname(char *out, const char *name)
{
    /* the kernel accepts printable ASCII except \ ` $ [ ]             */
    size_t i, n = 4;
    vrt$$move(out, "VMS:", 4);
    for (i = 0; name[i] && n < 79; i++) {
        unsigned char c = (unsigned char) name[i];
        if (c < 0x20 || c > 0x7e || c == '\\' || c == '`' || c == '$' ||
            c == '[' || c == ']')
            c = '_';
        out[n++] = (char) c;
    }
    out[n] = '\0';
}

/* The room for the value of a setting VMSRT reads from the environment,
 * with its NUL. Every one is a word or two ("memfd", "full,abort"); what
 * does not fit is no setting of VMSRT's. */
#define ENV_MAX 64

/*
* Function: vrt$$env_value
*
* Description: The value of the environment variable name into out (cap bytes,
*              at least one; ended by a NUL). 1 if the process has a variable
*              of that name whose value has at least one byte and fits. 0 if it
*              has none, or one whose value is empty. -1 if it has one whose
*              value does not fit: the caller decides what a value means that
*              is longer than any it knows - no setting at all (the core's two,
*              ENV_MAX) or a mistake that must not be passed over (the name of
*              a lock space, enq.c). out is the empty string unless the answer
*              is 1.
*
*              Why not getenv: it is a string search of the C library, and what
*              VMSRT calls there is the system's interfaces alone
*              (calls-*.txt). The environment is one of them.
*
*              Linux: "environ", the list of "NAME=value" strings every process
*              is started with and keeps, gone through entry by entry. An entry
*              is compared byte by byte up to its own end, never past it; the
*              first entry of the name is the one, as with getenv. Not
*              /proc/self/environ: the kernel shows there the memory the
*              process was started with, and that is not the environment a
*              program lives by - a server may write its process title over
*              that memory and give its workers a list of its own.
*
*              macOS, iOS: the same list, by its address (_NSGetEnviron).
*
*              Windows: GetEnvironmentVariableA, the system's table of the
*              process - not the copy of it the C runtime makes at the start of
*              a program, which is what getenv searches there.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       name       char *    const           IN
*       out        char *    -               IN/OUT
*       cap        size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: new, in place of getenv; the value into the caller's buffer
*   2026-12-28  Bruli       Claude       Windows: GetEnvironmentVariableA
*   2026-12-28  Bruli       Claude       No longer static (was env_value): ast.c and enq.c read their settings with it
*   2026-12-28  Bruli       Claude       A value that does not fit is told apart from none (-1), for enq.c
*   2026-12-28  Bruli       Claude       libvmsrt 1.0.0: macOS and iOS
*
* Copyright: (C) Bruli, 2026-2027
*
*/
int vrt$$env_value(const char *name, char *out, size_t cap)
{
    size_t k = 0;
    int answer = 0;
#ifdef _WIN32
    /* 0: no such variable, or an empty one. cap or more: the value does not
     * fit - the system then returns the room it would need, and what out
     * holds is not the value */
    DWORD n = GetEnvironmentVariableA(name, out, (DWORD) cap);
    if (n >= cap) answer = -1;
    else if (n > 0) k = (size_t) n;
#else
#ifdef VRT$APPLE
    char **e = *_NSGetEnviron();
#else
    char **e = environ;
#endif
    size_t nl = vrt$$strlen(name);
    const char *v = NULL;
    /* environ itself may be NULL: a program can be started with no
     * environment at all */
    while (e && *e && !v) {
        const char *t = *e;
        size_t i = 0;
        while (i < nl && t[i] != '\0' && t[i] == name[i]) i++;
        if (i == nl && t[i] == '=') v = t + i + 1;
        e++;
    }
    if (v) {
        size_t vl = vrt$$strlen(v);
        if (vl >= cap) {
            answer = -1;
        } else {
            vrt$$move(out, v, vl);
            k = vl;
        }
    }
#endif
    out[k] = '\0';
    if (k > 0) answer = 1;
    return answer;
}

/*
* Function: vrt$$env_number
*
* Description: The value of the environment variable name as a number into *v:
*              1 if the process has the variable and its value is a decimal
*              number that is at most max. 0 otherwise, and *v is then left as
*              it is - the caller keeps what it had, so that a malformed
*              setting never turns into a number nobody asked for (0 would be
*              "no limit" for the AST quota).
*
*              A number is one to 23 digits and nothing else: no blank, no
*              sign, no letter behind it. (strtoul and strtol, which read these
*              settings before, also took blanks and a sign in front - and a
*              minus sign made a large number of a small one.) The digits are
*              read here: VMSRT uses no parsing routine of the C library.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       name       char *      const           IN
*       max        uint64_t    -               IN
*       v          uint64_t *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       New, in place of getenv with strtoul (ast.c) and strtol (enq.c)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
int vrt$$env_number(const char *name, uint64_t max, uint64_t *v)
{
    char t[24];
    uint64_t x = 0;
    size_t i = 0;
    int ok = vrt$$env_value(name, t, sizeof t) == 1;
    while (ok && t[i] != '\0') {
        /* a byte below '0' wraps to a large number, and is no digit either */
        unsigned int d = (unsigned int) (unsigned char) t[i] - (unsigned int) '0';
        /* x * 10 + d <= max, written as a comparison with what is left: the
         * product cannot wrap */
        ok = d <= 9 && d <= max && x <= (max - d) / 10;
        if (ok) x = x * 10 + d;
        i++;
    }
    if (ok) *v = x;
    return ok;
}

#ifdef _WIN32
/*
* Function: nx_map
*
* Description: Windows: the same layout as on Linux. The whole range (usable
*              part + guard) is reserved in one VirtualAlloc(MEM_RESERVE,
*              PAGE_NOACCESS), then only the usable part is committed
*              PAGE_READWRITE. Because the guard is part of the same
*              reservation, nothing else can ever be placed directly behind the
*              area, and touching it raises an access violation - the
*              counterpart of the PROT_NONE page on Linux. PAGE_READWRITE never
*              includes execute permission, and DEP is always on for 64-bit
*              processes, so every committed page is NX.
*
*              Windows has no per-mapping names (nothing like [anon:...] in
*              /proc/<pid>/maps), so `named` stays 0 and kname is unused; zone
*              names are still shown by LIB$SHOW_VM_ZONE. Reservations start on
*              64 KiB boundaries (the allocation granularity), so the rest of
*              the last 64 KiB unit after the guard can never be allocated by
*              anyone; it only widens the inaccessible gap behind the area.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       len        size_t    -               IN
*       guard      size_t    -               IN
*       kname      char *    const           IN
*       named      int *     -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void *nx_map(size_t len, size_t guard, const char *kname, int *named)
{
    char *m;
    (void) kname;
    if (named) *named = 0;
    m = (char *) VirtualAlloc(NULL, len + guard, MEM_RESERVE, PAGE_NOACCESS);
    if (!m) return NULL;
    if (!VirtualAlloc(m, len, MEM_COMMIT, PAGE_READWRITE)) {
        VirtualFree(m, 0, MEM_RELEASE);
        return NULL;
    }
    return m;
}

/*
* Function: nx_unmap
*
* Description: MEM_RELEASE frees the whole reservation, guard included; it
*              requires the base address and a size of 0. Every caller passes
*              the start of a mapping it obtained from nx_map(), never a part
*              of one.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          void *    -               IN/OUT
*       maplen     size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void nx_unmap(void *m, size_t maplen)
{
    (void) maplen;
    VirtualFree(m, 0, MEM_RELEASE);
}

#else /* Linux, macOS, iOS */
#ifdef VRT$APPLE
/* What the zones' memory is marked with. macOS and iOS have no names for
 * anonymous memory, but a number of 8 bits a mapping is made with: vmmap
 * and Instruments list the memory under it, apart from the C library's
 * heap. The numbers from VM_MEMORY_APPLICATION_SPECIFIC_1 on are left to
 * programs; one of them serves every zone, because there are more zones
 * than numbers. The number belongs into the upper 8 bits. Apple's macro for
 * it, VM_MAKE_TAG, shifts an int, and 240 << 24 does not fit one - which C
 * leaves undefined; so the shift is made without a sign here. */
#define ZONE_TAG ((int) ((unsigned int) VM_MEMORY_APPLICATION_SPECIFIC_1 << 24))

/*
* Function: nx_map
*
* Description: The macOS and iOS counterpart of the Linux nx_map, with the same
*              calls and the same result: area and guard are reserved without
*              access in one call, then the area - not the guard - is made
*              read/write. What a page is - 4 KiB on an Intel Mac, 16 KiB on
*              Apple's own processors - is the caller's business (pagesize).
*
*              Nothing asks for PROT_EXEC, so every page carries the NX bit.
*              The kernel has no name for the memory, so `named` stays 0 and
*              kname is unused; zone names appear in LIB$SHOW_VM_ZONE only. The
*              mapping is marked with ZONE_TAG, which mmap takes in place of a
*              file descriptor for anonymous memory.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       len        size_t    -               IN
*       guard      size_t    -               IN
*       kname      char *    const           IN
*       named      int *     -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       libvmsrt 1.0.0: new, for macOS and iOS
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void *nx_map(size_t len, size_t guard, const char *kname, int *named)
{
    char *m;
    (void) kname;
    if (named) *named = 0;
    m = (char *) mmap(NULL, len + guard, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, ZONE_TAG, 0);
    if (m == MAP_FAILED) return NULL;
    if (mprotect(m, len, PROT_READ | PROT_WRITE) != 0) {
        munmap(m, len + guard);
        return NULL;
    }
    return m;
}

#else /* Linux */
/*
 * Zone memory is never mapped with PROT_EXEC. The mapping is named
 * for the kernel: PR_SET_VMA_ANON_NAME ([anon:VMS:<zone>], Linux >= 5.17
 * with CONFIG_ANON_VMA_NAME) or, where that is unavailable, a private
 * mapping of a memfd (/memfd:VMS:<zone>, sealed non-executable where the
 * kernel supports MFD_NOEXEC_SEAL). A PROT_NONE guard of `guard` bytes
 * follows the usable range.
 */
enum { NAME_UNKNOWN, NAME_PRCTL, NAME_MEMFD, NAME_NONE };
static int g_naming = NAME_UNKNOWN;
static pthread_once_t g_naming_once = PTHREAD_ONCE_INIT;

/*
* Function: naming_probe
*
* Description: Probed once per process: which naming the kernel supports does
*              not change at run time, and a failing prctl() on every mapping
*              would be wasted work. VRT_ZONE_NAMING=memfd|none forces a
*              variant (used by the tests).
*
* Parameters:
*
*       None
*
* Side effects: Changes g_naming.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: the setting read with env_value, not with getenv
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void naming_probe(void)
{
    char e[ENV_MAX];
    int set = vrt$$env_value("VRT_ZONE_NAMING", e, sizeof e) == 1;
    size_t ps = pagesize();
    void *m;
    int fd;
    if (set && vrt$$streq(e, "memfd")) { g_naming = NAME_MEMFD; return; }
    if (set && vrt$$streq(e, "none")) { g_naming = NAME_NONE; return; }
    m = mmap(NULL, ps, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m != MAP_FAILED &&
        prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, (unsigned long) m, ps,
              (unsigned long) "VMS:PROBE") == 0) {
        g_naming = NAME_PRCTL;
    } else if ((fd = memfd_create("VMS:PROBE", MFD_CLOEXEC)) >= 0) {
        close(fd);
        g_naming = NAME_MEMFD;
    } else {
        g_naming = NAME_NONE;
    }
    if (m != MAP_FAILED) munmap(m, ps);
}

/*
* Function: memfd_nx
*
* Description: An anonymous memory file named kname for the zone's areas,
*              closed on exec; sealed against execution (MFD_NOEXEC_SEAL) where
*              the kernel knows that flag, plainly otherwise. The file
*              descriptor, or -1.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       kname      char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int memfd_nx(const char *kname)
{
    int fd = -1;
#ifdef MFD_NOEXEC_SEAL
    fd = memfd_create(kname, MFD_CLOEXEC | MFD_NOEXEC_SEAL);
#endif
    if (fd < 0) fd = memfd_create(kname, MFD_CLOEXEC);
    return fd;
}

/*
* Function: nx_map
*
* Description: The whole range (usable part + guard) is reserved PROT_NONE in
*              one call first, then the usable part is made read/write. Because
*              the guard is part of the same reservation, nothing else can be
*              mapped directly behind the area. The memfd variant maps
*              MAP_PRIVATE: the pages stay private to the process
*              (copy-on-write after fork), as P0 space is on OpenVMS.
*              MFD_NOEXEC_SEAL (Linux >= 6.3) creates the memfd without execute
*              permission and seals it so that it cannot get one later: the
*              file can never be run as a program (fexecve). The NX property of
*              the mapping itself comes, as for the anonymous variant, from
*              never asking for PROT_EXEC.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       len        size_t    -               IN
*       guard      size_t    -               IN
*       kname      char *    const           IN
*       named      int *     -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void *nx_map(size_t len, size_t guard, const char *kname, int *named)
{
    char *m;
    pthread_once(&g_naming_once, naming_probe);
    if (named) *named = 0;
    m = (char *) mmap(NULL, len + guard, PROT_NONE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) return NULL;
    if (g_naming == NAME_MEMFD) {
        int fd = memfd_nx(kname);
        if (fd >= 0 && ftruncate(fd, (off_t) len) == 0 &&
            mmap(m, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED,
                 fd, 0) != MAP_FAILED) {
            close(fd);
            if (named) *named = 1;
            return m;
        }
        if (fd >= 0) close(fd);
    }
    /* read/write, no execute => NX on every page */
    if (mprotect(m, len, PROT_READ | PROT_WRITE) != 0) {
        munmap(m, len + guard);
        return NULL;
    }
    if (g_naming == NAME_PRCTL &&
        prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, (unsigned long) m, len,
              (unsigned long) kname) == 0 && named)
        *named = 1;
    return m;
}

#endif /* Linux */

/*
* Function: nx_unmap
*
* Description: Gives the mapping of an area back to the system (munmap of
*              maplen bytes).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       m          void *    -               IN/OUT
*       maplen     size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void nx_unmap(void *m, size_t maplen)
{
    munmap(m, maplen);
}
#endif /* Linux, macOS, iOS */

/*
* Function: hdr_sum
*
* Description: Keyed with the zone secret (a header from another zone or
*              another run does not verify) and with the block address (a
*              header copied or moved to another place does not verify). Each
*              field gets its own multiplier, so that swapping or offsetting
*              two fields does not cancel out.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    const           IN
*       b          char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static uint64_t hdr_sum(const zone *z, const char *b)
{
    const blkhdr *h = (const blkhdr *) b;
    return mix64((uint64_t) (uintptr_t) b ^ z->secret ^
                 ((uint64_t) (h->head & TAGGED_FLAGS) * 0x9E3779B97F4A7C15ULL) ^
                 ((uint64_t) h->zone << 32) ^ h->magic ^
                 (h->nbytes * 0xD6E8FEB86659FD93ULL));
}

/*
* Function: trailer_vals
*
* Description: trailer depends on address and requested size: a trailer copied
*              from a block of another size or position does not match
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       z          zone *       const           IN
*       b          char *       const           IN
*       n          uint64_t     -               IN
*       t          uint64_t[2]  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void trailer_vals(const zone *z, const char *b, uint64_t n, uint64_t t[2])
{
    t[0] = mix64((uint64_t) (uintptr_t) b ^ z->secret ^ 0x5452414C45522121ULL ^ n);
    t[1] = ~t[0] ^ (n << 1);
}

/*
* Function: list_sum
*
* Description: The keyed sum of a block that lies in one of zone z's lists: a
*              free block of the free list (link 0), or a block parked on a
*              lookaside list (link: what its link holds, the address of the
*              block parked before it). It is made of the zone's key, the
*              address of the block, its size and flags - without F_PINUSE,
*              which the block in front changes - and the link, each in a round
*              of its own: of two values that are only XORed into one round,
*              one could be changed against the other so that the sum stayed
*              the same.
*
*              What it is for: an allocated block has the checksum of its
*              header (hdr_sum). A free or a parked block had none, and what a
*              write past the end of the block in front of it made of its size
*              or of its link was believed (fnode_ok has the whole of it). Like
*              hdr_sum it is no cipher: who can read a sum and knows the
*              address it belongs to can work the key out. It stops what a
*              write alone can do.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    const           IN
*       b          char *    const           IN
*       link       uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       New: a keyed sum for the blocks of the free list and the lookaside lists
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static uint64_t list_sum(const zone *z, const char *b, uint64_t link)
{
    const blkhdr *h = (const blkhdr *) b;
    uint64_t s = mix64((uint64_t) (uintptr_t) b ^ z->secret ^ 0x4C4953542153554DULL);   /* "LIST!SUM" */
    s = mix64(s ^ (uint64_t) (h->head & ~F_PINUSE));
    return mix64(s ^ link);
}

/*
* Function: set_tags
*
* Description: Writes the header fields and the trailer of the allocated block
*              at b of zone z for a request of n bytes.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
*       nbytes     uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void set_tags(zone *z, char *b, uint64_t nbytes)
{
    blkhdr *h = (blkhdr *) b;
    uint64_t t[2];
    h->nbytes = nbytes;
    h->hcheck = hdr_sum(z, b);
    trailer_vals(z, b, nbytes, t);
    vrt$$move(b + z->hdr + nbytes, t, TRAILER_LEN);
}

/*
 * Order matters: magic, zone and checksum first; then nbytes is checked
 * against the block size BEFORE it is used to locate the trailer, so a
 * damaged size can never make us read outside the block. The comparison
 * is written without an addition on nbytes, so a huge value cannot wrap
 * around and pass.
 */
/*
* Function: tags_bad
*
* Description: 0 if the header and the trailer of the allocated block at b are
*              intact, 1 if the header is damaged, 2 if the trailer is.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    const           IN
*       b          char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int tags_bad(const zone *z, const char *b)
{
    const blkhdr *h = (const blkhdr *) b;
    size_t bs = h->head & ~F_MASK;
    uint64_t t[2], have[2];
    if (h->magic != BLK_MAGIC || h->zone != z->id || !(h->head & F_CINUSE) ||
        h->hcheck != hdr_sum(z, b) || bs < z->hdr + TRAILER_LEN ||
        h->nbytes > bs - z->hdr - TRAILER_LEN)
        return 1;
    trailer_vals(z, b, h->nbytes, t);
    vrt$$move(have, b + z->hdr + h->nbytes, TRAILER_LEN);
    return (have[0] != t[0] || have[1] != t[1]) ? 2 : 0;
}

/*
* Function: report_bad
*
* Description: Damage is counted and remembered, never repaired: a repaired
*              block would hide the bug. CHK_ABORT (VRT_VM_CHECK=abort) stops
*              at the moment of detection, so the core dump shows the call that
*              found it. kind says what was found damaged at block b: 1 its
*              header (or the structure around it), 2 its trailer, 3 its
*              memory, which was free and no longer holds the zone's fill -
*              reported here only when LIB$VERIFY_VM_ZONE found it; where the
*              allocator finds it, the process ends (freed_written).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    const           IN
*       kind       int       -               IN
*
* Side effects: Ends the process.
*               Through vrt$$line_write: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: the message built in a line of VMSRT's own, not by fprintf
*   2026-12-29  Bruli       Claude       Kind 3: freed memory that no longer holds its fill
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void report_bad(zone *z, const char *b, int kind)
{
    z->bad_tags++;
    z->last_bad = (char *) b;
    if (z->check & CHK_ABORT) {
        /* %VRT-F-BADTAGVAL, zone "NAME": trailer of block 0x7F... damaged -
         * the address is the one the caller holds (behind the header) */
        vrt$$line l;
        l.n = 0;
        vrt$$line_text(&l, "%VRT-F-BADTAGVAL, zone \"");
        vrt$$line_text(&l, z->name);
        vrt$$line_text(&l, kind == 2 ? "\": trailer of block "
                           : kind == 3 ? "\": freed memory of block " : "\": header of block ");
        vrt$$line_num(&l, (uint64_t) (uintptr_t) (b + z->hdr), 16);
        vrt$$line_text(&l, " damaged");
        vrt$$line_write(&l, 2);
        abort();
    }
}

/*
* Function: freed_written
*
* Description: Ends the process: memory of zone z that was given back no longer
*              holds the zone's fill (z->mtx held). The n bytes at p are the
*              ones that were looked at, in the block at b; the report names
*              the first of them that differs and the block, by their
*              addresses, and the routine of the library in whose course it was
*              found.
*
*              Why the process ends, where a damaged tag is answered with a
*              status: a byte changed in memory that was given back was written
*              through a pointer that outlived its block. That is an error of
*              the program and not of its data, and nothing the caller of this
*              routine could do with a status would be right
*              - what else that pointer has reached, in memory that had a new
*              owner by then, nobody knows. It is the same fault as a write
*              into a guard page, found a little later, and it ends the same
*              way: a report, the call stack, the end of the process, so that
*              the fault is found and fixed. (LIB$VERIFY_VM_ZONE alone, the
*              routine a program asks, answers it with a status:
*              verify_locked.)
*
*              The zone's lock is released before the report is made: a handler
*              of the program writes it (VRT$SET_FATAL_HANDLER), and one that
*              allocates must not wait for this thread, which never comes back.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       routine    char *    const           IN
*       z          zone *    -               IN/OUT
*       b          char *    const           IN
*       p          char *    const           IN
*       n          size_t    -               IN
*
* Side effects: Through vrt$$fatal: changes g_fatal_entered; writes files,
*               pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-30  Bruli       Claude       New: a write into freed memory is a program error and ends the process
*
* Copyright: (C) Bruli, 2026-2027
*
*/
VRT$NORETURN static void freed_written(const char *routine, zone *z, const char *b,
                                       const char *p, size_t n)
{
    vrt$$line l;
    char why[sizeof l.b + 1];                          /* the line as a string: it always fits */
    size_t i = 0;
    while (i != n && (unsigned char) p[i] == z->ffill) i++;
    l.n = 0;
    vrt$$line_text(&l, "zone \"");
    vrt$$line_text(&l, z->name);
    vrt$$line_text(&l, "\": freed memory was written to at ");
    vrt$$line_num(&l, (uint64_t) (uintptr_t) (p + i), 16);
    vrt$$line_text(&l, ", in the freed block at ");
    vrt$$line_num(&l, (uint64_t) (uintptr_t) (b + z->hdr), 16);
    vrt$$line_text(&l, " - a pointer was used after its block was given back");
    (void) vrt$$line_put(&l, why, sizeof why);
    vrt$$mutex_unlock(&z->mtx);
    vrt$$fatal(routine, LIB$_BADTAGVAL, why, NULL, 0);
}

/*
* Function: set_hdr
*
* Description: Writes the header of the block at b: the size of what lies in
*              front of the caller's bytes (head), the id of zone z and the
*              magic number that marks a live block.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
*       head       size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void set_hdr(zone *z, char *b, size_t head)
{
    blkhdr *h = (blkhdr *) b;
    h->head = head;
    h->zone = z->id;
    h->magic = BLK_MAGIC;
}

/*
* Function: make_free
*
* Description: Makes the size bytes at b a free block of zone z and puts it at
*              the head of the zone's list of free blocks: the header (pin:
*              F_PINUSE if the block in front of it is in use, else 0), the
*              keyed sum and the footer at its end (list_sum, FSUM, FOOT), and
*              the links. The zone's count of the list's nodes goes up by one
*              (nfree).
*
*              One routine for the three places where a free block comes into
*              being - a new area, the rest of a block that was split, a block
*              that is given back - so that none of them can leave the sum out:
*              a free block without it is one the next LIB$GET_VM refuses.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
*       size       size_t    -               IN
*       pin        size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       Was link_free: writes the header, the keyed sum and the footer as well
*   2026-12-28  Bruli       Claude       Counts the node (nfree)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void make_free(zone *z, char *b, size_t size, size_t pin)
{
    fblk *f = (fblk *) b;
    set_hdr(z, b, size | pin);
    FSUM(b, size) = list_sum(z, b, 0);
    FOOT(b, size) = size;
    f->prev = NULL;
    f->next = z->free_head;
    if (z->free_head) z->free_head->prev = f;
    z->free_head = f;
    z->nfree++;
}

/*
* Function: unlink_free
*
* Description: Takes the free block at b out of zone z's list of free blocks
*              and out of the zone's count of the list's nodes (nfree). The
*              caller has examined the node (fnode_ok): the two links that pass
*              it by are written into its neighbours.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       Counts the node out (nfree)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void unlink_free(zone *z, char *b)
{
    fblk *f = (fblk *) b;
    if (f->prev) f->prev->next = f->next;
    else z->free_head = f->next;
    if (f->next) f->next->prev = f->prev;
    z->nfree--;
}

/*
* Function: block_size_for
*
* Description: QUICK_FIT rounds the request to multiples of the zone's block
*              size, so neighbouring sizes share one lookaside list (OpenVMS
*              semantics). The minimum block must be able to hold the free-list
*              node, its keyed sum and its footer once it is freed.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       nbytes     uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static size_t block_size_for(zone *z, uint64_t nbytes)
{
    size_t n = (size_t) nbytes;
    if (z->alg == LIB$K_VM_QUICK_FIT)
        n = VRT$ALIGN_UP(n, z->qsize);
    n = VRT$ALIGN_UP(n + z->hdr + TRAILER_LEN, z->align);
    if (n < z->minblk) n = z->minblk;
    return n;
}

/* ================================================================== */
/* areas                                                              */
/* ================================================================== */
/*
* Function: area_new
*
* Description: A new area is at least the extend size, so a zone grows in a few
*              large mappings (area_of() walks them linearly). With a
*              caller-supplied get_page routine (OpenVMS allows one) the
*              mapping is not ours: no guard page, no kernel name. The page
*              limit fails with ENOSPC, which the caller turns into
*              LIB$_PAGLIMEXC as on OpenVMS.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       need       size_t    -               IN
*
* Side effects: Calls z->get_page, which the caller passed: what that does is
*               the caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       The area's one free block made by make_free, with its keyed sum
*   2026-12-29  Bruli       Claude       The free memory of a new area holds the zone's fill (user pages, LIB$M_VM_FREE_FILL1)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static area *area_new(zone *z, size_t need)
{
    size_t ps = pagesize();
    size_t ahdr = VRT$ALIGN_UP(sizeof(area), z->align);
    size_t want = ahdr + need + z->hdr;
    size_t bsz;
    char *m;
    area *a;
    int user = 0, named = 0;

    if (want < z->extend) want = z->extend;
    want = VRT$ALIGN_UP(want, ps);
    if (z->page_limit && z->mapped + want > z->page_limit) {
        errno = ENOSPC;
        return NULL;
    }
    if (z->get_page) {
        unsigned int np = (unsigned int) (want / PAGELET);
        void *b = NULL;
        if (!VRT$OK(z->get_page(&np, &b)) || !b) return NULL;
        m = (char *) b;
        user = 1;
    } else {
        m = (char *) nx_map(want, ps, z->kname, &named);   /* + guard */
        if (!m) return NULL;
    }
    a = (area *) m;
    a->map = m;
    a->len = want;
    a->maplen = user ? want : want + ps;
    a->user_pages = user;
    a->named = named;
    a->first = m + ahdr;
    bsz = (want - ahdr - z->hdr) & ~(z->align - 1);
    a->end = a->first + bsz;
    /* the sentinel at the end looks allocated: free() never merges past
     * the end of the area, and the verifier knows where the walk ends   */
    set_hdr(z, a->end, F_CINUSE);                     /* sentinel        */
    /* Free memory holds the zone's fill, and it is looked at before a
     * block is handed out (all_fill). Memory fresh from the system is 0,
     * the fill of most zones; pages from the caller's own routine may hold
     * anything, and a zone with LIB$M_VM_FREE_FILL1 wants 0xFF. */
    if (user || z->ffill != 0) vrt$$fill(a->first, z->ffill, bsz);
    make_free(z, a->first, bsz, F_PINUSE);
    a->next = z->areas;
    z->areas = a;
    z->mapped += want;
    return a;
}

/*
* Function: area_release
*
* Description: Gives the memory of area a back: to the zone's free-page routine
*              for pages that routine supplied, to the system otherwise.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       a          area *    -               IN/OUT
*
* Side effects: Calls z->free_page, which the caller passed: what that does is
*               the caller's.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void area_release(zone *z, area *a)
{
    if (a->user_pages) {
        unsigned int np = (unsigned int) (a->len / PAGELET);
        void *b = a->map;
        if (z->free_page) z->free_page(&np, &b);
    } else {
        nx_unmap(a->map, a->maplen);
    }
}

/*
* Function: area_of
*
* Description: Called before any header is read: a pointer that lies in no area
*              of this zone is rejected without touching the memory it points
*              to, so a wild pointer passed to LIB$FREE_VM returns
*              LIB$_BADBLOADR instead of faulting.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       p          char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static area *area_of(zone *z, const char *p)
{
    area *a;
    for (a = z->areas; a; a = a->next)
        if (p >= a->first && p < a->end) return a;
    return NULL;
}

/* ================================================================== */
/* first fit                                                          */
/* ================================================================== */
/*
 * A free block keeps the links of the free list in its header, sixteen
 * bytes behind its start - where a write that runs past the end of the
 * allocated block in front of it lands, right after the size. Links
 * followed and rewritten as they stand would be an attacker's tool: a
 * block whose two links were written over is taken out of a list with
 * "prev->next = next; next->prev = prev" - a pointer of the writer's
 * choosing stored at an address of the writer's choosing, by the next
 * LIB$GET_VM, which then returns success. A size written over is as good:
 * believed, it makes the allocator hand out a block that reaches into the
 * blocks behind it. The header and trailer checks do not see either: they
 * look at allocated blocks.
 *
 * So an entry of a list is examined before anything of it is used:
 *
 *   - a free block by fnode_ok: by ff_alloc for every node it comes to on
 *     its walk, and by neighbours_ok for a free block next to one that is
 *     being allocated, freed or verified - the blocks ff_free merges with;
 *   - a parked block by la_ok: by LIB$GET_VM before it takes it from its
 *     lookaside list;
 *   - both by LIB$VERIFY_VM_ZONE on its walks of the lists, and the free
 *     blocks by LIB$SHOW_VM_ZONE, which lists them (of a lookaside list it
 *     prints the size and the count, not the entries).
 *
 * An entry that does not pass is damage like a header written over: it is
 * reported (LIB$_BADTAGVAL), counted, and nothing is read from or written
 * to where its links point. It is examined where it lies, before it is
 * taken out of its list, so that there is nothing to put back: a block
 * that was taken and then found to lie next to damage used to be given
 * back through ff_free, which merged it with the very neighbour that had
 * not passed.
 *
 * Two things are asked of an entry. Its place: an address inside an area
 * of the zone, a size that ends inside that area, and for a free block
 * the two nodes it names, which must be free blocks themselves and name
 * it in return. And its keyed sum (list_sum): the place alone can be
 * imitated - a size with the matching number where the footer would lie,
 * a whole node built in a block the writer was given - and the sum, which
 * holds the zone's key and the block's address, cannot be made by someone
 * who can only write. (Who can also read a sum can work the key out; that
 * is said at list_sum.)
 *
 * The links of a free block are not in its sum: they change whenever a
 * neighbour comes or goes, and the sum would have to be made anew in two
 * other blocks each time. What can be done with the links of real free
 * blocks alone, the form of the list refuses:
 *
 *   - A ring: the head is given a previous node, and that node the head as
 *     its next. Every node still names its neighbours and is named by
 *     them, and a walk for a size that none of them has would never end.
 *     So the head of the list has no node before it (fnode_ok). With that
 *     a walk from the head comes to no node twice: a link that led back to
 *     a node the walk has passed would have to be answered by that node
 *     naming the walk's present node as its previous - and it names the
 *     node the walk came to it from or, being the head, none.
 *   - A list cut short: a next link is set to 0. The node passes, and the
 *     free blocks behind it would be lost to the zone without a word. So
 *     the zone counts the nodes of its list (nfree - in the control block,
 *     which lies in a mapping of its own and not among the blocks), and a
 *     walk takes a next link of 0 from the last of them only (ff_alloc). A
 *     cut that no walk has come to yet is found by LIB$VERIFY_VM_ZONE,
 *     which counts the free blocks of the areas against the nodes of the
 *     list.
 */
/*
* Function: fblk_ok
*
* Description: Is the memory at b a free block that zone z made? Its address
*              first - aligned and inside an area of the zone - so that a link
*              that points anywhere else is refused without reading what it
*              points to; then its header (magic, zone, not in use, a size that
*              is a block's and ends inside the area), the footer that repeats
*              the size, and the keyed sum of address and size (list_sum). 1 if
*              all of it holds, else 0. z->mtx held.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       New: a free block by itself, the first half of fnode_ok
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int fblk_ok(zone *z, const char *b)
{
    const fblk *f = (const fblk *) b;
    area *a = NULL;
    size_t fs = 0;
    int ok = !((uintptr_t) b & (z->align - 1));
    if (ok) {
        a = area_of(z, b);
        ok = a != NULL;
    }
    if (ok) {
        fs = f->head & ~F_MASK;
        ok = f->magic == BLK_MAGIC && f->zone == z->id && !(f->head & (F_CINUSE | F_LOOKASIDE)) &&
             fs >= z->minblk && !(fs & (z->align - 1)) && fs <= (size_t) (a->end - b) &&
             FOOT(b, fs) == fs && FSUM(b, fs) == list_sum(z, b, 0);
    }
    return ok;
}

/*
* Function: fnode_ok
*
* Description: Is f a free block of zone z (fblk_ok), and does the free list
*              hold it where it says? The node before it must be a free block
*              and name f as its next, the node behind it must be one and name
*              f as its previous. The head of the list, and only the head, has
*              no previous node: a head that names one is how a list is made a
*              ring. Each neighbour is examined like the node itself before it
*              is read, so that what unlink_free will write - the two links
*              that pass f by - goes into the link of a block this zone made,
*              and nowhere else. 1 if all of it holds, else 0. z->mtx held.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       f          fblk *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       VMSRT 0.5.0: a node of the free list examined before its links are used
*   2026-12-28  Bruli       Claude       The node and both neighbours must carry the zone's keyed sum (fblk_ok)
*   2026-12-28  Bruli       Claude       A node with a previous one is not the head: links that make the list a ring are refused
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int fnode_ok(zone *z, const fblk *f)
{
    int ok = fblk_ok(z, (const char *) f);
    /* the head of the list is the one node without a previous one */
    if (ok && f->prev)
        ok = z->free_head != f && fblk_ok(z, (const char *) f->prev) && f->prev->next == f;
    else if (ok)
        ok = z->free_head == f;
    if (ok && f->next)
        ok = fblk_ok(z, (const char *) f->next) && f->next->prev == f;
    return ok;
}

/*
 * Checking the neighbours on every get and free catches an overrun close
 * to the call that caused it: an overflow of block A damages the header of
 * the block after A, which is checked when either is used.
 *
 * It is also what makes ff_free safe. ff_free reads the header of the
 * block behind the one it frees and, if that says "free", takes it out of
 * the free list to merge with it; it does the same with a free block in
 * front, which it finds by the size in that block's footer. Each of them
 * is examined here first, as ff_free is going to use it - the end of the
 * area as well: its header is what an overflow of the area's last block
 * reaches, and written over so that it said "free" it was merged with
 * like a block, through whatever stood where its links would be.
 */
/*
* Function: neighbours_ok
*
* Description: The blocks at the two ends of block b of zone z: SS$_NORMAL if
*              they are what ff_free may merge b with or leave alone,
*              LIB$_BADTAGVAL (reported and counted) if one of them is not,
*              LIB$_BADBLOADR if b lies in no area of the zone. b's own size
*              has been examined by the caller - an allocated block's by its
*              checksum (block_of), a free or a parked one's by fnode_ok or
*              la_ok.
*
*              Behind b: the end of the area must still be marked as that; an
*              allocated block must have intact tags (a parked one is not
*              looked at - nothing merges with it); a free one must be a node
*              the free list holds (fnode_ok). In front of b, if b's header
*              says the block there is free: the size in that block's footer is
*              held against the area before it is used to find the block, and
*              the block must be a node of the free list of exactly that size.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
*
* Side effects: Through report_bad: writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       VMSRT 0.5.0: a free neighbour must be a node of the free list (fnode_ok)
*   2026-12-28  Bruli       Claude       VMSRT 0.5.0: the footer's size is held against the area at both ends
*   2026-12-28  Bruli       Claude       The end of the area must still be marked as that: ff_free reads its header
*   2026-12-28  Bruli       Claude       Stands before ff_alloc, which examines a block before it takes it
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static unsigned int neighbours_ok(zone *z, char *b)
{
    char *n = b + BSIZE(b);
    area *a = area_of(z, b);
    int k = 0;
    if (!a) return LIB$_BADBLOADR;
    if (n == a->end) {
        /* the end of the area: in use and without a size, as area_new made
         * it; F_PINUSE alone changes, with the block in front */
        if (((blkhdr *) n)->magic != BLK_MAGIC || ((blkhdr *) n)->zone != z->id ||
            (HEAD(n) & ~F_PINUSE) != F_CINUSE)
            k = 1;
    } else if (!(HEAD(n) & F_CINUSE)) {
        /* a block that says it is free - a header written over with zeros
         * says so too: ff_free would unlink it */
        if (!fnode_ok(z, (const fblk *) n)) k = 1;
    } else if (!(HEAD(n) & F_LOOKASIDE)) {
        k = tags_bad(z, n);
    }
    if (k != 0) {
        report_bad(z, n, k);
        return LIB$_BADTAGVAL;
    }
    if (!(HEAD(b) & F_PINUSE)) {
        size_t psz = *(size_t *) (b - sizeof(size_t));
        char *pb;
        /* The footer's size against the area first: b - psz must not leave
         * it at either end. A huge psz wraps around to an address above b,
         * which "pb < a->first" alone let through - and an address formed
         * outside the area is one C does not define, whatever is done with
         * it afterwards. */
        if (psz < z->minblk || psz > (size_t) (b - a->first)) {
            report_bad(z, b, 1);
            return LIB$_BADTAGVAL;
        }
        pb = b - psz;
        if (!fnode_ok(z, (const fblk *) pb) || BSIZE(pb) != psz) {
            report_bad(z, pb, 1);
            return LIB$_BADTAGVAL;
        }
    }
    return SS$_NORMAL;
}

/* defined behind release_block, which they need */
static unsigned int quar_drain(zone *z, int listed, const char *routine);
static int all_fill(const char *p, size_t n, unsigned char c);

/*
* Function: ff_alloc
*
* Description: First fit as LIB$K_VM_FIRST_FIT on OpenVMS. A block is split
*              only if the remainder can still be a block of its own; otherwise
*              the caller gets the whole block. This wastes a few bytes but
*              never leaves fragments that no request can use.
*              LIB$M_VM_NO_EXTEND: no new area after the first one.
*
*              Every node of the free list is examined before its size or its
*              links are used (fnode_ok); the list must end at the last of the
*              nodes the zone counts, not before it (nfree); and the node that
*              fits is examined with the blocks at its two ends before it is
*              taken out of the list (neighbours_ok). Damage ends the walk and
*              is reported; NULL is returned with errno EFAULT, which
*              get_common answers with LIB$_BADTAGVAL. The list is then as it
*              was. The memory that is handed out must still hold the zone's
*              fill (all_fill): a byte that changed is a program error and ends
*              the process (freed_written).
*
*              If no block fits and the zone gets no new area, the blocks that
*              wait in the quarantine are let go and the list is walked again
*              (quar_drain); NULL without errno EFAULT says the zone has no
*              memory.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       bs         size_t    -               IN
*
* Side effects: Through freed_written, neighbours_ok, quar_drain, report_bad:
*               changes g_fatal_entered; writes files, pipes or devices; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       VMSRT 0.5.0: every node examined before its size and links are used
*   2026-12-28  Bruli       Claude       The block that fits examined with its neighbours before it is taken
*   2026-12-28  Bruli       Claude       The rest of a split block made by make_free; a taken block loses its sum
*   2026-12-28  Bruli       Claude       A next link of 0 is taken from the last node the zone counts only: a list cut short is found
*   2026-12-29  Bruli       Claude       Memory is handed out only if it still holds the fill it got when it was freed
*   2026-12-29  Bruli       Claude       A zone that can get no area lets the quarantine go before it has no memory
*   2026-12-30  Bruli       Claude       Freed memory that was written to ends the process; it was LIB$_BADTAGVAL
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static char *ff_alloc(zone *z, size_t bs)
{
    for (;;) {
        fblk *f;
        uint64_t seen = 0;                             /* nodes of this walk */
        for (f = z->free_head; f; f = f->next) {
            size_t fs, pin, take;
            char *b = (char *) f;
            seen++;
            /* The node, before its size is believed and its links are
             * followed or rewritten (see fnode_ok). And the end of the
             * list: the node whose next link is 0 is the last of the nodes
             * the zone counts, and no other is - a link set to 0 would
             * otherwise end the walk early, the free blocks behind it lost
             * and nothing reported. The link is read only from a node that
             * passed. */
            if (!fnode_ok(z, f) || (f->next == NULL) != (seen == z->nfree)) {
                report_bad(z, b, 1);
                errno = EFAULT;
                return NULL;
            }
            fs = f->head & ~F_MASK;
            pin = f->head & F_PINUSE;
            if (fs < bs) continue;
            /* The block that fits, with the blocks at its two ends, while
             * it still lies in the list: a block next to damage is never
             * handed out, and one that was not taken does not have to be
             * put back (neighbours_ok reports what it finds). */
            if (!VRT$OK(neighbours_ok(z, b))) {
                errno = EFAULT;
                return NULL;
            }
            /* And the memory itself, as far as it is handed out: it holds
             * the fill it got when it was freed (or came with from the
             * system). A byte that differs was written through a pointer
             * to memory already given back: a program error, which ends
             * the process here (freed_written).
             * If the whole block is taken, its last bytes are its sum and
             * its size, which are looked at by fnode_ok. */
            take = fs - bs >= z->minblk ? bs : fs - FTAIL;
            if (!all_fill(b + z->hdr, take - z->hdr, z->ffill))
                freed_written("LIB$GET_VM", z, b, b + z->hdr, take - z->hdr);
            unlink_free(z, b);
            if (fs - bs >= z->minblk) {
                /* the rest gets its sum where the whole block had its own */
                make_free(z, b + bs, fs - bs, F_PINUSE);
                set_hdr(z, b, bs | pin | F_CINUSE);
            } else {
                /* the sum goes with the free block it stood for: left
                 * behind, it would vouch for a header that was written
                 * back to "free". It and the size behind it get the fill:
                 * the caller is handed nothing of the list's. */
                vrt$$fill(b + fs - FTAIL, z->ffill, FTAIL);
                set_hdr(z, b, fs | pin | F_CINUSE);
                HEAD(b + fs) |= F_PINUSE;
            }
            return b;
        }
        /* Nothing fits. The zone gets another area if it may and can. If
         * not, the blocks that wait in the quarantine are let go, straight
         * to this list, and the walk begins again; only a zone that has
         * none waiting either has no memory. (The other order would spare
         * memory and give the quarantine up at every tight moment.) */
        if (!((z->flags & LIB$M_VM_NO_EXTEND) && z->areas) && area_new(z, bs)) {
            /* a new area: its one block is in the list */
        } else if (z->qn != 0) {
            /* a block whose header was found damaged stays out of the
             * list, reported and counted (quar_out); the request is served
             * from the rest */
            (void) quar_drain(z, 0, "LIB$GET_VM");
        } else {
            return NULL;
        }
    }
}

/*
* Function: ff_free
*
* Description: Immediate coalescing with both neighbours: two free blocks are
*              never adjacent. The verifier relies on this invariant (two
*              adjacent free blocks mean damage). The caller has examined both
*              neighbours (neighbours_ok): what is merged with here is taken
*              out of the free list by its links. The headers, the sum and the
*              size that come to lie inside the merged block get the zone's
*              fill: between its header and its sum a free block holds nothing
*              else, which is what a block is held against before it is handed
*              out (all_fill).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       The merged block made by make_free; the sum of a block merged in front ends
*   2026-12-29  Bruli       Claude       What comes to lie inside a merged block gets the fill: headers, sum and size
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void ff_free(zone *z, char *b)
{
    size_t sz = BSIZE(b);
    size_t pin = HEAD(b) & F_PINUSE;
    char *n = b + sz;

    if (!(HEAD(n) & F_CINUSE)) {                       /* merge next     */
        unlink_free(z, n);
        sz += BSIZE(n);
        /* its header comes to lie inside the merged block, and the inside
         * of a free block holds the fill and nothing else (all_fill) */
        vrt$$fill(n, z->ffill, sizeof(fblk));
    }
    if (!pin) {                                        /* merge previous */
        size_t psz = *(size_t *) (b - sizeof(size_t));
        char *p = b - psz;
        unlink_free(z, p);
        /* its sum would lie in the middle of the merged block and vouch
         * for a header at p that was written back to the old size (the sum
         * of a block merged from behind lies where the new one goes). The
         * sum, the size behind it and the header of b are inside the
         * merged block now: they get the fill, like the rest of it. */
        vrt$$fill(b - FTAIL, z->ffill, FTAIL);
        vrt$$fill(b, z->ffill, sizeof(fblk));
        sz += psz;
        pin = HEAD(p) & F_PINUSE;
        b = p;
    }
    make_free(z, b, sz, pin);
    HEAD(b + sz) &= ~F_PINUSE;
}

/* ================================================================== */
/* lookaside lists                                                    */
/* ================================================================== */
/*
* Function: la_find
*
* Description: Lookaside lists trade memory for speed, as on OpenVMS: a parked
*              block is reused for the same size in O(1) and never merges.
*                QUICK_FIT:  one list per multiple of the block size, 1..alg_arg.
*                FREQ_SIZES: the first alg_arg distinct block sizes seen get a list.
*                FIXED:      one list. A block can be a little larger than the fixed
*                            size (ff_alloc() hands out a whole free block when the
*                            rest would be too small to split off); it serves every
*                            request just as well, so it goes to the same list.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       bs         size_t    -               IN
*       create     int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static lalist *la_find(zone *z, size_t bs, int create)
{
    int i;
    if (z->alg == LIB$K_VM_FIRST_FIT) return NULL;
    if (z->alg == LIB$K_VM_FIXED) return bs >= z->fixed_bs ? &z->la[0] : NULL;
    if (z->alg == LIB$K_VM_QUICK_FIT) {
        size_t k = (bs - z->hdr - TRAILER_LEN) / z->qsize;  /* 1..alg_arg */
        if (k < 1 || k > (size_t) z->alg_arg) return NULL;
        if (!z->la[k - 1].bsize) z->la[k - 1].bsize = bs;
        return z->la[k - 1].bsize == bs ? &z->la[k - 1] : NULL;
    }
    for (i = 0; i < z->nla; i++)
        if (z->la[i].bsize == bs) return &z->la[i];
    if (create && z->nla < z->alg_arg && z->nla < MAX_LISTS) {
        z->la[z->nla].bsize = bs;
        return &z->la[z->nla++];
    }
    return NULL;
}

/*
* Function: la_ok
*
* Description: Is the memory at b a block parked on the lookaside list l of
*              zone z? Its address first - aligned and inside an area of the
*              zone - so that a link that points anywhere else is refused
*              without reading what it points to. (An address that passes has
*              its header in mapped memory: at the worst a part of it lies in
*              the header that ends the area.) Then its header: magic, zone, in
*              use and parked, a size the list holds that ends inside the area.
*              Then the keyed sum of its address, its size and its link
*              (list_sum), which release_block wrote when it parked the block.
*              1 if all of it holds, else 0. z->mtx held.
*
*              One routine for the two that follow a lookaside list, LIB$GET_VM
*              and the verifier: each asked this of a parked block in its own
*              words, and the two did not ask the same.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       l          lalist *  const           IN
*       b          char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       New: a parked block examined in one place, with its size and keyed sum
*   2026-12-30  Bruli       Claude       A block that waits in the quarantine is no entry of a lookaside list
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int la_ok(zone *z, const lalist *l, const char *b)
{
    const blkhdr *h = (const blkhdr *) b;
    area *a = NULL;
    size_t bs = 0;
    int ok = !((uintptr_t) b & (z->align - 1));
    if (ok) {
        a = area_of(z, b);
        ok = a != NULL;
    }
    if (ok) {
        bs = h->head & ~F_MASK;
        ok = h->magic == BLK_MAGIC && h->zone == z->id &&
             (h->head & (F_CINUSE | F_LOOKASIDE | F_QUAR)) == (F_CINUSE | F_LOOKASIDE) &&
             bs >= l->bsize && !(bs & (z->align - 1)) && bs <= (size_t) (a->end - b) &&
             h->hcheck == list_sum(z, b, (uint64_t) (uintptr_t) *(char *const *) (b + 16));
    }
    return ok;
}

/* ================================================================== */
/* zone registry                                                      */
/* ================================================================== */
static zone *zone_get(const unsigned int *zone_id, unsigned int *status);

static unsigned int g_default_zone;
static vrt$$once_t g_default_once = VRT$ONCE_INIT;

/*
* Function: default_zone_init
*
* Description: Zone id 0 means the default zone, as on OpenVMS. It is created
*              on first use: a program that never calls LIB$GET_VM with zone 0
*              never maps it.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_default_zone.
*               Through lib$create_vm_zone: changes g_default_once,
*               g_fatal_entered, g_reg, g_strzone_once and g_zones; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void default_zone_init(void)
{
    int alg = LIB$K_VM_QUICK_FIT, arg = 32;
    unsigned int ext = 128;
    $DESCRIPTOR(name, "DEFAULT_ZONE");
    lib$create_vm_zone(&g_default_zone, &alg, &arg, NULL, &ext, NULL, NULL,
                       NULL, NULL, NULL, &name, NULL, NULL);
}

/*
* Function: zone_get
*
* Description: The registry lock is held only for the lookup. Deleting a zone
*              while another thread still uses it is the caller's error, as on
*              OpenVMS; the registry only guarantees that a deleted id is not
*              found again.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*       status     unsigned int *  -               OUT
*
* Side effects: Changes g_default_once and g_reg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static zone *zone_get(const unsigned int *zone_id, unsigned int *status)
{
    unsigned int id = zone_id ? *zone_id : 0;
    zone *z = NULL;

    if (id == 0) {
        vrt$$once(&g_default_once, default_zone_init);
        id = g_default_zone;
    }
    vrt$$mutex_lock(&g_reg);
    if (id >= 1 && id <= MAX_ZONES) z = g_zones[id];
    vrt$$mutex_unlock(&g_reg);
    if (!z && status) *status = LIB$_BADZONE;
    return z;
}

/*
* Function: desc_text
*
* Description: The string that d describes as a C string in out (n bytes of
*              room, the text cut to n - 1 bytes), for the zone name the system
*              sees; an empty string if d is NULL or not a string STR$ can
*              read.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  const           IN
*       out        char *            -               IN/OUT
*       n          size_t            -               IN
*
* Side effects: Through str$analyze_sdesc: changes g_default_once,
*               g_fatal_entered, g_reg and g_strzone_once; writes files, pipes
*               or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-11  Bruli       Claude       A descriptor STR$ does not read ends the process (was: no text)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void desc_text(const struct dsc$descriptor *d, char *out, size_t n)
{
    unsigned short len = 0;
    char *p = NULL;
    /* no descriptor: no text. One that is no string STR$ reads ends the
     * process in STR$ANALYZE_SDESC (vrt$routines.h, "program errors"). */
    if (d) (void) str$analyze_sdesc(d, &len, &p);
    if (len >= n) len = (unsigned short) (n - 1);
    if (len) vrt$$move(out, p, len);
    out[len] = '\0';
}

/*
* Function: lib$create_vm_zone
*
* Description: LIB$CREATE_VM_ZONE: creates a zone with the given algorithm
*              (first fit, quick fit, frequent sizes, fixed size), flags,
*              sizes, alignment, page limit, name and page routines - each
*              argument optional, with OpenVMS's defaults - and returns its id
*              in zone_id. The zone's checking level comes from VRT_VM_CHECK.
*              SS$_NORMAL; LIB$_WRONUMARG without zone_id, LIB$_INVARG for an
*              algorithm argument, a flag combination, an alignment or a pair
*              of page routines that do not fit together, LIB$_INSVIRMEM when
*              the zone cannot be made.
*
* Parameters:
*
*       Parameter            Datatype          const/volatile  Input/Output/Both
*       zone_id              unsigned int *    -               OUT
*       algorithm            int *             const           IN
*       algorithm_argument   int *             const           IN
*       flags                unsigned int *    const           IN
*       extend_size          unsigned int *    const           IN
*       initial_size         unsigned int *    const           IN
*       block_size           unsigned int *    const           IN
*       alignment            unsigned int *    const           IN
*       page_limit           unsigned int *    const           IN
*       smallest_block_size  unsigned int *    const           IN
*       zone_name            dsc$descriptor *  const           IN
*       get_page             lib$vm_page_rtn   -               IN
*       free_page            lib$vm_page_rtn   -               IN
*
* Side effects: Changes g_reg and g_zones.
*               Through desc_text: changes g_default_once, g_fatal_entered and
*               g_strzone_once; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       A guard page behind the control block
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: ZONE_<id> built without snprintf; VRT_VM_CHECK by env_value
*   2026-12-28  Bruli       Claude       libvmsrt 1.0.0: the zone's key on macOS and iOS (arc4random_buf)
*   2026-12-28  Bruli       Claude       The smallest block holds a free block's keyed sum beside its footer
*   2026-12-29  Bruli       Claude       The fill of freed memory is set for every zone: 0xFF with LIB$M_VM_FREE_FILL1, else 0
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int lib$create_vm_zone(unsigned int *zone_id,
                                const int *algorithm,
                                const int *algorithm_argument,
                                const unsigned int *flags,
                                const unsigned int *extend_size,
                                const unsigned int *initial_size,
                                const unsigned int *block_size,
                                const unsigned int *alignment,
                                const unsigned int *page_limit,
                                const unsigned int *smallest_block_size,
                                const struct dsc$descriptor *zone_name,
                                lib$vm_page_rtn get_page,
                                lib$vm_page_rtn free_page)
{
    int alg = algorithm ? *algorithm : LIB$K_VM_FIRST_FIT;
    int arg = algorithm_argument ? *algorithm_argument : 0;
    unsigned int fl = flags ? *flags : 0;
    size_t align = alignment ? *alignment : 16;
    size_t qs = block_size ? *block_size : 16;
    size_t ctl_len;
    char name[ZNAME_MAX + 1], kname[81];
    zone *z;
    unsigned int id;

    /* smallest_block_size is accepted and ignored: header and trailer already
     * set the minimum block. Alignment is at least 16 bytes, the guarantee of
     * malloc on x86_64 (long double, SSE), so code ported to zones keeps the
     * alignment it had. */
    (void) smallest_block_size;
    if (!zone_id) return LIB$_WRONUMARG;
    if (alg < LIB$K_VM_FIRST_FIT || alg > LIB$K_VM_FIXED) return LIB$_INVARG;
    if (alg == LIB$K_VM_QUICK_FIT && (arg < 1 || arg > 128)) return LIB$_INVARG;
    if (alg == LIB$K_VM_FREQ_SIZES && (arg < 1 || arg > 16)) return LIB$_INVARG;
    if (alg == LIB$K_VM_FIXED && arg < 1) return LIB$_INVARG;
    if ((fl & LIB$M_VM_GET_FILL0) && (fl & LIB$M_VM_GET_FILL1)) return LIB$_INVARG;
    if ((fl & LIB$M_VM_FREE_FILL0) && (fl & LIB$M_VM_FREE_FILL1)) return LIB$_INVARG;
    if (align == 0 || (align & (align - 1)) || align > 65536) return LIB$_INVARG;
    if (align < 16) align = 16;
    if (qs == 0) return LIB$_INVARG;
    qs = VRT$ALIGN_UP(qs, 16);
    if ((get_page == NULL) != (free_page == NULL)) return LIB$_INVARG;

    ctl_len = VRT$ALIGN_UP(sizeof(zone), pagesize());
    desc_text(zone_name, name, sizeof name);

    vrt$$mutex_lock(&g_reg);
    for (id = 1; id <= MAX_ZONES && g_zones[id]; id++)
        ;
    if (id > MAX_ZONES) {
        vrt$$mutex_unlock(&g_reg);
        return LIB$_INSVIRMEM;
    }
    if (!name[0]) {
        /* a zone without a name is called by its number: "ZONE_7" */
        vrt$$line l;
        size_t k;
        l.n = 0;
        vrt$$line_text(&l, "ZONE_");
        vrt$$line_num(&l, id, 10);
        k = l.n < sizeof name - 1 ? l.n : sizeof name - 1;
        vrt$$move(name, l.b, k);
        name[k] = '\0';
    }
    make_kname(kname, name);
    {
        /* "<kname, at most 70 bytes>:CTL" - assembled with MOVC: this is a
         * string copy, and every string copy goes through MOVC5 */
        char ckname[81];
        size_t kl = vrt$$strlen(kname);
        if (kl > 70) kl = 70;
        vrt$$move(ckname, kname, kl);
        vrt$$move(ckname + kl, ":CTL", 5);       /* 5: including the NUL */
        /* a guard behind the control block too: like every other mapping
         * of ours, it is followed by a page nothing may touch */
        z = (zone *) nx_map(ctl_len, pagesize(), ckname, NULL);
    }
    if (!z) {
        vrt$$mutex_unlock(&g_reg);
        return LIB$_INSVIRMEM;
    }
    vrt$$fill(z, 0, sizeof *z);
    z->ctl_len = ctl_len;
    z->id = id;
    vrt$$move(z->name, name, vrt$$strlen(name) + 1);
    vrt$$move(z->kname, kname, vrt$$strlen(kname) + 1);
    z->alg = alg;
    z->alg_arg = arg;
    z->flags = fl;
    /* Freed memory is filled in every zone, whatever its flags (free_common
     * says why): with 0xFF if the caller asked for LIB$M_VM_FREE_FILL1,
     * with 0 otherwise. 0 is what memory fresh from the system holds, so
     * all the free memory of a zone has one value without a page of a new
     * area being touched. */
    z->ffill = (fl & LIB$M_VM_FREE_FILL1) ? 0xFF : 0;
    z->align = align;
    z->hdr = align > HDR_MIN ? align : HDR_MIN;
    z->minblk = VRT$ALIGN_UP(z->hdr + TRAILER_LEN, align);
    if (z->minblk < VRT$ALIGN_UP(sizeof(fblk) + FTAIL, align))
        z->minblk = VRT$ALIGN_UP(sizeof(fblk) + FTAIL, align);
    /* GRND_NONBLOCK: a process must not stall at start-up for this key. If
     * no entropy is available yet (very early boot) or getrandom() is
     * missing or filtered, address and time still make the key differ
     * between zones and runs, which is what damage detection needs.
     * Windows: BCryptGenRandom with the system-preferred RNG, which does
     * not block either; the same fallback applies if it fails.
     * macOS, iOS: arc4random_buf, which has no way to fail. Not getentropy:
     * the header with it is not in the SDK of every version of iOS, and the
     * App Store has taken it for a private routine. */
#ifdef _WIN32
    if (!BCRYPT_SUCCESS(BCryptGenRandom(NULL, (PUCHAR) &z->secret, (ULONG) sizeof z->secret,
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        z->secret = mix64((uint64_t) (uintptr_t) z ^ (uint64_t) time(NULL));
#elif defined(VRT$APPLE)
    arc4random_buf(&z->secret, sizeof z->secret);
#else
    if (getrandom(&z->secret, sizeof z->secret, GRND_NONBLOCK) != (ssize_t) sizeof z->secret)
        z->secret = mix64((uint64_t) (uintptr_t) z ^ (uint64_t) time(NULL));
#endif
    {
        char c[ENV_MAX];
        if (vrt$$env_value("VRT_VM_CHECK", c, sizeof c) == 1) {
            if (vrt$$contains(c, "full")) z->check |= CHK_FULL;
            if (vrt$$contains(c, "abort")) z->check |= CHK_ABORT;
        }
    }
    z->qsize = qs;
    z->extend = (size_t) (extend_size && *extend_size ? *extend_size : 16) * PAGELET;
    z->initial = (size_t) (initial_size ? *initial_size : 0) * PAGELET;
    z->page_limit = (size_t) (page_limit ? *page_limit : 0) * PAGELET;
    z->get_page = get_page;
    z->free_page = free_page;
    vrt$$mutex_init(&z->mtx);
    if (alg == LIB$K_VM_FIXED) {
        z->fixed_bs = block_size_for(z, (uint64_t) arg);
        z->la[0].bsize = z->fixed_bs;
        z->nla = 1;
    }
    g_zones[id] = z;
    vrt$$mutex_unlock(&g_reg);

    /* area_new() adds area header and sentinel to what it is asked for;
     * asking for a little less keeps the first mapping at about
     * initial_size instead of one page more */
    if (z->initial) {
        vrt$$mutex_lock(&z->mtx);
        area_new(z, z->initial > z->hdr * 4 ? z->initial - z->hdr * 4 : z->hdr);
        vrt$$mutex_unlock(&z->mtx);
    }
    *zone_id = id;
    return SS$_NORMAL;
}

/*
* Function: zone_clear
*
* Description: Gives every area of zone z back and makes the zone empty: no
*              free list, no lookaside lists, nothing mapped or in use. The
*              zone itself stays.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       The count of the free list's nodes is cleared with the list
*   2026-12-29  Bruli       Claude       The quarantine is cleared with the areas its blocks lay in
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void zone_clear(zone *z)
{
    area *a = z->areas, *n;
    while (a) {
        n = a->next;
        area_release(z, a);
        a = n;
    }
    z->areas = NULL;
    z->free_head = NULL;
    z->nfree = 0;
    if (z->alg == LIB$K_VM_FIXED) {
        z->la[0].head = NULL;
        z->la[0].count = 0;
    } else {
        vrt$$fill(z->la, 0, sizeof z->la);
        z->nla = 0;
    }
    z->mapped = z->inuse_bytes = z->inuse_blocks = 0;
    /* the blocks that waited went with their areas */
    vrt$$fill(z->quar, 0, sizeof z->quar);
    vrt$$fill(z->qsz, 0, sizeof z->qsz);
    z->qhead = z->qn = 0;
    z->qbytes = 0;
    z->qlost = 0;
}

/*
* Function: lib$delete_vm_zone
*
* Description: The zone leaves the registry first, so no new call can find it;
*              then its areas are released under its own mutex. The blocks that
*              wait in the quarantine are examined before that (quar_drain):
*              one that was written to after it was given back ends the
*              process, and LIB$_BADTAGVAL says one of them has a damaged
*              header or lies next to damage - the zone is deleted all the
*              same. Else SS$_NORMAL, or LIB$_BADZONE for no zone, the default
*              zone or an unknown id.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*
* Side effects: Changes g_reg and g_zones.
*               Through quar_drain, zone_get: changes g_default_once and
*               g_fatal_entered; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       Unmaps the control block's guard page too
*   2026-12-30  Bruli       Claude       The blocks that wait in the quarantine are examined before the zone goes
*   2026-12-30  Bruli       Claude       A waiting block that was written to ends the process; it was LIB$_BADTAGVAL
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int lib$delete_vm_zone(const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z;
    if (!zone_id || *zone_id == 0) return LIB$_BADZONE;
    z = zone_get(zone_id, &st);
    if (!z) return st;
    vrt$$mutex_lock(&g_reg);
    g_zones[z->id] = NULL;
    vrt$$mutex_unlock(&g_reg);
    vrt$$mutex_lock(&z->mtx);
    /* the blocks that wait are looked at a last time: what was written
     * into one of them after its free would otherwise go with the zone,
     * never found (it ends the process: quar_out). The zone is deleted
     * whatever the status. */
    st = quar_drain(z, 1, "LIB$DELETE_VM_ZONE");
    zone_clear(z);
    vrt$$mutex_unlock(&z->mtx);
    vrt$$mutex_destroy(&z->mtx);
    nx_unmap(z, z->ctl_len + pagesize());              /* + guard */
    return st;
}

/*
* Function: lib$reset_vm_zone
*
* Description: LIB$RESET_VM_ZONE: frees every block of the zone at once and
*              gives its areas back; a zone with an initial size gets a fresh
*              initial area. The blocks that wait in the quarantine are
*              examined before that (quar_drain): one that was written to after
*              it was given back ends the process, and LIB$_BADTAGVAL says one
*              of them has a damaged header or lies next to damage - the zone
*              is reset all the same. Else SS$_NORMAL, or the status for an
*              unknown zone id.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*
* Side effects: Through quar_drain, zone_get: changes g_default_once,
*               g_fatal_entered and g_reg; writes files, pipes or devices; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-30  Bruli       Claude       The blocks that wait in the quarantine are examined before the zone is reset
*   2026-12-30  Bruli       Claude       A waiting block that was written to ends the process; it was LIB$_BADTAGVAL
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int lib$reset_vm_zone(const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    if (!z) return st;
    vrt$$mutex_lock(&z->mtx);
    /* as LIB$DELETE_VM_ZONE: a last look at the blocks that wait */
    st = quar_drain(z, 1, "LIB$RESET_VM_ZONE");
    zone_clear(z);
    if (z->initial) area_new(z, z->initial > z->hdr * 4 ? z->initial - z->hdr * 4 : z->hdr);
    vrt$$mutex_unlock(&z->mtx);
    return st;
}

/* ================================================================== */
/* allocation                                                         */
/* ================================================================== */
static unsigned int verify_locked(zone *z, const char *found_by);

/*
 * The lookaside link is stored in the header (offset 16, the nbytes slot,
 * unused while the block is parked), not in the data: the free fill
 * pattern stays intact, and a write into a freed block's data cannot
 * redirect the list. Behind the link, where an allocated block has the
 * checksum of its header, a parked block has the keyed sum of its address,
 * its size and that link (list_sum): what a write past the end of the block
 * in front made of the size or of the link is found before the block is
 * taken (la_ok).
 */
/*
* Function: release_block
*
* Description: give a block back (lookaside or first fit); z->mtx held
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       A parked block gets the keyed sum of its address, its size and its link
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void release_block(zone *z, char *b)
{
    lalist *l = la_find(z, BSIZE(b), 1);
    if (l) {
        HEAD(b) |= F_LOOKASIDE;
        *(char **) (b + 16) = l->head;
        ((blkhdr *) b)->hcheck = list_sum(z, b, (uint64_t) (uintptr_t) l->head);
        l->head = b;
        l->count++;
    } else {
        ff_free(z, b);
    }
}

/*
* Function: all_fill
*
* Description: 1 if each of the n bytes at p is c, 0 if one of them is not:
*              whether memory that was given back still holds the fill it got
*              then. Every block is passed through here when it leaves the
*              quarantine and again when it is handed out, so the loop is
*              written for the compiler: FILL_STEP bytes at a time, each byte
*              compared and the differences gathered in one byte, with no way
*              out in the middle of a step - a loop of a fixed number of
*              passes, which GCC and clang turn into a few wide compares on
*              x86-64 and on arm64. A loop that leaves at the first byte that
*              differs is one they have to run byte by byte. Bytes are read,
*              never words: nothing is assumed about where the memory begins.
*
* Parameters:
*
*       Parameter  Datatype       const/volatile  Input/Output/Both
*       p          char *         const           IN
*       n          size_t         -               IN
*       c          unsigned char  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-29  Bruli       Claude       New: freed memory is held against its fill
*   2026-12-30  Bruli       Claude       In steps of FILL_STEP bytes with no way out inside a step, for the compiler to widen
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int all_fill(const char *p, size_t n, unsigned char c)
{
    unsigned char diff = 0;                            /* the bits in which a byte was not c */
    size_t i = 0, k;
    for (; n - i >= FILL_STEP && diff == 0; i += FILL_STEP)
        for (k = 0; k != FILL_STEP; k++) diff |= (unsigned char) ((unsigned char) p[i + k] ^ c);
    for (; i != n; i++) diff |= (unsigned char) ((unsigned char) p[i] ^ c);
    return diff == 0;
}

/*
* Function: quar_ok
*
* Description: 1 if b is a block of zone z that waits in the quarantine with
*              the size bs noted for it: aligned and inside an area, its header
*              a block's of this zone with the three flags of a waiting block
*              and that size, and the keyed sum of address, size and flags that
*              quar_in gave it (list_sum) - so a header written over from the
*              block in front is not believed. The memory behind the header is
*              not looked at here (all_fill).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    const           IN
*       bs         size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-29  Bruli       Claude       New (the quarantine)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int quar_ok(zone *z, const char *b, size_t bs)
{
    const blkhdr *h = (const blkhdr *) b;
    const area *a = NULL;
    int ok = b != NULL && !((uintptr_t) b & (z->align - 1));
    if (ok) {
        a = area_of(z, b);
        ok = a != NULL;
    }
    if (ok) {
        ok = h->magic == BLK_MAGIC && h->zone == z->id &&
             (h->head & (F_CINUSE | F_LOOKASIDE | F_QUAR)) == (F_CINUSE | F_LOOKASIDE | F_QUAR) &&
             (h->head & ~F_MASK) == bs && bs >= z->minblk && !(bs & (z->align - 1)) &&
             bs <= (size_t) (a->end - b) && h->hcheck == list_sum(z, b, QUAR_LINK);
    }
    return ok;
}

/*
* Function: quar_out
*
* Description: The oldest block of zone z's quarantine leaves it (z->mtx held,
*              at least one block waits). It is examined first: its header
*              (quar_ok), its memory, which must still hold the fill it got
*              when it was freed (all_fill), and the blocks at its two ends
*              (neighbours_ok). A block that passes goes back to the zone's
*              lists - with listed 0 straight to the free list, for a zone that
*              is short of memory (ff_alloc). A block whose memory was written
*              to after it was given back ends the process, with a report that
*              names routine (freed_written). One whose header does not pass,
*              or which lies next to damage, is reported, counted (qlost) and
*              never handed out again, and the status is LIB$_BADTAGVAL.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       listed     int       -               IN
*       routine    char *    const           IN
*
* Side effects: Through freed_written, neighbours_ok, report_bad: changes
*               g_fatal_entered; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-29  Bruli       Claude       New (the quarantine)
*   2026-12-30  Bruli       Claude       A block that was written to ends the process (routine: who is named in the report)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static unsigned int quar_out(zone *z, int listed, const char *routine)
{
    const unsigned int slot = z->qhead;
    char *b = z->quar[slot];
    const size_t bs = z->qsz[slot];
    unsigned int st = SS$_NORMAL;

    z->quar[slot] = NULL;
    z->qsz[slot] = 0;
    z->qhead = (slot + 1) % QUAR_SLOTS;
    z->qn--;
    z->qbytes -= bs;
    if (!quar_ok(z, b, bs)) {
        report_bad(z, b, 1);
        st = LIB$_BADTAGVAL;
    } else if (!all_fill(b + z->hdr, bs - z->hdr, z->ffill)) {
        /* counted first: until the process has ended the zone is what its
         * verifier expects, for a thread that looks in the meantime */
        z->qlost++;
        freed_written(routine, z, b, b + z->hdr, bs - z->hdr);
    } else {
        st = neighbours_ok(z, b);
    }
    if (VRT$OK(st)) {
        HEAD(b) &= ~(F_LOOKASIDE | F_QUAR);
        ((blkhdr *) b)->hcheck = 0;
        if (listed) release_block(z, b);
        else ff_free(z, b);
    } else {
        z->qlost++;
    }
    return st;
}

/*
* Function: quar_drain
*
* Description: Every block of zone z's quarantine leaves it (quar_out; z->mtx
*              held). SS$_NORMAL, or LIB$_BADTAGVAL if the header of one of
*              them was found damaged - the others leave all the same. routine
*              is the routine of the library that is named if the process ends
*              for a block that was written to.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       listed     int       -               IN
*       routine    char *    const           IN
*
* Side effects: Through quar_out: changes g_fatal_entered; writes files, pipes
*               or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-29  Bruli       Claude       New (the quarantine)
*   2026-12-30  Bruli       Claude       Takes the name of the routine for the report of a block that was written to
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static unsigned int quar_drain(zone *z, int listed, const char *routine)
{
    unsigned int st = SS$_NORMAL;
    while (z->qn != 0) {
        const unsigned int one = quar_out(z, listed, routine);
        if (!VRT$OK(one)) st = one;
    }
    return st;
}

/*
* Function: quar_in
*
* Description: The block at b, just given back and filled, enters zone z's
*              quarantine (z->mtx held): it is marked (F_QUAR, with the flags
*              of a parked block), gets the keyed sum of its address, size and
*              flags, and is noted with its size in the control block. Then the
*              oldest blocks leave while the quarantine holds more than it may
*              (QUAR_SLOTS, QUAR_BYTES); the status is theirs (quar_out). A
*              block larger than QUAR_BYTES does not enter: it goes to the
*              zone's lists at once, and the blocks that wait stay.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
*       routine    char *    const           IN
*
* Side effects: Through quar_out: changes g_fatal_entered; writes files, pipes
*               or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-29  Bruli       Claude       New (the quarantine)
*   2026-12-30  Bruli       Claude       A block larger than QUAR_BYTES does not enter, and pushes no other out
*   2026-12-30  Bruli       Claude       Takes the name of the routine for the report of a block that was written to
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static unsigned int quar_in(zone *z, char *b, const char *routine)
{
    const size_t bs = BSIZE(b);
    unsigned int st = SS$_NORMAL;

    if (bs > QUAR_BYTES) {
        /* larger than all the quarantine may hold: it cannot wait, and
         * every block that waits would have to leave to make room for it
         * - one free of a large block, and the wait of all the others
         * was over. It goes to the lists (the caller has examined its
         * neighbours and filled it); the others stay. */
        release_block(z, b);
    } else {
        /* at most QUAR_SLOTS - 1 blocks stay, so the slot of the next
         * block that comes is free */
        const unsigned int slot = (z->qhead + z->qn) % QUAR_SLOTS;
        HEAD(b) |= F_LOOKASIDE | F_QUAR;
        ((blkhdr *) b)->hcheck = list_sum(z, b, QUAR_LINK);
        z->quar[slot] = b;
        z->qsz[slot] = bs;
        z->qn++;
        z->qbytes += bs;
        /* this block alone is within both limits, so it stays */
        while (z->qn == QUAR_SLOTS || z->qbytes > QUAR_BYTES) {
            const unsigned int one = quar_out(z, 1, routine);
            if (!VRT$OK(one)) st = one;
        }
    }
    return st;
}

/*
* Function: vrt$$zone_flush
*
* Description: Lets every block of the quarantine of the zone *zone_id (NULL:
*              the default zone) go back to the zone's lists, examined as
*              always (quar_drain). For the tests, which have to bring a freed
*              block onto a list to damage the list on purpose; no routine of
*              the library calls it and it is not exported. SS$_NORMAL,
*              LIB$_BADZONE, or LIB$_BADTAGVAL for a block whose header was
*              found damaged; one that was written to ends the process.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*
* Side effects: Through quar_drain, zone_get: changes g_default_once,
*               g_fatal_entered and g_reg; writes files, pipes or devices; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-29  Bruli       Claude       New (the quarantine)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int vrt$$zone_flush(const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    if (z) {
        vrt$$mutex_lock(&z->mtx);
        st = quar_drain(z, 1, "vrt$$zone_flush");
        vrt$$mutex_unlock(&z->mtx);
    }
    return st;
}

/*
* Function: get_common
*
* Description: The common part of LIB$GET_VM and LIB$GET_VM_64: a block of
*              nbytes in the zone (the default zone for no zone id), its
*              address stored at base. The size is checked before any size
*              arithmetic (at most 2^46 bytes, and the fixed size of a
*              fixed-size zone); with full checking the zone is verified first.
*              The block comes from a lookaside list where one has it, from the
*              free list or a new area otherwise, and gets its header and
*              trailer. Whichever list it comes from, the entry and the blocks
*              at its two ends are examined before it is taken (la_ok,
*              fnode_ok, neighbours_ok): damage is answered with
*              LIB$_BADTAGVAL, and the lists are then as they were. The memory
*              that is handed out must still hold the fill it got when it was
*              freed (all_fill); if it does not, it was written to after its
*              free, and the process ends (freed_written). SS$_NORMAL or the
*              failure status (LIB$_BADBLOSIZ, LIB$_BADTAGVAL, LIB$_PAGLIMEXC,
*              LIB$_INSVIRMEM, the verification's).
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       nbytes     uint64_t        -               IN
*       base       void *          -               IN/OUT
*       zone_id    unsigned int *  const           IN
*
* Side effects: Through ff_alloc, freed_written, neighbours_ok, report_bad,
*               verify_locked, zone_get: changes g_default_once,
*               g_fatal_entered and g_reg; writes files, pipes or devices; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       VMSRT 0.5.0: a damaged free list is LIB$_BADTAGVAL, not LIB$_INSVIRMEM
*   2026-12-28  Bruli       Claude       A block is examined before it is taken, not put back after (ff_free merged)
*   2026-12-28  Bruli       Claude       A parked block examined by la_ok: its zone, its size and its keyed sum too
*   2026-12-29  Bruli       Claude       A parked block is handed out only if its memory still holds the fill
*   2026-12-30  Bruli       Claude       Freed memory that was written to ends the process, also when the full check finds it
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static unsigned int get_common(uint64_t nbytes, void *base,
                               const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    size_t bs;
    char *b = NULL;
    lalist *l;

    if (!z) return st;
    /* 2^46 (64 TiB) caps the size before any size arithmetic, so the block
     * size computation cannot overflow */
    if (nbytes == 0 || nbytes > ((uint64_t) 1 << 46)) return LIB$_BADBLOSIZ;
    if (z->alg == LIB$K_VM_FIXED && nbytes > (uint64_t) z->alg_arg)
        return LIB$_BADBLOSIZ;
    vrt$$mutex_lock(&z->mtx);
    if ((z->check & CHK_FULL) && !VRT$OK(st = verify_locked(z, "LIB$GET_VM"))) {
        vrt$$mutex_unlock(&z->mtx);
        return st;
    }
    bs = z->alg == LIB$K_VM_FIXED ? z->fixed_bs : block_size_for(z, nbytes);
    l = la_find(z, bs, 0);
    /* Whichever list the block comes from, it is examined where it lies -
     * the entry, and the blocks at its two ends - before it is taken: a
     * damaged entry must not route the allocator to an address of somebody's
     * choosing, and a block next to damage is never handed out. Nothing is
     * taken that would have to be put back (ff_alloc does the same for the
     * free list). */
    if (l && l->head) {
        b = l->head;
        if (!la_ok(z, l, b)) {
            report_bad(z, b, 1);
            st = LIB$_BADTAGVAL;
        } else {
            st = neighbours_ok(z, b);
        }
        /* and its memory holds the fill, as ff_alloc demands of a block of
         * the free list - or the process ends, as there */
        if (VRT$OK(st) && !all_fill(b + z->hdr, BSIZE(b) - z->hdr, z->ffill))
            freed_written("LIB$GET_VM", z, b, b + z->hdr, BSIZE(b) - z->hdr);
        if (!VRT$OK(st)) {
            vrt$$mutex_unlock(&z->mtx);
            return st;
        }
        l->head = *(char **) (b + 16);
        l->count--;
        HEAD(b) &= ~F_LOOKASIDE;
    } else {
        errno = 0;
        b = ff_alloc(z, bs);
        if (!b) {
            /* EFAULT: ff_alloc came to a node of the free list that is
             * none, to a list that ends before its last node, or to a block
             * next to damage - which must not be taken for a lack of
             * memory: a program would free something and try again */
            st = errno == EFAULT ? LIB$_BADTAGVAL
                 : (z->page_limit && errno == ENOSPC) ? LIB$_PAGLIMEXC : LIB$_INSVIRMEM;
            vrt$$mutex_unlock(&z->mtx);
            return st;
        }
    }
    set_tags(z, b, nbytes);
    z->gets++;
    z->inuse_blocks++;
    z->inuse_bytes += BSIZE(b);
    vrt$$mutex_unlock(&z->mtx);
    /* the fill runs after the unlock: it can be large and touches only the
     * caller's new block */
    if (z->flags & LIB$M_VM_GET_FILL0) vrt$$fill(b + z->hdr, 0, (size_t) nbytes);
    else if (z->flags & LIB$M_VM_GET_FILL1) vrt$$fill(b + z->hdr, 0xFF, (size_t) nbytes);
    *(void **) base = b + z->hdr;
    return SS$_NORMAL;
}

/*
 * Alignment and area membership are checked before the header is read (a
 * wild pointer must not fault). A parked or free block yields
 * LIB$_MEMALRFRE: double free is reported, not executed.
 */
/*
* Function: block_of
*
* Description: locate and validate an allocated block; z->mtx held
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       p          char *    const           IN
*       pb         char **   -               OUT
*
* Side effects: Through report_bad: writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static unsigned int block_of(zone *z, const char *p, char **pb)
{
    char *b;
    int k;
    if (!p) return LIB$_BADBLOADR;
    b = (char *) p - z->hdr;
    if (((uintptr_t) p & (z->align - 1)) || !area_of(z, b) ||
        ((blkhdr *) b)->magic != BLK_MAGIC || ((blkhdr *) b)->zone != z->id)
        return LIB$_BADBLOADR;
    if (!(HEAD(b) & F_CINUSE) || (HEAD(b) & F_LOOKASIDE)) return LIB$_MEMALRFRE;
    if ((k = tags_bad(z, b)) != 0) {
        report_bad(z, b, k);
        return LIB$_BADTAGVAL;
    }
    *pb = b;
    return SS$_NORMAL;
}

/*
* Function: free_common
*
* Description: The common part of LIB$FREE_VM and LIB$FREE_VM_64: gives the
*              block at base back to its zone. The block's header, trailer,
*              zone and size are checked against nbytes and zone_id first - a
*              block that does not match is refused, not freed - and with full
*              checking the whole zone is verified. given says whether the
*              caller passed a size at all: without one the block is freed only
*              in a zone made with LIB$M_VM_BOUNDARY_TAGS, as on OpenVMS, and
*              refused with LIB$_WRONUMARG in every other. The block is then
*              filled with the zone's free fill and enters the quarantine
*              (quar_in); it is on no list of the zone until it leaves that.
*              SS$_NORMAL, or LIB$_BADBLOADR, LIB$_BADBLOSIZ, LIB$_MEMALRFRE,
*              LIB$_WRONUMARG or the verification's status for a block that was
*              not freed; LIB$_BADTAGVAL if this block was freed and a block
*              freed earlier, which left the quarantine now, was found with a
*              damaged header or next to damage. If that block was written to
*              after its free, the process ends (quar_out).
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       nbytes     uint64_t        -               IN
*       given      int             -               IN
*       base       void *          const           IN
*       zone_id    unsigned int *  const           IN
*
* Side effects: Through block_of, neighbours_ok, quar_in, verify_locked,
*               zone_get: changes g_default_once, g_fatal_entered and g_reg;
*               writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-29  Bruli       Claude       Freed memory is filled in every zone, and the block waits in the quarantine
*   2026-12-30  Bruli       Claude       A free without a size only in a zone made with LIB$M_VM_BOUNDARY_TAGS; a size of 0 no longer skips the comparison
*   2026-12-30  Bruli       Claude       A block leaving the quarantine that was written to ends the process, also when the full check finds it
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static unsigned int free_common(uint64_t nbytes, int given, const void *base,
                                const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    char *b = NULL;
    size_t bs;

    if (!z) return st;
    if (!base) return LIB$_WRONUMARG;
    /* The size is part of every free: it is what the caller believes the
     * block to be, held against what the zone knows it is. OpenVMS lets it
     * be left out in one case, a zone made with LIB$M_VM_BOUNDARY_TAGS
     * (a note in the LIB$ manual, at LIB$FREE_VM), and so does this
     * routine - for that zone and for no other, although every zone here
     * has its tags: a free that is not held against a size is then one the
     * zone's maker asked for, not one any caller can have by passing
     * nothing. The default zone has no such flag, as on OpenVMS. (z->flags
     * is set once, when the zone is made, and read here without the lock
     * like the algorithm in get_common.) */
    if (!given && !(z->flags & LIB$M_VM_BOUNDARY_TAGS)) return LIB$_WRONUMARG;
    vrt$$mutex_lock(&z->mtx);
    if ((z->check & CHK_FULL) && !VRT$OK(st = verify_locked(z, "LIB$FREE_VM"))) {
        vrt$$mutex_unlock(&z->mtx);
        return st;
    }
    if (!VRT$OK(st = block_of(z, *(char * const *) base, &b)) ||
        !VRT$OK(st = neighbours_ok(z, b))) {
        vrt$$mutex_unlock(&z->mtx);
        return st;
    }
    /* as on OpenVMS, the size given to LIB$FREE_VM must be the size that was
     * allocated. A size of 0 does not come here (the callers answer it with
     * LIB$_BADBLOSIZ, as OpenVMS does): it is no way around the comparison. */
    if (given && nbytes != ((blkhdr *) b)->nbytes) {
        vrt$$mutex_unlock(&z->mtx);
        return LIB$_BADBLOSIZ;
    }
    bs = BSIZE(b);
    /* The free fill covers the whole block including the old trailer, and
     * the checksum is cleared: a freed block can never verify as allocated
     * again, so use after free and double free are detected. The fill is
     * written in every zone, with or without LIB$M_VM_FREE_FILL0/1: what
     * the block held is gone from memory - nothing of it is handed to the
     * next owner or read through an old pointer - and it is the value a
     * later look holds the memory against (quar_out, ff_alloc, the
     * verification). It costs a pass over the block; safe comes before
     * fast. */
    vrt$$fill(b + z->hdr, z->ffill, bs - z->hdr);
    ((blkhdr *) b)->nbytes = 0;
    ((blkhdr *) b)->hcheck = 0;
    z->frees++;
    z->inuse_blocks--;
    z->inuse_bytes -= bs;
    /* not back to the lists yet: into the quarantine (F_QUAR). Its status
     * is that of a block freed earlier which left the quarantine now and
     * did not pass with its header or its neighbours; this block is given
     * back either way. (A block that was written to ends the process.) */
    st = quar_in(z, b, "LIB$FREE_VM");
    vrt$$mutex_unlock(&z->mtx);
    return st;
}

/*
* Function: check_common
*
* Description: The common part of VRT$VM_CHECK and vrt$$zcheck_len: verifies
*              the header and the trailer of the allocated block whose address
*              is stored at base_address, and its neighbours, under the zone's
*              lock; with nbytes not 0 also that the block was allocated with
*              exactly nbytes bytes (LIB$_BADBLOSIZ otherwise).
*
* Parameters:
*
*       Parameter     Datatype        const/volatile  Input/Output/Both
*       base_address  void *          const           IN
*       zone_id       unsigned int *  const           IN
*       nbytes        uint64_t        -               IN
*
* Side effects: Through block_of, neighbours_ok, zone_get: changes
*               g_default_once and g_reg; writes files, pipes or devices; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Taken out of vrt$vm_check, size comparison added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static unsigned int check_common(const void *base_address, const unsigned int *zone_id, uint64_t nbytes)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    char *b;
    if (!z) return st;
    if (!base_address) return LIB$_WRONUMARG;
    vrt$$mutex_lock(&z->mtx);
    st = block_of(z, *(char * const *) base_address, &b);
    if (VRT$OK(st)) st = neighbours_ok(z, b);
    /* A descriptor whose length is larger than its block would let a reader
     * run past the block, and the trailer check would not notice: the
     * trailer lies where the block ends, not where the descriptor says. So
     * a caller that knows the length a block must have (STR$, for a class D
     * string: its length is the size it was allocated with) has it compared
     * with what the header recorded. */
    if (VRT$OK(st) && nbytes && nbytes != ((blkhdr *) b)->nbytes) st = LIB$_BADBLOSIZ;
    vrt$$mutex_unlock(&z->mtx);
    return st;
}

/*
* Function: vrt$vm_check
*
* Description: Verify header and trailer of one allocated block (base_address
*              is the address of the pointer, as for LIB$FREE_VM).
*              LIB$_BADTAGVAL if the block or a neighbour is damaged.
*
* Parameters:
*
*       Parameter     Datatype        const/volatile  Input/Output/Both
*       base_address  void *          const           IN
*       zone_id       unsigned int *  const           IN
*
* Side effects: Through check_common: changes g_default_once and g_reg; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-06  Bruli       Claude       Body moved to check_common
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int vrt$vm_check(const void *base_address, const unsigned int *zone_id)
{
    return check_common(base_address, zone_id, 0);
}

/*
* Function: vrt$$zcheck
*
* Description: Checks the header and the trailer of the block p of zone zone_id
*              (vrt$vm_check). SS$_NORMAL or the damage found.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       zone_id    unsigned int  -               IN
*       p          void *        const           IN
*
* Side effects: Through vrt$vm_check: changes g_default_once and g_reg; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int vrt$$zcheck(unsigned int zone_id, const void *p)
{
    return vrt$vm_check(&p, &zone_id);
}

/*
* Function: vrt$$zcheck_len
*
* Description: Checks the header and the trailer of the block p of zone zone_id
*              and that it was allocated with exactly n bytes. SS$_NORMAL,
*              LIB$_BADBLOSIZ for another size, or the damage found.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       zone_id    unsigned int  -               IN
*       p          void *        const           IN
*       n          uint64_t      -               IN
*
* Side effects: Through check_common: changes g_default_once and g_reg; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       New: the length of a class D string is checked
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int vrt$$zcheck_len(unsigned int zone_id, const void *p, uint64_t n)
{
    /* n of 0 would mean "do not compare" to check_common; a class D string
     * of length 0 has no block, so a block asked about here is never 0 */
    if (n == 0) return LIB$_BADBLOSIZ;
    return check_common(&p, &zone_id, n);
}

/*
* Function: lib$get_vm
*
* Description: LIB$GET_VM: a block of *number_of_bytes bytes in the zone
*              *zone_id (the default zone if none), its address stored at
*              base_address - the address of a pointer, as on OpenVMS (see
*              get_common).
*
* Parameters:
*
*       Parameter        Datatype        const/volatile  Input/Output/Both
*       number_of_bytes  int *           const           IN
*       base_address     void *          -               IN/OUT
*       zone_id          unsigned int *  const           IN
*
* Side effects: Through get_common: changes g_default_once, g_fatal_entered and
*               g_reg; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int lib$get_vm(const int *number_of_bytes, void *base_address,
                        const unsigned int *zone_id)
{
    if (!number_of_bytes || !base_address) return LIB$_WRONUMARG;
    if (*number_of_bytes <= 0) return LIB$_BADBLOSIZ;
    return get_common((uint64_t) *number_of_bytes, base_address, zone_id);
}

/*
* Function: lib$free_vm
*
* Description: LIB$FREE_VM: gives the block whose address is stored at
*              base_address back to the zone *zone_id; the size must be the one
*              it was allocated with (see free_common). A size of 0 or less is
*              LIB$_BADBLOSIZ, as on OpenVMS; no size at all (number_of_bytes
*              NULL) is taken for a zone made with LIB$M_VM_BOUNDARY_TAGS only
*              and is LIB$_WRONUMARG for any other.
*
* Parameters:
*
*       Parameter        Datatype        const/volatile  Input/Output/Both
*       number_of_bytes  int *           const           IN
*       base_address     void *          const           IN
*       zone_id          unsigned int *  const           IN
*
* Side effects: Through free_common: changes g_default_once, g_fatal_entered
*               and g_reg; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-30  Bruli       Claude       A size of 0 is LIB$_BADBLOSIZ; it was taken as "size not known" and freed the block unchecked
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int lib$free_vm(const int *number_of_bytes, const void *base_address,
                         const unsigned int *zone_id)
{
    /* 0 is no size: the LIB$ manual wants a number above zero, and answers
     * anything else with LIB$_BADBLOSIZ */
    if (number_of_bytes && *number_of_bytes <= 0) return LIB$_BADBLOSIZ;
    return free_common(number_of_bytes ? (uint64_t) *number_of_bytes : 0,
                       number_of_bytes != NULL, base_address, zone_id);
}

/*
* Function: lib$get_vm_64
*
* Description: LIB$GET_VM_64: as LIB$GET_VM, with a quadword size.
*
* Parameters:
*
*       Parameter        Datatype        const/volatile  Input/Output/Both
*       number_of_bytes  uint64_t *      const           IN
*       base_address     void *          -               IN/OUT
*       zone_id          unsigned int *  const           IN
*
* Side effects: Through get_common: changes g_default_once, g_fatal_entered and
*               g_reg; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int lib$get_vm_64(const uint64_t *number_of_bytes, void *base_address,
                           const unsigned int *zone_id)
{
    if (!number_of_bytes || !base_address) return LIB$_WRONUMARG;
    return get_common(*number_of_bytes, base_address, zone_id);
}

/*
* Function: lib$free_vm_64
*
* Description: LIB$FREE_VM_64: as LIB$FREE_VM, with a quadword size - also in
*              what it answers a size of 0 and no size with.
*
* Parameters:
*
*       Parameter        Datatype        const/volatile  Input/Output/Both
*       number_of_bytes  uint64_t *      const           IN
*       base_address     void *          const           IN
*       zone_id          unsigned int *  const           IN
*
* Side effects: Through free_common: changes g_default_once, g_fatal_entered
*               and g_reg; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-30  Bruli       Claude       A size of 0 is LIB$_BADBLOSIZ, as for LIB$FREE_VM
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int lib$free_vm_64(const uint64_t *number_of_bytes,
                            const void *base_address,
                            const unsigned int *zone_id)
{
    if (number_of_bytes && *number_of_bytes == 0) return LIB$_BADBLOSIZ;
    return free_common(number_of_bytes ? *number_of_bytes : 0,
                       number_of_bytes != NULL, base_address, zone_id);
}

/* ================================================================== */
/* page allocation (LIB$GET_VM_PAGE)                                  */
/* ================================================================== */
/*
 * LIB$GET_VM_PAGE mappings are recorded, so LIB$FREE_VM_PAGE unmaps only
 * what it handed out, with the same length (an munmap of a caller-supplied
 * range could remove foreign mappings). If the table is full the pages are
 * still returned but cannot be freed: a leak, never an unmap of the wrong
 * range.
 */
#define MAX_PAGEMAPS 4096
static struct { char *p; size_t len; } g_pages[MAX_PAGEMAPS];
static vrt$$mutex g_pmtx = VRT$MUTEX_INITIALIZER;

/*
* Function: lib$get_vm_page
*
* Description: LIB$GET_VM_PAGE: *number_of_pagelets pagelets (512 bytes each,
*              rounded up to whole pages) in a mapping of their own, not
*              executable, named VMS:LIB_VM_PAGE and followed by a guard page,
*              their address stored at base_address. LIB$_WRONUMARG,
*              LIB$_BADBLOSIZ for 0 pagelets, LIB$_INSVIRMEM.
*
* Parameters:
*
*       Parameter           Datatype        const/volatile  Input/Output/Both
*       number_of_pagelets  unsigned int *  const           IN
*       base_address        void *          -               IN/OUT
*
* Side effects: Changes g_pages and g_pmtx.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       A guard page behind the pages
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int lib$get_vm_page(const unsigned int *number_of_pagelets,
                             void *base_address)
{
    size_t len;
    char *m;
    int i;
    if (!number_of_pagelets || !base_address) return LIB$_WRONUMARG;
    if (*number_of_pagelets == 0) return LIB$_BADBLOSIZ;
    len = VRT$ALIGN_UP((size_t) *number_of_pagelets * PAGELET, pagesize());
    /* the pages end exactly at the guard: a caller that writes past the
     * pagelets it asked for (beyond the rounding to whole pages) faults at
     * once instead of writing into whatever the system mapped next */
    m = (char *) nx_map(len, pagesize(), "VMS:LIB_VM_PAGE", NULL);
    if (!m) return LIB$_INSVIRMEM;
    vrt$$mutex_lock(&g_pmtx);
    for (i = 0; i < MAX_PAGEMAPS && g_pages[i].p; i++)
        ;
    if (i < MAX_PAGEMAPS) {
        g_pages[i].p = m;
        g_pages[i].len = len;
    }
    vrt$$mutex_unlock(&g_pmtx);
    *(void **) base_address = m;
    return SS$_NORMAL;
}

/*
* Function: lib$free_vm_page
*
* Description: LIB$FREE_VM_PAGE: gives back the pagelets that LIB$GET_VM_PAGE
*              stored at base_address; the count must be the one they were
*              allocated with (LIB$_BADBLOADR otherwise).
*
* Parameters:
*
*       Parameter           Datatype        const/volatile  Input/Output/Both
*       number_of_pagelets  unsigned int *  const           IN
*       base_address        void *          const           IN
*
* Side effects: Changes g_pages and g_pmtx.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       Unmaps the guard page too
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int lib$free_vm_page(const unsigned int *number_of_pagelets,
                              const void *base_address)
{
    char *p;
    size_t len;
    int i;
    if (!number_of_pagelets || !base_address) return LIB$_WRONUMARG;
    p = *(char * const *) base_address;
    len = VRT$ALIGN_UP((size_t) *number_of_pagelets * PAGELET, pagesize());
    vrt$$mutex_lock(&g_pmtx);
    for (i = 0; i < MAX_PAGEMAPS; i++)
        if (g_pages[i].p == p) break;
    if (i == MAX_PAGEMAPS || g_pages[i].len != len) {
        vrt$$mutex_unlock(&g_pmtx);
        return LIB$_BADBLOADR;
    }
    g_pages[i].p = NULL;
    vrt$$mutex_unlock(&g_pmtx);
    nx_unmap(p, len + pagesize());                     /* + guard */
    return SS$_NORMAL;
}

/* ================================================================== */
/* verify, find, show, statistics                                     */
/* ================================================================== */
/*
* Function: verify_locked
*
* Description: Invariants of a zone, checked area by area:
*                every block: magic, zone id, size >= minimum, aligned, inside the area;
*                PINUSE matches the state of the previous block;
*                no two adjacent free blocks (coalescing is immediate);
*                a free block's footer equals its size;
*                the walk ends exactly at the sentinel;
*                the free list holds as many blocks as the walk found, each a free
*                block with the zone's keyed sum, linked both ways (fnode_ok);
*                lookaside lists hold parked blocks of their size with their
*                keyed sums (la_ok), counts match;
*                the quarantine holds waiting blocks of the sizes noted for
*                them with their keyed sums (quar_ok), and no other block of
*                the zone is marked as waiting but those found damaged when
*                they left;
*                the number of allocated blocks matches the statistics.
*              Broken structure returns LIB$_BADZONE (the zone cannot be
*              trusted any more); intact structure with damaged tags returns
*              LIB$_BADTAGVAL (some block was overrun). Free, parked or waiting
*              memory that no longer holds the zone's fill was written to after
*              it was freed: with found_by - the routine in whose course the
*              zone is verified, for VRT_VM_CHECK=full - the process ends
*              (freed_written); without it, for LIB$VERIFY_VM_ZONE, it is
*              reported and answered with LIB$_BADTAGVAL like a damaged tag.
*              The list walks examine every entry before they read through it -
*              its address first, then the entry (fnode_ok, la_ok) -, read the
*              link to the next one only from an entry that passed, and stop
*              after as many entries as the area walk found blocks, so a
*              damaged link can neither fault nor loop.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       found_by   char *    const           IN
*
* Side effects: Through freed_written, report_bad: changes g_fatal_entered;
*               writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       VMSRT 0.5.0: a link is read only from an entry that passed (fault at -O0)
*   2026-12-28  Bruli       Claude       Free blocks are examined with their keyed sum, parked blocks by la_ok
*   2026-12-29  Bruli       Claude       Free, parked and waiting blocks are held against the fill; the quarantine is examined
*   2026-12-30  Bruli       Claude       found_by: freed memory that was written to ends the process, unless LIB$VERIFY_VM_ZONE asks
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static unsigned int verify_locked(zone *z, const char *found_by)
{
    unsigned int st = SS$_NORMAL, tag = SS$_NORMAL;
    area *a;
    fblk *f;
    uint64_t nfree_walk = 0, nfree_list = 0, inuse = 0, nblocks = 0, nquar = 0;
    unsigned int q;
    int i, k;

    for (a = z->areas; a && VRT$OK(st); a = a->next) {
        char *b = a->first;
        int prev_inuse = 1;
        while (b < a->end) {
            size_t sz = BSIZE(b);
            int inuse_b = (HEAD(b) & F_CINUSE) != 0;
            if (((blkhdr *) b)->magic != BLK_MAGIC || ((blkhdr *) b)->zone != z->id ||
                sz < z->minblk || (sz & (z->align - 1)) || b + sz > a->end ||
                (((HEAD(b) & F_PINUSE) != 0) != prev_inuse) ||
                (!inuse_b && !prev_inuse) ||
                (!inuse_b && FOOT(b, sz) != sz)) {
                report_bad(z, b, 1);
                st = LIB$_BADZONE;
                break;
            }
            if (inuse_b && !(HEAD(b) & F_LOOKASIDE)) {
                inuse++;
                if ((k = tags_bad(z, b)) != 0) {
                    report_bad(z, b, k);
                    tag = LIB$_BADTAGVAL;
                }
            }
            /* Free memory holds the fill: a free block between its header
             * and its sum, a parked one and one in the quarantine behind
             * the header. A byte that differs was written after the free:
             * a program error, which ends the process when the zone is
             * verified in the course of an allocation or a free (found_by
             * names that routine). Asked by LIB$VERIFY_VM_ZONE, the
             * verifier answers it - it is the one place a program can ask
             * about its zone and go on, as VRT$STR_CHECK is for a string. */
            if (!inuse_b || (HEAD(b) & F_LOOKASIDE)) {
                const size_t fn = sz - z->hdr - (inuse_b ? 0 : FTAIL);
                if (!all_fill(b + z->hdr, fn, z->ffill)) {
                    if (found_by) freed_written(found_by, z, b, b + z->hdr, fn);
                    report_bad(z, b, 3);
                    tag = LIB$_BADTAGVAL;
                }
                if (HEAD(b) & F_QUAR) nquar++;
            }
            if (!inuse_b) nfree_walk++;
            nblocks++;
            prev_inuse = inuse_b;
            b += sz;
        }
        if (VRT$OK(st) && (b != a->end || !(HEAD(a->end) & F_CINUSE)))
            st = LIB$_BADZONE;
    }
    /* The free list. An entry is examined in full before anything is read
     * through it (fnode_ok: its address, its header, footer and sum, and
     * that both neighbours are free blocks of the zone that link back to
     * it), and the link to the next entry is read only from one that
     * passed. The step is not written as the third part of a for statement
     * for that reason: there it runs after every pass through the body,
     * also after the pass that found the entry to be no block of this zone
     * - and read the link of whatever the entry was. */
    f = z->free_head;
    while (f && VRT$OK(st)) {
        if (!fnode_ok(z, f) || ++nfree_list > nblocks)
            st = LIB$_BADZONE;
        else
            f = f->next;
    }
    /* The lookaside lists, by the same rule and with the examination
     * LIB$GET_VM makes before it takes a parked block (la_ok). */
    for (i = 0; i < MAX_LISTS && VRT$OK(st); i++) {
        char *b = z->la[i].head;
        uint64_t n = 0;
        while (b && VRT$OK(st)) {
            if (!la_ok(z, &z->la[i], b) || ++n > nblocks)
                st = LIB$_BADZONE;
            else
                b = *(char **) (b + 16);
        }
        if (n != z->la[i].count) st = LIB$_BADZONE;
    }
    /* The quarantine: every block noted in the control block is one (its
     * header, with the size that was noted), and the zone has as many
     * blocks marked F_QUAR as wait or were found damaged when they left. */
    for (q = 0; q < z->qn && VRT$OK(st); q++) {
        const unsigned int slot = (z->qhead + q) % QUAR_SLOTS;
        if (!quar_ok(z, z->quar[slot], z->qsz[slot])) st = LIB$_BADZONE;
    }
    if (VRT$OK(st) &&
        (nfree_walk != nfree_list || inuse != z->inuse_blocks || nquar != z->qn + z->qlost))
        st = LIB$_BADZONE;
    return VRT$OK(st) ? tag : st;
}

/*
* Function: lib$verify_vm_zone
*
* Description: LIB$VERIFY_VM_ZONE: checks every block of the zone (headers,
*              trailers, free lists, the fill of freed memory) under the zone's
*              lock. SS$_NORMAL, or the status of the first damage found or of
*              an unknown zone id. This is the routine a program asks about its
*              zone, so it answers also what ends the process elsewhere: freed
*              memory that was written to is LIB$_BADTAGVAL here.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*
* Side effects: Through verify_locked, zone_get: changes g_default_once,
*               g_fatal_entered and g_reg; writes files, pipes or devices; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int lib$verify_vm_zone(const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    if (!z) return st;
    vrt$$mutex_lock(&z->mtx);
    /* the routine that is asked: it answers, also what ends the process
     * where the allocator comes across it by itself (no found_by) */
    st = verify_locked(z, NULL);
    vrt$$mutex_unlock(&z->mtx);
    return st;
}

/*
* Function: lib$find_vm_zone
*
* Description: LIB$FIND_VM_ZONE: the next zone after the one context names (0
*              to start): its id into zone_id and context. LIB$_NOTFOU (context
*              reset to 0) when there is none, LIB$_WRONUMARG for a missing
*              argument.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       context    unsigned int *  -               IN/OUT
*       zone_id    unsigned int *  -               OUT
*
* Side effects: Changes g_reg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int lib$find_vm_zone(unsigned int *context, unsigned int *zone_id)
{
    unsigned int i;
    if (!context || !zone_id) return LIB$_WRONUMARG;
    vrt$$mutex_lock(&g_reg);
    for (i = *context + 1; i <= MAX_ZONES; i++)
        if (g_zones[i]) break;
    vrt$$mutex_unlock(&g_reg);
    if (i > MAX_ZONES) {
        *context = 0;
        return LIB$_NOTFOU;
    }
    *context = i;
    *zone_id = i;
    return SS$_NORMAL;
}

/*
* Function: show_int
*
* Description: Appends the integer v, with its sign, to the line l. (The line's
*              own routine writes numbers without a sign; an algorithm argument
*              is an int and is shown as the caller gave it.)
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       l          vrt$$line *  -               IN/OUT
*       v          int          -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: new (was %d of vsnprintf)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void show_int(vrt$$line *l, int v)
{
    /* the magnitude as an unsigned number: -v has no value for the smallest
     * int */
    unsigned int m = v < 0 ? 0u - (unsigned int) v : (unsigned int) v;
    if (v < 0) vrt$$line_text(l, "-");
    vrt$$line_num(l, m, 10);
}

/*
* Function: show_out
*
* Description: One line of LIB$SHOW_VM_ZONE goes where the caller wants it: to
*              the action routine act (with arg) as a string, or to the
*              standard output if there is none. The line is then empty, for
*              the caller's next one.
*
*              st is the status of the whole listing so far. A line is handed
*              out only while it is a success, and the action routine's answer
*              becomes the new one: after the first line an action routine
*              refuses, nothing more is given to it.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       act        lib$vm_action_rtn  -               IN
*       arg        void *             -               IN/OUT
*       l          vrt$$line *        -               IN/OUT
*       st         unsigned int *     -               IN/OUT
*
* Side effects: Calls act, which the caller passed: what that does is the
*               caller's.
*               Through vrt$$line_write: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added (as show_line, which formatted the line like printf)
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: takes the finished line (was show_line: vsnprintf, fprintf)
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: keeps the action routine's status, which was dropped
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void show_out(lib$vm_action_rtn act, void *arg, vrt$$line *l, unsigned int *st)
{
    if (VRT$OK(*st)) {
        if (!act) {
            vrt$$line_write(l, 1);
        } else {
            struct dsc$descriptor d;
            d.dsc$w_length = (unsigned short) l->n;
            d.dsc$b_dtype = DSC$K_DTYPE_T;
            d.dsc$b_class = DSC$K_CLASS_S;
            d.dsc$a_pointer = l->b;
            *st = act(&d, arg);
        }
    }
    l->n = 0;
}

/*
* Function: lib$show_vm_zone
*
* Description: LIB$SHOW_VM_ZONE: describes the zone - its name, algorithm,
*              sizes and, at higher detail levels, its areas and blocks - line
*              by line to the action routine act, or to the standard output.
*              SS$_NORMAL or the action routine's failure status: the listing
*              ends at the first line the action routine refuses.
*
*              Each line is put together here from its words and numbers
*              (vrt_int.h, "a line of text"); addresses are written as 0x and
*              upper-case hexadecimal digits, as in the report of a program
*              error.
*
* Parameters:
*
*       Parameter     Datatype           const/volatile  Input/Output/Both
*       zone_id       unsigned int *     const           IN
*       detail_level  int *              const           IN
*       act           lib$vm_action_rtn  -               IN
*       arg           void *             -               IN/OUT
*
* Side effects: Through show_out, zone_get: changes g_default_once and g_reg;
*               writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: the lines built without vsnprintf
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: the action routine's failure status returned; it ends the listing
*   2026-12-28  Bruli       Claude       VMSRT 0.5.0: free-list entries examined (fnode_ok) before they are listed
*   2026-12-30  Bruli       Claude       A line for the quarantine: the blocks that wait, and those found damaged when they left
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int lib$show_vm_zone(const unsigned int *zone_id,
                              const int *detail_level,
                              lib$vm_action_rtn act, void *arg)
{
    static const char *algn[] = { "?", "FIRST_FIT", "QUICK_FIT",
                                  "FREQ_SIZES", "FIXED" };
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    int lvl = detail_level ? *detail_level : 1, i;
    vrt$$line l;
    area *a;

    if (!z) return st;
    l.n = 0;
    vrt$$mutex_lock(&z->mtx);
    /* Zone Id = 3, Zone name = "NAME" (kernel name VMS:NAME) */
    vrt$$line_text(&l, "Zone Id = ");
    vrt$$line_num(&l, z->id, 10);
    vrt$$line_text(&l, ", Zone name = \"");
    vrt$$line_text(&l, z->name);
    vrt$$line_text(&l, "\" (kernel name ");
    vrt$$line_text(&l, z->kname);
    vrt$$line_text(&l, ")");
    show_out(act, arg, &l, &st);
    if (lvl >= 1) {
        /*   Algorithm = LIB$K_VM_FIRST_FIT (argument 0), flags = %X00, alignment = 16 */
        vrt$$line_text(&l, "  Algorithm = LIB$K_VM_");
        vrt$$line_text(&l, algn[z->alg]);
        vrt$$line_text(&l, " (argument ");
        show_int(&l, z->alg_arg);
        vrt$$line_text(&l, "), flags = %X");
        vrt$$line_hex(&l, z->flags, 2);
        vrt$$line_text(&l, ", alignment = ");
        vrt$$line_num(&l, z->align, 10);
        show_out(act, arg, &l, &st);
        /*   Extend = 16 pagelets, initial = 16, page limit = 0, protection = RW, no execute */
        vrt$$line_text(&l, "  Extend = ");
        vrt$$line_num(&l, z->extend / PAGELET, 10);
        vrt$$line_text(&l, " pagelets, initial = ");
        vrt$$line_num(&l, z->initial / PAGELET, 10);
        vrt$$line_text(&l, ", page limit = ");
        vrt$$line_num(&l, z->page_limit / PAGELET, 10);
        vrt$$line_text(&l, ", protection = RW, no execute");
        show_out(act, arg, &l, &st);
        /*   Bytes mapped = 8192, in use = 100 in 1 blocks, gets = 1, frees = 0 */
        vrt$$line_text(&l, "  Bytes mapped = ");
        vrt$$line_num(&l, z->mapped, 10);
        vrt$$line_text(&l, ", in use = ");
        vrt$$line_num(&l, z->inuse_bytes, 10);
        vrt$$line_text(&l, " in ");
        vrt$$line_num(&l, z->inuse_blocks, 10);
        vrt$$line_text(&l, " blocks, gets = ");
        vrt$$line_num(&l, z->gets, 10);
        vrt$$line_text(&l, ", frees = ");
        vrt$$line_num(&l, z->frees, 10);
        show_out(act, arg, &l, &st);
        /*   Block header 32 bytes, trailer 16 bytes, damaged blocks detected = 0 */
        vrt$$line_text(&l, "  Block header ");
        vrt$$line_num(&l, z->hdr, 10);
        vrt$$line_text(&l, " bytes, trailer ");
        vrt$$line_num(&l, TRAILER_LEN, 10);
        vrt$$line_text(&l, " bytes, damaged blocks detected = ");
        vrt$$line_num(&l, z->bad_tags, 10);
        if (z->check & CHK_FULL) vrt$$line_text(&l, " (full check on every call)");
        show_out(act, arg, &l, &st);
        /*   Freed blocks waiting = 2 (512 bytes), found damaged when they left = 0 */
        vrt$$line_text(&l, "  Freed blocks waiting = ");
        vrt$$line_num(&l, z->qn, 10);
        vrt$$line_text(&l, " (");
        vrt$$line_num(&l, z->qbytes, 10);
        vrt$$line_text(&l, " bytes), found damaged when they left = ");
        vrt$$line_num(&l, z->qlost, 10);
        show_out(act, arg, &l, &st);
        /* the walk trusts a block size only after magic and bounds, so a
         * damaged zone is reported, never walked out of its area */
        for (a = z->areas; a && VRT$OK(st); a = a->next) {
            char *b;
            for (b = a->first; b < a->end && VRT$OK(st); b += BSIZE(b)) {
                int k;
                if (((blkhdr *) b)->magic != BLK_MAGIC || BSIZE(b) < z->minblk ||
                    b + BSIZE(b) > a->end) {
                    vrt$$line_text(&l, "  DAMAGED structure at ");
                    vrt$$line_num(&l, (uint64_t) (uintptr_t) b, 16);
                    vrt$$line_text(&l, ": walk of this area stopped");
                    show_out(act, arg, &l, &st);
                    break;
                }
                if (!(HEAD(b) & F_CINUSE) || (HEAD(b) & F_LOOKASIDE)) continue;
                if ((k = tags_bad(z, b)) != 0) {
                    vrt$$line_text(&l, "  DAMAGED block ");
                    vrt$$line_num(&l, (uint64_t) (uintptr_t) (b + z->hdr), 16);
                    vrt$$line_text(&l, k == 2 ? ": trailer overwritten" : ": header overwritten");
                    show_out(act, arg, &l, &st);
                }
            }
        }
    }
    if (lvl >= 2)
        for (a = z->areas; a && VRT$OK(st); a = a->next) {
            vrt$$line_text(&l, "  Area ");
            vrt$$line_num(&l, (uint64_t) (uintptr_t) a->map, 16);
            vrt$$line_text(&l, ", ");
            vrt$$line_num(&l, a->len, 10);
            vrt$$line_text(&l, a->user_pages ? " bytes (user get_page)" : " bytes + guard page");
            show_out(act, arg, &l, &st);
        }
    if (lvl >= 3) {
        /* bounded like the verifier: at most one entry per possible block */
        uint64_t max = z->mapped / z->minblk + 1, n = 0;
        fblk *f;
        /* an entry is listed, and its link followed, only after it passed
         * the examination the allocator makes (fnode_ok); the list ends at
         * the first entry that does not */
        for (f = z->free_head; f && fnode_ok(z, f) && n++ < max && VRT$OK(st); f = f->next) {
            vrt$$line_text(&l, "  Free block ");
            vrt$$line_num(&l, (uint64_t) (uintptr_t) f, 16);
            vrt$$line_text(&l, ", ");
            vrt$$line_num(&l, f->head & ~F_MASK, 10);
            vrt$$line_text(&l, " bytes");
            show_out(act, arg, &l, &st);
        }
        for (i = 0; i < MAX_LISTS && VRT$OK(st); i++)
            if (z->la[i].count) {
                vrt$$line_text(&l, "  Lookaside list ");
                show_int(&l, i);
                vrt$$line_text(&l, ": block size ");
                vrt$$line_num(&l, z->la[i].bsize, 10);
                vrt$$line_text(&l, ", ");
                vrt$$line_num(&l, z->la[i].count, 10);
                vrt$$line_text(&l, " blocks");
                show_out(act, arg, &l, &st);
            }
    }
    vrt$$mutex_unlock(&z->mtx);
    return VRT$OK(st) ? SS$_NORMAL : st;
}

/*
* Function: vrt$zone_stats
*
* Description: The usage of zone zone_id - bytes mapped from the system, bytes
*              and blocks in use - into the arguments given. SS$_NORMAL, or the
*              status for an unknown zone.
*
* Parameters:
*
*       Parameter      Datatype        const/volatile  Input/Output/Both
*       zone_id        unsigned int *  const           IN
*       bytes_mapped   uint64_t *      -               OUT
*       bytes_in_use   uint64_t *      -               OUT
*       blocks_in_use  uint64_t *      -               OUT
*
* Side effects: Through zone_get: changes g_default_once and g_reg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int vrt$zone_stats(const unsigned int *zone_id, uint64_t *bytes_mapped,
                            uint64_t *bytes_in_use, uint64_t *blocks_in_use)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    if (!z) return st;
    vrt$$mutex_lock(&z->mtx);
    if (bytes_mapped) *bytes_mapped = z->mapped;
    if (bytes_in_use) *bytes_in_use = z->inuse_bytes;
    if (blocks_in_use) *blocks_in_use = z->inuse_blocks;
    vrt$$mutex_unlock(&z->mtx);
    return SS$_NORMAL;
}

#ifdef _WIN32
/*
* Function: vrt$zone_check_nx
*
* Description: Asks the memory manager, not our own bookkeeping. Every area,
*              and the zone's control block, must be committed with exactly
*              PAGE_READWRITE (no execute, no other modifier) as one region of
*              its own reservation that ends where the guard begins, and the
*              page behind it must be reserved but not committed, as part of
*              that same reservation. The last condition is stricter than
*              "inaccessible": a free page behind the area would be
*              inaccessible now, but anything could be mapped there later, so
*              it would not be a guard. Areas from a user get_page routine have
*              no guard of ours and are only checked for "committed, no
*              execute". Evidence for tests and audits that the NX promise
*              holds, as the /proc/self/maps check is on Linux.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*
* Side effects: Through zone_get: changes g_default_once and g_reg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       The control block and the guard's exact start checked too
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int vrt$zone_check_nx(const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    area *a;
    int areas = 0, ok = 0;
    const DWORD exec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;

    if (!z) return st;
    vrt$$mutex_lock(&z->mtx);
    /* the control block: read/write, its own reservation, and the guard
     * behind it (areas++ counts it as one more mapping to pass) */
    {
        MEMORY_BASIC_INFORMATION mi, gi;
        areas++;
        if (VirtualQuery(z, &mi, sizeof mi) == sizeof mi && mi.State == MEM_COMMIT &&
            mi.Protect == PAGE_READWRITE && mi.AllocationBase == (PVOID) z && mi.RegionSize == z->ctl_len &&
            VirtualQuery((char *) z + z->ctl_len, &gi, sizeof gi) == sizeof gi &&
            gi.State == MEM_RESERVE && gi.AllocationBase == (PVOID) z)
            ok++;
    }
    for (a = z->areas; a; a = a->next) {
        MEMORY_BASIC_INFORMATION mi, gi;
        areas++;
        if (VirtualQuery(a->map, &mi, sizeof mi) != sizeof mi) continue;
        if (mi.State != MEM_COMMIT || (mi.Protect & exec)) continue;
        if (a->user_pages) { ok++; continue; }
        /* the committed part ends exactly at the guard: RegionSize is the
         * run of pages with the same state and protection from a->map on */
        if (mi.Protect != PAGE_READWRITE || mi.AllocationBase != (PVOID) a->map ||
            mi.RegionSize != a->len)
            continue;
        if (VirtualQuery(a->map + a->len, &gi, sizeof gi) != sizeof gi) continue;
        if (gi.State == MEM_RESERVE && gi.AllocationBase == (PVOID) a->map) ok++;
    }
    vrt$$mutex_unlock(&z->mtx);
    return (areas == ok) ? SS$_NORMAL : SS$_ABORT;
}
#elif defined(VRT$APPLE)
/*
* Function: region_of
*
* Description: The kernel's answer for the address addr: where the mapping that
*              holds it begins and ends (lo, hi) and what it allows (prot). 1
*              if there is one, 0 if addr is not mapped - vm_region_64 then
*              answers with the next mapping above it, which is told apart by
*              where it begins - or the kernel does not answer.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       addr       vm_address_t    -               IN
*       lo         vm_address_t *  -               OUT
*       hi         vm_address_t *  -               OUT
*       prot       vm_prot_t *     -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       libvmsrt 1.0.0: new, the counterpart of maps_line on Linux
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int region_of(vm_address_t addr, vm_address_t *lo, vm_address_t *hi, vm_prot_t *prot)
{
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t n = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;     /* a leftover of the interface: always none */
    vm_address_t at = addr;
    vm_size_t size = 0;
    int found = vm_region_64(mach_task_self(), &at, &size, VM_REGION_BASIC_INFO_64,
                             (vm_region_info_t) &info, &n, &object) == KERN_SUCCESS && at <= addr;
    *lo = found ? at : 0;
    *hi = found ? at + size : 0;
    *prot = found ? info.protection : VM_PROT_NONE;
    return found;
}

/*
* Function: guarded_rw
*
* Description: Whether the kernel has [base, base+len) as we mapped it:
*              read/write, no execute, all of it; and, with guard set, ending
*              exactly at base+len, with at least one page behind it that
*              allows no access at all. The kernel is asked, not our
*              bookkeeping: an mprotect, munmap or MAP_FIXED of someone else's
*              would show here.
*
*              The range may be more than one mapping: the kernel splits and
*              joins neighbours of equal protection as it likes, so every
*              mapping up to the end is looked at.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       base       char *    const           IN
*       len        size_t    -               IN
*       guard      int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       libvmsrt 1.0.0: new, for macOS and iOS
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int guarded_rw(const char *base, size_t len, int guard)
{
    vm_address_t at = (vm_address_t) base, end = at + len, lo, hi;
    vm_prot_t prot;
    int ok = 1;
    while (ok && at < end) {
        ok = region_of(at, &lo, &hi, &prot) && prot == (VM_PROT_READ | VM_PROT_WRITE);
        at = hi;
    }
    /* at is now where the read/write memory ends: behind end, there would be
     * no guard at all */
    if (ok && guard)
        ok = at == end && region_of(end, &lo, &hi, &prot) && prot == VM_PROT_NONE && hi - end >= pagesize();
    return ok;
}

/*
* Function: vrt$zone_check_nx
*
* Description: The macOS and iOS counterpart of the Linux and Windows routines:
*              asks the kernel (vm_region_64) whether every area and the
*              control block of the zone is mapped read/write without execute
*              permission and is followed by a guard page with no access. Areas
*              from a user get_page routine have no guard of ours and are only
*              checked for "read/write, no execute". The kernel keeps no names
*              for memory, so none is compared.
*
*              SS$_NORMAL if all of them are; SS$_ABORT if one is not.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*
* Side effects: Through zone_get: changes g_default_once and g_reg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       libvmsrt 1.0.0: new, for macOS and iOS
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int vrt$zone_check_nx(const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    area *a;
    int ok;

    if (!z) return st;
    vrt$$mutex_lock(&z->mtx);
    ok = guarded_rw((const char *) z, z->ctl_len, 1);
    for (a = z->areas; a && ok; a = a->next)
        ok = guarded_rw(a->map, a->len, !a->user_pages);
    vrt$$mutex_unlock(&z->mtx);
    return ok ? SS$_NORMAL : SS$_ABORT;
}
#else
/* ---- the kernel's table of this process's mappings ---------------------- */
/*
 * /proc/self/maps, one line a mapping (proc(5)):
 *
 *   7f3a5c000000-7f3a5c021000 rw-p 00000000 00:00 0      [anon:VMS:NAME]
 *
 * It is read with the system calls - open, read, lseek, close - and taken
 * apart here: two hexadecimal addresses with '-' between them, a blank,
 * the permissions. At first this was fopen, fgets and sscanf: a stream of
 * the C library with a buffer from its heap, and its parser, in the one
 * library whose business is to do without them.
 *
 * What is read at a time lies on the caller's stack, in a block of fixed
 * size; a line that is longer than the caller's buffer is cut and read to
 * its end, so the next line starts where it should.
 */
typedef struct {
    int    fd;
    char   buf[4096];       /* what one read brought                  */
    size_t have, pos;       /* how much of it, and how far it is used */
} maps_rd;

/*
* Function: maps_getline
*
* Description: The next line of the table into line (len bytes, at least 1):
*              without its line end, ended by a NUL, cut if it is longer. 1 if
*              there was a line, 0 at the end of the table or when it cannot be
*              read - the caller then finds no mapping, which is a failed check
*              and never a passed one.
*
* Parameters:
*
*       Parameter  Datatype   const/volatile  Input/Output/Both
*       r          maps_rd *  -               IN/OUT
*       line       char *     -               OUT
*       len        size_t     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: new (was fgets on a stream of the C library)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int maps_getline(maps_rd *r, char *line, size_t len)
{
    size_t n = 0;
    int got = 0, end = 0;
    while (!end) {
        if (r->pos < r->have) {
            char c = r->buf[r->pos++];
            got = 1;
            if (c == '\n') end = 1;
            else if (n + 1 < len) line[n++] = c;
        } else {
            ssize_t k = read(r->fd, r->buf, sizeof r->buf);
            if (k > 0) {
                r->have = (size_t) k;
                r->pos = 0;
            } else if (k == 0 || errno != EINTR) {
                /* the end of the table, or the system refuses to show it;
                 * a read it only interrupted is made again */
                end = 1;
            }
        }
    }
    line[n] = '\0';
    return got;
}

/*
* Function: maps_hex
*
* Description: Reads a hexadecimal number at *p into *v and leaves *p behind
*              its last digit. 1 if there was a number that fits: at least one
*              digit, and no more than an unsigned long has.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          char **          const           IN/OUT
*       v          unsigned long *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: new (was %lx of sscanf)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int maps_hex(const char **p, unsigned long *v)
{
    const char *s = *p;
    unsigned long x = 0;
    int digits = 0, d = 0;
    while (d >= 0) {
        char c = *s;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else d = -1;
        if (d >= 0) {
            x = (x << 4) | (unsigned long) d;
            digits++;
            s++;
        }
    }
    *p = s;
    *v = x;
    return digits >= 1 && digits <= 2 * (int) sizeof x;
}

/*
* Function: maps_parse
*
* Description: Takes a line of the table apart: the start and the end of the
*              mapping into *lo and *hi, its permissions ("rw-p", "---p" ...)
*              into perms, which has 8 bytes and is zero behind the characters
*              found. 1 if the line has the form "lo-hi perms"; a line of
*              another form is no mapping.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       line       char *           const           IN
*       lo         unsigned long *  -               OUT
*       hi         unsigned long *  -               OUT
*       perms      char *           -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: new (was sscanf, which left perms unset behind a short word)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int maps_parse(const char *line, unsigned long *lo, unsigned long *hi, char *perms)
{
    const char *p = line;
    size_t k = 0;
    int ok = maps_hex(&p, lo) && *p == '-';
    if (ok) {
        p++;
        ok = maps_hex(&p, hi) && *p == ' ';
    }
    /* all eight bytes: the caller looks at the first four whatever was found */
    vrt$$fill(perms, 0, 8);
    if (ok) {
        while (*p == ' ') p++;
        while (k < 7 && p[k] != '\0' && p[k] != ' ') {
            perms[k] = p[k];
            k++;
        }
        ok = k > 0;
    }
    return ok;
}

/*
* Function: maps_line
*
* Description: The line of /proc/self/maps whose range holds addr: its start
*              and end, its permissions ("rw-p", "---p" ...) and the whole line
*              (for the name at its end). 1 if there is one, 0 if addr is not
*              mapped. The table is read from its first line for every address:
*              it is the kernel's answer at this moment, not a copy kept here.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       fd         int              -               IN
*       addr       unsigned long    -               IN
*       lo         unsigned long *  -               OUT
*       hi         unsigned long *  -               IN/OUT
*       perms      char *           -               IN/OUT
*       line       char *           -               OUT
*       len        size_t           -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the guard checked on Linux too)
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: the table read with lseek and read, taken apart by maps_parse
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int maps_line(int fd, unsigned long addr, unsigned long *lo, unsigned long *hi,
                     char *perms, char *line, size_t len)
{
    maps_rd r;
    int found = 0;
    r.fd = fd;
    r.have = 0;
    r.pos = 0;
    if (lseek(fd, 0, SEEK_SET) == 0) {
        while (!found && maps_getline(&r, line, len))
            found = maps_parse(line, lo, hi, perms) && addr >= *lo && addr < *hi;
    }
    return found;
}

/*
* Function: guarded_rw
*
* Description: Whether the kernel has [base, base+len) as we mapped it: one
*              private read/write mapping, no execute, that ends exactly at
*              base+len, carrying name where name is given; and, with guard
*              set, behind it at least one page that allows no access at all
*              ("---p"). The guard is looked at in the kernel's table, not in
*              our bookkeeping: an mprotect, munmap or MAP_FIXED of someone
*              else's over it would show here.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       fd         int       -               IN
*       base       char *    const           IN
*       len        size_t    -               IN
*       name       char *    const           IN
*       guard      int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-08  Bruli       Claude       New (the guard checked on Linux too)
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: the table by its file descriptor, not by a stream
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static int guarded_rw(int fd, const char *base, size_t len, const char *name, int guard)
{
    char line[512], perms[8];
    unsigned long lo, hi, end = (unsigned long) base + len;
    if (!maps_line(fd, (unsigned long) base, &lo, &hi, perms, line, sizeof line)) return 0;
    if (perms[0] != 'r' || perms[1] != 'w' || perms[2] != '-' || perms[3] != 'p') return 0;
    if (name && !vrt$$contains(line, name)) return 0;
    if (!guard) return 1;
    /* the usable part ends where the guard begins - a read/write mapping
     * that went on past base+len would mean there is no guard at all */
    if (hi != end) return 0;
    if (!maps_line(fd, end, &lo, &hi, perms, line, sizeof line)) return 0;
    return perms[0] == '-' && perms[1] == '-' && perms[2] == '-' && hi - end >= pagesize();
}

/*
* Function: vrt$zone_check_nx
*
* Description: Asks the kernel, not our own bookkeeping, whether every mapping
*              of the zone is as it was made: each area and the control block
*              mapped rw- (no x), the areas carrying the zone name, and behind
*              each of them a guard page with no access (---) - the counterpart
*              of the VirtualQuery check on Windows. Areas from a user get_page
*              routine have no guard of ours and are only checked for
*              "read/write, no execute". Evidence for tests and audits that the
*              NX and the guard promises hold.
*
*              SS$_NORMAL if all of them are; SS$_ABORT if one is not;
*              SS$_NOPRIV if the kernel's table cannot be opened.
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       zone_id    unsigned int *  const           IN
*
* Side effects: Opens or creates files (open).
*               Through zone_get: changes g_default_once and g_reg.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-08  Bruli       Claude       The guard pages and the control block checked too
*   2026-12-28  Bruli       Claude       VMSRT 0.5.1: the table opened and closed with the system calls (was fopen)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int vrt$zone_check_nx(const unsigned int *zone_id)
{
    unsigned int st = SS$_NORMAL;
    zone *z = zone_get(zone_id, &st);
    area *a;
    int fd, areas = 0, ok = 0;

    if (!z) return st;
    /* closed on exec: no program this process starts inherits the table */
    fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return SS$_NOPRIV;
    vrt$$mutex_lock(&z->mtx);
    /* the control block counts as one more mapping that must pass */
    areas++;
    if (guarded_rw(fd, (const char *) z, z->ctl_len, NULL, 1)) ok++;
    for (a = z->areas; a; a = a->next) {
        areas++;
        if (guarded_rw(fd, a->map, a->len, a->named ? z->kname : NULL, !a->user_pages)) ok++;
    }
    vrt$$mutex_unlock(&z->mtx);
    close(fd);
    return (areas == ok) ? SS$_NORMAL : SS$_ABORT;
}
#endif

/* ================================================================== */
/* internal helpers for the runtime                                   */
/* ================================================================== */
static vrt$$mutex g_named = VRT$MUTEX_INITIALIZER;

/*
* Function: vrt$$named_zone
*
* Description: Find-or-create by name for the runtime's own zones
*              (STR$STRING_ZONE, VRT$AST_ZONE, VRT$LOCK_ZONE). g_named
*              serializes the whole find-or-create, so two threads never create
*              two zones with the same name; lib$create_vm_zone() takes g_reg
*              itself after we released it (lock order g_named -> g_reg).
*
* Parameters:
*
*       Parameter        Datatype      const/volatile  Input/Output/Both
*       name             char *        const           IN
*       algorithm        int           -               IN
*       argument         int           -               IN
*       extend_pagelets  unsigned int  -               IN
*
* Side effects: Changes g_named and g_reg.
*               Through lib$create_vm_zone: changes g_default_once,
*               g_fatal_entered, g_strzone_once and g_zones; writes files,
*               pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int vrt$$named_zone(const char *name, int algorithm, int argument,
                             unsigned int extend_pagelets)
{
    unsigned int i, id = 0;
    vrt$$mutex_lock(&g_named);
    vrt$$mutex_lock(&g_reg);
    for (i = 1; i <= MAX_ZONES; i++)
        if (g_zones[i] && vrt$$streq(g_zones[i]->name, name)) {
            id = i;
            break;
        }
    vrt$$mutex_unlock(&g_reg);
    if (!id) {
        struct dsc$descriptor d;
        d.dsc$w_length = (unsigned short) vrt$$strlen(name);
        d.dsc$b_dtype = DSC$K_DTYPE_T;
        d.dsc$b_class = DSC$K_CLASS_S;
        d.dsc$a_pointer = (char *) name;
        if (!VRT$OK(lib$create_vm_zone(&id, &algorithm,
                                       argument ? &argument : NULL, NULL,
                                       &extend_pagelets, NULL, NULL, NULL,
                                       NULL, NULL, &d, NULL, NULL)))
            id = 0;
    }
    vrt$$mutex_unlock(&g_named);
    return id;
}

/* status of the last internal allocation of this thread: lets callers tell
 * "out of memory" from "damage found next to the new block"            */
static VRT$TLS unsigned int t_zstatus = SS$_NORMAL;

/*
* Function: vrt$$zstatus
*
* Description: The status of the calling thread's last vrt$$zalloc: why it
*              returned NULL.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
unsigned int vrt$$zstatus(void)
{
    return t_zstatus;
}

/*
* Function: vrt$$zalloc
*
* Description: calloc-like helper for the runtime: zeroed memory, and a size of
*              0 becomes 1 because LIB$GET_VM refuses 0. The status stays in
*              t_zstatus, so callers that only see NULL can still report damage
*              as damage (vrt$$zstatus()).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       zone_id    unsigned int  -               IN
*       n          size_t        -               IN
*
* Side effects: Changes t_zstatus.
*               Through lib$get_vm_64: changes g_default_once, g_fatal_entered
*               and g_reg; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*
* Copyright: (C) Bruli, 2026-2027
*
*/
void *vrt$$zalloc(unsigned int zone_id, size_t n)
{
    void *p = NULL;
    uint64_t nb = n ? n : 1;
    t_zstatus = lib$get_vm_64(&nb, &p, &zone_id);
    if (!VRT$OK(t_zstatus)) return NULL;
    vrt$$fill(p, 0, (size_t) nb);
    return p;
}

/*
* Function: vrt$$zfree
*
* Description: Gives the block p of n bytes (0 counts as 1, as vrt$$zalloc
*              allocated it) back to zone zone_id; nothing for NULL. A block
*              the zone does not take back - whatever LIB$FREE_VM_64 answers
*              that is no success - is a program error and ends the process.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       zone_id    unsigned int  -               IN
*       p          void *        -               IN/OUT
*       n          size_t        -               IN
*
* Side effects: Can give the memory of p back (it is empty then).
*               Through lib$free_vm_64, vrt$$fatal: changes g_default_once,
*               g_fatal_entered and g_reg; writes files, pipes or devices; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-30  Bruli       Claude       The status of LIB$FREE_VM_64 is no longer dropped: a failed free ends the process
*
* Copyright: (C) Bruli, 2026-2027
*
*/
void vrt$$zfree(unsigned int zone_id, void *p, size_t n)
{
    uint64_t nb = n ? n : 1;
    if (p) {
        /* The status was dropped once: a block that was not given back -
         * another size than it was allocated with, a block given back
         * before, damage at it or next to it - stayed allocated, and
         * nobody heard of it; nor of damage the zone found at another
         * block in the course of the call. Each of these is an error of
         * the program (of VMSRT itself, or of whoever wrote over the
         * zone), so it ends the process where it is found. */
        const unsigned int st = lib$free_vm_64(&nb, &p, &zone_id);
        if (!VRT$OK(st))
            vrt$$fatal("vrt$$zfree", st,
                       "a block VMSRT allocated for itself or for a dynamic string "
                       "could not be given back",
                       NULL, 0);
    }
}

/*
 * OpenVMS linkers are case-insensitive; C code ported from OpenVMS may call
 * either spelling. Both names are the same function (VRT$UPPER is an
 * alias, not a wrapper).
 */
/* ---- upper-case linker symbols ------------------------------------------ */
VRT$UPPER(lib$create_vm_zone, LIB$CREATE_VM_ZONE);
VRT$UPPER(lib$delete_vm_zone, LIB$DELETE_VM_ZONE);
VRT$UPPER(lib$reset_vm_zone,  LIB$RESET_VM_ZONE);
VRT$UPPER(lib$verify_vm_zone, LIB$VERIFY_VM_ZONE);
VRT$UPPER(lib$find_vm_zone,   LIB$FIND_VM_ZONE);
VRT$UPPER(lib$show_vm_zone,   LIB$SHOW_VM_ZONE);
VRT$UPPER(lib$get_vm,         LIB$GET_VM);
VRT$UPPER(lib$free_vm,        LIB$FREE_VM);
VRT$UPPER(lib$get_vm_64,      LIB$GET_VM_64);
VRT$UPPER(lib$free_vm_64,     LIB$FREE_VM_64);
VRT$UPPER(lib$get_vm_page,    LIB$GET_VM_PAGE);
VRT$UPPER(lib$free_vm_page,   LIB$FREE_VM_PAGE);
VRT$UPPER(vrt$zone_check_nx,  VRT$ZONE_CHECK_NX);
VRT$UPPER(vrt$zone_stats,     VRT$ZONE_STATS);
VRT$UPPER(vrt$vm_check,       VRT$VM_CHECK);
