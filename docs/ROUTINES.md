# VMSRT - the routines

How each part of the library behaves, and where it differs from OpenVMS.
Building, installing and using the library is in `README.md`.

Copyright (C) Bruli, 2026-2027. GNU Lesser General Public License, version
2.1 or (at your option) any later version.

## Naming

All public names follow `FAC$NAME`: a three-letter facility plus `$` is
reserved (`SYS$`, `LIB$`, `STR$`, `DSC$`, `LCK$`, `SS$_`, `PSL$`, `PRV$` …).
Extensions without an OpenVMS counterpart are called `VRT$`, internal
routines `VRT$$`.

Every routine exists twice as a real linker symbol: in lower case
(`sys$enq`, as usual in VMS C) and in upper case (`SYS$ENQ`) as an alias, so
the BASIC compiler can call either form. C code also gets upper-case macros.
The core has 57 public routines, that is 114 such symbols (`exports/core.txt`).

## LIB$MOVC3, LIB$MOVC5 and LIB$MOVC5_64

```c
unsigned int lib$movc3(const unsigned short *length, const void *source, void *destination);
unsigned int lib$movc5(const unsigned short *source_length, const void *source,
                       const char *fill, const unsigned short *destination_length,
                       void *destination);
unsigned int lib$movc5_64(const struct dsc64$descriptor *source, const char *fill,
                          const struct dsc64$descriptor *destination);
```

The RTL forms of the VAX instructions: all arguments by reference, lengths
are unsigned words (0 to 65535). `LIB$MOVC5` copies
min(source length, destination length) bytes and fills the rest of the
destination with the fill byte; a source length of 0 is a pure fill.
Overlapping source and destination are allowed in both directions: the
result is as if the whole source had been read before the first byte is
written, as the VAX architecture defines it. Missing arguments return
`LIB$_WRONUMARG`; a NULL address with a non-zero length returns
`SS$_ACCVIO` instead of faulting.

`LIB$MOVC5_64` is `LIB$MOVC5` for data a word cannot count. Source and
destination are **64-bit descriptors** (DSC64$, class S, Z or SD), so their
lengths are quadwords and travel with their addresses - no address with a
length beside it, which a caller could take from another buffer. The same
overlap rule, the same fill (a fill byte of 0 zeroes the rest of the
destination), a source of length 0 the same pure fill - in one call for
every length. A descriptor without the 64-bit marks (MBO 1, MBMO -1), or
of another class, is refused (`LIB$_INVSTRDES`): a 32-bit descriptor
passed by mistake is not read as a 64-bit one. OpenVMS has no routine of
that name:
it is an extension, named after the routine it extends in the pattern of
`LIB$GET_VM_64`, and the one exception to the `VRT$` rule above. MOVC5 has
not been a machine instruction since the VAX - later systems run it as a
routine, and so does VMSRT - so the wider length costs nothing. Before
anything is written it also refuses a range that runs past the end of the
address space (`SS$_ACCVIO`; a length from a damaged descriptor would
otherwise wrap around to address 0) and, in a 32-bit build, a destination
longer than the address space (`LIB$_INVARG`).

### How the bytes are moved

One routine does the work for all three: `LIB$MOVC5_64`. `LIB$MOVC3` and
`LIB$MOVC5` make 64-bit descriptors of their addresses and lengths and call
it, as the internal helpers do; it checks the arguments and hands the move
and the fill to one internal routine, `move_fill` (`src/movc.c`). That
routine is C. It decides which way a move runs - the highest byte first
when the destination begins inside the source, the lowest byte first
otherwise - and moves, then fills.

For long blocks it uses the two instructions the x86-64 processor has for
exactly this work: `REP MOVSB` moves a block of bytes, `REP STOSB` stores
one byte into every byte of a block, and the processor runs both many
bytes at a time and sees to alignment itself. They are the only assembler
in the library: one instruction each, written inline (`block_move`,
`block_fill`), with no label and no jump, and with everything the compiler
has to be told about them explained where they stand. Inline rather than a
module for a macro assembler: the compiler then writes each platform's
entry and exit code around them - on Windows it saves `RSI` and `RDI`,
which the instructions change and which belong to the caller there - and
the same two lines serve every platform, GCC, clang and clang-cl.

A loop in C takes what the block instructions are slow at: fewer than 32
bytes (`MOVC_SHORT`), a source and a destination less than a cache line
apart (`MOVC_NEAR`, 64 bytes), and the move that has to begin with the
highest byte. `movc.c` records the measurements behind each limit next to
it.

The arm64 processor - Linux on arm64, and Apple's M and A processors in a
Mac with Apple silicon, an iPad and an iPhone, which are arm64 processors
and get the same code - has no instruction that is a whole loop. There `block_move` and
`block_fill` go in steps of 32 bytes: the loop is C, and a step is two
instructions of inline assembler, again with no label and no jump. A move
loads 32 bytes into two vector registers and stores them (`LDP`, `STP` of
`Q0` and `Q1`); a fill stores a register that holds the fill byte eight
times, four times over (`STP`, twice). Neither asks for an aligned address.
What is left after the last whole step goes a byte at a time, so no byte
outside the block is read or written. A step has read its 32 bytes before
it writes, which makes the lowest byte first right at any distance: on
arm64 `MOVC_NEAR` is no limit, and every block of 32 bytes or more that is
moved lowest byte first goes in steps. The move that begins with the
highest byte is a loop there as well. These limits follow from what a step
is; they are not measured - see below.

The six lines of assembler are explained in `src/movc.c` for a reader who
has never seen machine code: what an instruction and a register are, how a
statement of inline assembler is read ("Reading the assembler in this
file"), and then each instruction with the C it stands for and with what
the compiler is told about it (`block_move`, `block_fill`).

A build without these instructions uses the loops for everything: a
processor that is neither x86-64 nor arm64, a compiler without GNU inline
assembler (`cl.exe`), a build with AddressSanitizer, ThreadSanitizer or
MemorySanitizer (they have to see every access to memory), and
`-DVRT_MOVC_PORTABLE`. `vrt$$movc_asm` tells the tests which of the two
they run, and the tests run the core test both ways.

What the steps of arm64 gain has not been measured: no such processor was
at hand, and the emulator the tests run in says nothing about time. A loop
that goes a byte at a time takes 32 turns for what a step does in one; what
a compiler makes of that loop by itself differs (GCC leaves it a byte at a
time, clang at -O2 moves 16 bytes where it has checked that the result is
the same).

What it does to the time of a call on x86-64, in time-stamp ticks on the one
processor it was measured on (a Xeon with enhanced `REP MOVSB`/`STOSB`,
fast short `REP MOV` and fast short `REP STOSB`); "before" is the loop in C
for every length:

| one call                     | GCC before | GCC now | clang before | clang now |
|------------------------------|-----------:|--------:|-------------:|----------:|
| `LIB$MOVC3`, 8 bytes         |          6 |      14 |            4 |         6 |
| 16 bytes                     |         15 |      23 |            4 |         7 |
| 32 bytes                     |         25 |      15 |            4 |        11 |
| 128 bytes                    |         76 |      15 |            6 |        11 |
| 256 bytes                    |        130 |      29 |           10 |        24 |
| 1024 bytes                   |        436 |      46 |           37 |        41 |
| 4096 bytes                   |       1635 |      74 |          169 |        72 |
| 65535 bytes                  |      29388 |    2900 |         4020 |      2892 |
| `LIB$MOVC5_64`, 1 MiB        |     522450 |   66201 |        72352 |     53816 |
| fill, 16 bytes               |         11 |      14 |            6 |         8 |
| fill, 32 bytes               |         20 |      14 |            6 |        10 |
| fill, 256 bytes              |         87 |      26 |           12 |        22 |
| fill, 4096 bytes             |       1218 |      55 |          162 |        51 |
| fill, 1 MiB                  |     319497 |   38679 |        38111 |     38510 |
| `LIB$MOVC5`, 20 bytes into 80 |         37 |      27 |           15 |        15 |
| lengths 1 to 40, changing    |         35 |      37 |           32 |        35 |
| lengths 1 to 200, changing   |         67 |      30 |           44 |        24 |
| up by 1 byte, 4096 bytes     |       1909 |    1827 |          161 |       166 |
| down by 1 byte, 4096 bytes   |       1634 |    1996 |          157 |       163 |

Three things show. With GCC, whose loops go a byte at a time, a block of
32 bytes or more that lies apart from its source is moved or filled 1.4 to
22 times as fast. clang at -O2 had already turned
the byte loops into moves of 16 bytes (SSE): with a length that is the
same in every call that is hard to beat below a kilobyte, and the block
instruction pays from there on; with lengths that change from call to
call, as those of strings do, the many branches of such code cost more
than the block instruction takes to start. And a short call takes 3 to 8
ticks longer than before: `LIB$MOVC3` and `LIB$MOVC5` now make two
descriptors for `LIB$MOVC5_64`, which checks them. Moves within a cache
line of their source, and those that begin with the highest byte, are
moved by the same loops as before.

**Every copy in VMSRT goes through `LIB$MOVC5` or `LIB$MOVC5_64`.** The library does not call
the C library's memory or string functions (`memcpy`, `memmove`, `memset`,
`memcmp`, `memchr`, `strlen`, `strcmp`, `strcpy`, `strstr`, …), and it
allocates only from its own zones (no `malloc`/`free`). Internally,
`vrt$$move` and `vrt$$fill` describe their memory with 64-bit descriptors
and make one `LIB$MOVC5_64` call each, for every length.
The rule for overlapping ranges lives in one place, `move_fill` in `movc.c`. Comparisons and searches are plain byte loops
there.
`movc.c` is compiled with `-fno-builtin` (and, with GCC,
`-fno-tree-loop-distribute-patterns`). Without it, both GCC and clang
recognise the fill loop and compile it into a call to `memset`. The
test `check_calls` inspects the objects with `nm` and fails on any reference
to those functions.

### What VMSRT takes from the C library

VMSRT takes the operating system's interfaces from it and nothing else:
no routine that formats, parses, searches, copies or allocates.

- **What it says, it puts together itself.** The report of a program error,
  the message about a damaged block under `VRT_VM_CHECK=abort` and the lines
  of `LIB$SHOW_VM_ZONE` are built byte by byte in a line of fixed size
  (`vrt$$line` in `fatal.c`) and handed to the system as they stand: `write`,
  on Windows `WriteFile` to the standard handle. There is no `printf` in
  between - no stream of the C library, whose lock the thread that is being
  reported on may hold, and no buffer of its heap. A process without that
  stream (a Windows service) writes nothing.
- **The environment is read without `getenv`.** `VRT_VM_CHECK` and
  `VRT_ZONE_NAMING` are looked up in the process's own list (Linux:
  `environ`; macOS, iOS: the same list by `_NSGetEnviron`, because a shared
  library cannot refer to `environ` there) or asked of
  `GetEnvironmentVariableA` (Windows). A value of 64 bytes or more is no
  setting of VMSRT's and is treated like none. A number is digits and nothing
  else: no blank and no sign.
- **The check is a list of what is allowed.** `calls-linux.txt`,
  `calls-apple.txt` and `calls-windows.txt` have every name the core takes
  from outside itself, each with its reason; `calls-cluster.txt` (Linux) and
  `calls-cluster-windows.txt` what the cluster's part takes beyond it,
  `toolchain.txt` what the compiler adds. The test `check_calls` fails for
  any other name in any object.

## Named zones

Every zone consists of areas mapped with `mmap` and
`PROT_READ|PROT_WRITE` (Linux, macOS, iOS) or `VirtualAlloc` with
`PAGE_READWRITE` (Windows), never with execute permission: every page carries the NX bit.
A test jumps into zone memory and gets `SIGSEGV`, as it should.

- **Kernel name:** the zone name shows in `/proc/<pid>/maps`, as
  `[anon:VMS:<zone>]` (Linux ≥ 5.17 with `CONFIG_ANON_VMA_NAME`) or, where
  that is not available, as `/memfd:VMS:<zone>` through a private memfd
  mapping. Where the kernel knows `MFD_NOEXEC_SEAL`, the memfd is also sealed
  against execution. The kernel does not allow `$` in the name; it becomes
  `_` there. `VRT_ZONE_NAMING=memfd|none` forces one method. macOS and iOS
  have no names for memory but a number: every zone is under `Memory Tag
  240` in `vmmap`. `LIB$SHOW_VM_ZONE` shows the names everywhere.
- **Guard page:** every mapping VMSRT makes - a zone's areas, its control
  block, the pages of `LIB$GET_VM_PAGE` - is followed by a page that allows
  no access: `PROT_NONE` on Linux, macOS and iOS, reserved and never committed on Windows
  (not `PAGE_GUARD`, which turns into an ordinary page after its first
  exception). No access rather than read-only: a read running past the end
  is the same fault as a write. The first byte past the end faults in the
  MMU - `SIGSEGV`, on macOS and iOS `SIGBUS`, on Windows an access violation -
  and nothing in VMSRT catches it:
  it is a fault in the program, and the process ends as with any other
  (its own fault report if it has one, else a core dump).
  `VRT$ZONE_CHECK_NX` asks the kernel (`/proc/self/maps`; macOS, iOS:
  `vm_region_64`) or the memory manager (`VirtualQuery`) whether each guard is still there, and the core
  test runs a write and a read into a guard in a child process, which must
  end by that fault at exactly the guard's
  first byte. The one exception: a zone with its own `get_page` routine
  gets its memory from that routine, without a guard page and with the
  routine's protection.
- **Algorithms:** `LIB$K_VM_FIRST_FIT` (boundary tags, immediate
  coalescing), `QUICK_FIT`, `FREQ_SIZES` and `FIXED` (lookaside lists on
  top).
- **Flags:** `GET_FILL0/1`, `FREE_FILL0/1`, `NO_EXTEND`, page limit,
  user-supplied `get_page`/`free_page`. `BOUNDARY_TAGS` adds nothing to a
  block - every block of every zone has its tags - and says one thing:
  `LIB$FREE_VM` may be called without a size in this zone. Freed memory is filled in every
  zone, with or without a flag: `FREE_FILL1` chooses 0xFF, everything
  else 0 (see [Freed memory](#freed-memory-the-fill-and-the-quarantine)).
- **Sizes:** in pagelets (512 bytes), as on OpenVMS.
- **No `malloc`:** zone control blocks and all internal structures (AST
  queue, lock table, dynamic strings) also live in named zones of their own
  (`VRT$AST_ZONE`, `VRT$LOCK_ZONE`, `STR$STRING_ZONE`, `DEFAULT_ZONE`).

### Header and trailer of every allocation

```
 Block:   | header 32 bytes | user data (requested bytes) | trailer 16 bytes | rest |
 Header:  block size+flags | zone id | magic | requested size | checksum
 Trailer: two canary words, directly behind the last requested byte
```

With an alignment above 32 bytes the header grows to the alignment.
Checksum and canaries are keyed with the block address and a random secret
per zone (Linux: `getrandom`, non-blocking; Windows: `BCryptGenRandom`;
without entropy, address and time are used. macOS, iOS: `arc4random_buf`,
which cannot fail). A copied or guessed header therefore fails the check.

Header and trailer are checked in every memory routine once the block is
allocated:

- **`LIB$FREE_VM`:** the block itself and its neighbours. A damaged block is
  *not* freed (`LIB$_BADTAGVAL`); a size that does not match is refused with
  `LIB$_BADBLOSIZ`, a block that was already given back with
  `LIB$_MEMALRFRE`. The size is the one the block was allocated with. A
  size of 0 is `LIB$_BADBLOSIZ` too, as on OpenVMS (it was once taken as
  "size not known" and freed the block without the comparison). No size
  at all - `number_of_bytes` a null pointer - is taken only in a zone
  made with `LIB$M_VM_BOUNDARY_TAGS`, where OpenVMS allows it; in every
  other zone, the default zone among them, it is `LIB$_WRONUMARG`.
- **`LIB$GET_VM`:** the neighbours of the block it hands out, before it
  takes the block from its list, and the memory it hands out, which must
  still hold the zone's free fill.
- **`LIB$VERIFY_VM_ZONE`:** every block (`LIB$_BADTAGVAL` or `LIB$_BADZONE`),
  and all memory that is not allocated against the free fill.
  Every entry of the free list and of the lookaside lists is examined
  before anything is read through it, and the length of the lists is
  bounded: a damaged entry gives `LIB$_BADZONE`, not a crash and not an
  endless loop.
- **`LIB$SHOW_VM_ZONE`:** lists damaged blocks, and of the free list the
  entries up to the first that does not pass. Detail 1 has a line for the
  quarantine: `Freed blocks waiting = 2 (512 bytes), found damaged when
  they left = 0`.
- **`VRT$VM_CHECK`:** checks a single block on request.
- **STR$ routines:** check every dynamic string (CLASS_D) before reading,
  changing or freeing it; a damaged one ends the process with a report
  (`LIB$_BADTAGVAL`, see [Program errors](#program-errors)).
- **Environment variable `VRT_VM_CHECK`:** `full` checks the whole zone on
  every `LIB$GET_VM`/`LIB$FREE_VM`; `abort` ends the process at the first
  damage with `%VRT-F-BADTAGVAL` (for development).

An overrun by a single byte is detected (there is a test for it).

### The free list and the lookaside lists

```
 Free block:   | size+flags | zone id | magic | next | previous | ... | keyed sum | size |
 Parked block: | size+flags | zone id | magic | link | keyed sum | free fill |
```

A block that is not allocated has no checksum in its header. Where an
allocated block keeps its requested size and the checksum, a free block
keeps the two links of the free list, and a block parked for reuse the
link of its lookaside list. These words are the first a write past the
end of the block in front reaches, and an allocator that follows them as
they stand does the writer's work: a block taken out of a doubly linked
list stores each of its two links through the other - a pointer of the
writer's choosing at an address of the writer's choosing -, and a size
that is believed hands out a block that reaches into its neighbours.

So every entry of a list is examined before anything of it is used
(`fnode_ok`, `la_ok` and `neighbours_ok` in `vm_zone.c`):

- **Its place.** The address is aligned and lies in an area of the zone
  - asked first, so that nothing is read through a link that points
  elsewhere -, the size ends inside that area, and the two nodes a free
  block names are free blocks that name it in return.
- **Its keyed sum.** A free block ends with a sum of its address and its
  size; a parked block has one of its address, its size and its link
  where an allocated block has its checksum. Both hold the zone's key.
  The place alone can be imitated: a larger size, with the same number
  where the footer of such a block would lie, takes no knowledge of any
  address. The sum cannot be made by someone who can only write. Like
  the checksum it is no cipher - who can read a sum and knows the
  address of its block can work the key out.
- **Before the block is taken.** `LIB$GET_VM` examines the entry, and the
  blocks at its two ends, where they lie. Nothing is taken that would
  have to be put back: put back, a block was merged with the very
  neighbour that had not passed.
- **Before a block is merged.** `LIB$FREE_VM` examines the free blocks
  in front of and behind the block it gives back, and the header that
  ends the area - which the last block's overflow reaches like any
  other.

An entry that does not pass is damage: `LIB$_BADTAGVAL` from
`LIB$GET_VM`, `LIB$FREE_VM` and `VRT$VM_CHECK`, `LIB$_BADZONE` from
`LIB$VERIFY_VM_ZONE`. Nothing is read from or written to where its links
point, and the lists stay as they were.

### Freed memory: the fill and the quarantine

Two things happen to every block that is given back, in every zone, and
neither can be switched off (coding standard 16: safe before fast).

**It is filled.** The whole block behind its header gets the zone's free
fill: 0, or 0xFF in a zone made with `LIB$M_VM_FREE_FILL1`. Nothing of
what it held is handed to the next owner or can be read through an old
pointer, and all memory of a zone that is not allocated holds one known
value. That value is looked at again:

- when the block leaves the quarantine,
- when memory of it is handed out by `LIB$GET_VM`,
- by `LIB$VERIFY_VM_ZONE`, for all free memory of the zone,
- by `LIB$DELETE_VM_ZONE` and `LIB$RESET_VM_ZONE`, for the blocks that
  still wait.

A byte that differs was written through a pointer to memory that had been
given back - a use after free. That is an error of the program, not of
its data, and no status would make the zone right again: what else the
pointer reached, in memory that had a new owner by then, nobody knows. So
the allocator does not answer it. Wherever it comes across it - in
`LIB$GET_VM`, `LIB$FREE_VM`, `LIB$DELETE_VM_ZONE`, `LIB$RESET_VM_ZONE`,
and in the full check of `VRT_VM_CHECK=full` - it writes a report and
**ends the process**, like a write into a guard page (see
[Program errors](#program-errors)):

```
%LIB-F-BADTAGVAL, bad tag value - LIB$FREE_VM: zone "NAME": freed memory was written to at 0x7F66ADEFB0C4, in the freed block at 0x7F66ADEFB060 - a pointer was used after its block was given back
-VRT-I-FRAME, #0 ...
```

The first address is the first byte that changed, the second the address
the block's owner had. The routine named is the one in whose course it
was found, which is not the one that wrote. One routine answers instead:
`LIB$VERIFY_VM_ZONE`, which a program calls to ask about its zone,
returns `LIB$_BADTAGVAL` and goes on - as `VRT$STR_CHECK` does for a
string.

A waiting block whose *header* does not pass when it leaves the
quarantine, or which lies next to damage, is a damaged tag like any
other: it is reported, never goes back to the zone's lists, and the call
returns `LIB$_BADTAGVAL` - `LIB$FREE_VM` after it has given its own block
back, `LIB$DELETE_VM_ZONE` and `LIB$RESET_VM_ZONE` after they have
deleted or reset the zone.

**It waits.** A freed block does not go back to the free list or to a
lookaside list at once. `malloc`, and `LIB$GET_VM` on OpenVMS, hand the
block freed last to the next request of its size; an old pointer then
points into another owner's data, a second free through it frees the
other owner's block, and no check of the block can tell, for its header
is valid. Here the block is marked and noted in the zone's control block
- not in the block, where a write into freed memory would reach the note
- and stays there until 255 further blocks of the zone were freed, or the
blocks that wait are more than 4 MB together. (A single block of more
than 4 MB does not wait; its memory is held against the fill when it is
handed out, like all other.) While it waits:

- a second `LIB$FREE_VM` of it is `LIB$_MEMALRFRE`,
- `STR$` ends the process for a dynamic string whose block it is (a
  copy of a descriptor that was freed), with `%LIB-F-MEMALRFRE, memory
  already free - STR$APPEND: a dynamic string whose block was already
  given back`,
- no request gets it,
- what is written into it is found, and ends the process, as above.

A zone that can get no more memory - `LIB$M_VM_NO_EXTEND`, a page limit,
or none left in the system - lets the waiting blocks go before it answers
`LIB$_INSVIRMEM`: the quarantine holds memory back, it does not take it
away. In such a zone a block can come back sooner than after 255 frees.

What it costs: one pass over the block when it is freed, one when it
leaves the quarantine and one when it is handed out, and up to 4 MB of
memory a zone that is held back. What it does not do: a *read* through an
old pointer is not found (it sees the fill, not the old data, and after
the wait the new owner's); and a write that comes after the block was
handed out again is a write into a live block like any other.

### The list as a whole

The links of a free block are not in its sum: they change whenever a
neighbour comes or goes. What can be done with the links of real free
blocks alone, the form of the list refuses:

- **A ring.** The head is given a previous node, and that node the head as
  its next; a walk for a size none of them has would never end. So the head
  of the list has no node before it.
- **A list cut short.** A next link is set to 0, and the free blocks behind
  it would be lost to the zone without a word. So the zone counts the nodes
  of its list, in its control block, and takes a next link of 0 from the
  last of them only.

Either is `LIB$_BADTAGVAL`, like any other damage.

## Program errors

A descriptor that is not what a routine takes - a class or a data type it
does not read, a length without a pointer, a dynamic string whose block is
damaged, was already given back or is not STR$'s, a varying string longer
than its maximum - and a required argument that is missing are errors of
the **program**, not of the
data it works on. No status would make the result right, and going on would
act on memory nobody can vouch for. So VMSRT does not answer them with a
status: it writes a report and **ends the process** where the error is
found, so that the call stack and a dump show the code to be fixed. (On
OpenVMS these conditions are signalled; with no handler the image ends with
a traceback.)

Where: every STR$ routine, `LIB$MOVC5_64` (a descriptor that is no 64-bit
string descriptor; a missing argument is still `LIB$_WRONUMARG`, as LIB$
returns it on OpenVMS) and the `VRT$ARRAY_*` routines (no descriptor, a
class that is no array class, a number of dimensions outside 1 to 255, a
descriptor `VRT$ARRAY_FREE` did not allocate, a descriptor whose bounds,
multipliers, size and origin do not agree, an NCA descriptor without
bounds). In the zones: memory that was written to after it was given back
(see [Freed memory](#freed-memory-the-fill-and-the-quarantine)), and a
block VMSRT allocated for itself or for a dynamic string that its zone
does not take back - another size than it was allocated with, a second
free, damage at it or next to it; the status of such a free was dropped
once. An address `LIB$MOVC3` or
`LIB$MOVC5` is given is an argument and still answered with a status, and
so is everything about the data.

The report (`vrt$$fatal`, `fatal.c` - a source of its own, which needs no
other source of VMSRT, so that a program that links only `movc.c` for
`LIB$MOVC5_64` has it too):

```
%STR-F-ILLSTRCLA, illegal string class - STR$COPY_DX: the class is no string class
-VRT-I-FIELDS, length 3, dtype 14, class 99, pointer 0x56498A06DE40
-VRT-I-FRAME, #0 0x5628942C7BE7 libvmsrt.so+0x58BE7 (str$copy_dx+0x47)
...
```

The first line is in the form of an OpenVMS message: condition, text,
routine, what is wrong. Then the descriptor's fields and the call stack
(Linux, macOS, iOS: module, offset and the symbol where there is one;
Windows says the stack is in the crash dump). It goes to the standard error stream, and the
process ends with `abort` (a core dump or a crash report where enabled) or
`RaiseFailFastException` (Windows: Windows Error Reporting, a crash dump
where one is configured). A program with a report of its own - a service
that writes a log - sets it with `VRT$SET_FATAL_HANDLER`; the handler gets
the first line, the descriptor and its form, and must not return (if it
does, VMSRT ends the process all the same).

`VRT$STR_CHECK` answers whether STR$ can read a string, as a status and
without ending the process - for a program that checks its descriptors
itself and reports a bad one in its own way.

## Descriptors

Field names, class and type codes follow the OpenVMS Calling Standard. On
64-bit systems, `dsc$a_pointer` and `dsc$a_a0` are native 64-bit pointers. The
compiler pads 4 bytes after `dsc$b_class`, so `$DESCRIPTOR` and positional
initialisation `{len, dtype, class, ptr}` work as usual.

**Arrays** (`DSC$DESCRIPTOR_A_TYPE(n)`, `DSC$K_A_SIZE(n)`):

- **CLASS_A** with multipliers, row or column major (`dsc$v_fl_column`).
- **CLASS_NCA** with byte strides.
- **`VRT$ARRAY_SECTION`:** makes an NCA view of an A or NCA array with any
  step (negative too). The view keeps the source's subscripts; column 3 of
  a row-major array, for example, is an NCA with stride 20.
- **`VRT$ARRAY_COPY`:** copies element by element in subscript order between
  any shapes with the same number of elements. The result is that of an
  array assignment: when source and destination overlap (for example
  `A(2:10) = A(1:9)`), the source goes through a temporary block of the
  default zone.
- **`VRT$ARRAY_ALLOC`:** allocates descriptor and data together in a zone.
- **A descriptor must agree with itself.** It says the same thing in
  several places: the bounds give the elements of each dimension, which
  for class A is the multiplier; their product times the element length
  is `dsc$l_arsize`; and `dsc$a_a0` is `dsc$a_pointer` less the offset
  of the element with the lowest subscripts. The routines compute
  addresses from bounds, multipliers and A0, so a descriptor in which
  one of them was overwritten - an upper bound raised, a multiplier or A0
  changed - would lead them outside the array. Every `VRT$ARRAY_*`
  routine that reads a descriptor with bounds holds these parts against
  each other first; one that does not agree is a program error and ends
  the process (see [Program errors](#program-errors)). An NCA descriptor
  without bounds is one too: VMSRT makes none, and one made elsewhere is
  not supported. A class A descriptor without bounds has nothing to be
  held against; for it `VRT$ARRAY_ELEM` holds the element's address
  against `dsc$a_pointer` and `dsc$l_arsize` and answers `SS$_BADPARAM`
  for an element outside.
- **Dimensions:** 1 to 255, as on OpenVMS. `DSC$B_DIMCT` is a byte, and
  neither the calling standard ("number of dimensions, n") nor OpenVMS's
  `<descrip.h>` names a smaller limit; a language may - BASIC allows an
  array 32. `VRT$K_MAX_DIMCT` (`vrt$routines.h`) is VMSRT's own name for
  the 255, for the arrays its routines size by it. A descriptor of no dimensions is a
  program error, and `VRT$ARRAY_INIT` answers `SS$_BADPARAM` for
  0 and for more than 255.

## STR$

Supports S, Z, SD, D and VS (destination) and A, one-dimensional with
elements of one byte (source); the data type is text (`DSC$K_DTYPE_T`, for
a varying string also `DSC$K_DTYPE_VT`). Dynamic strings live in
`STR$STRING_ZONE`. `STR$UPCASE` and
`STR$CASE_BLIND_COMPARE` follow the DEC Multinational Character Set, as the
manual specifies for `STR$UPCASE`; umlauts and accented letters sit where
they are in ISO Latin-1. Unlike Latin-1, 0xF7 (MCS: œ) becomes 0xD7, and
0xF0/0xFE (reserved in MCS) stay unchanged.

If VMSRT finds a damaged neighbouring block while it allocates a string,
STR$ reports that finding (for example `LIB$_BADTAGVAL`) and not
`STR$_INSVIRMEM`, so a lack of memory and damage stay distinguishable.

What the routines do follows the *OpenVMS RTL String Manipulation (STR$)
Manual*: what they copy, what they answer for strings of no length, and the
alternate success they return when a position lies outside the string
(`STR$_ILLSTRPOS`), when a range is none or a length too long
(`STR$_ILLSTRSPE`) and when a length is negative (`STR$_NEGSTRLEN`). The
tests say which statements of the manual they check ("manual:"); the
examples the manual prints are among them.

**A descriptor that is no string STR$ reads or writes ends the process**,
in every routine, and so does a required argument that is missing: they are
errors of the program, not of its data (see [Program errors](#program-errors)).
That is: a class that is no string class (`STR$_ILLSTRCLA`), a data type
that is not text (`LIB$_INVSTRDES`), a length without a pointer or a string
past the end of the address space (`SS$_ACCVIO`), a dynamic string whose
block is damaged, was already given back or is not STR$'s, or whose length
is not its block's (`LIB$_BADTAGVAL`, `LIB$_MEMALRFRE`, `LIB$_BADBLOADR`,
`LIB$_BADBLOSIZ`), a varying string
whose current length is above its maximum when it is read (`LIB$_INVSTRDES`
- the manual: it must not exceed it), an array that is not one-dimensional
with one-byte elements (`LIB$_INVSTRDES`), no descriptor (`SS$_ACCVIO`), a
missing required argument (`STR$_WRONUMARG`). On OpenVMS these conditions
are signalled. The class NCA, and an array as a destination, are string
classes of OpenVMS that VMSRT does not have yet; they end the process as
well, with a report that says so (`SS$_UNSUPPORTED`). `VRT$STR_CHECK` gives
the same answer as a status, without ending the process.

Differences from OpenVMS:
- **The errors of the data are returned, not signalled, because VMSRT has
  no condition handling yet.** OpenVMS also signals no memory
  (`STR$_INSVIRMEM`) and a string that is too long (`STR$_STRTOOLON`); here
  they are returned. Successes and warnings are returned as on OpenVMS.
  Test a status by its low bit (`$VMS_STATUS_SUCCESS`), not by its value.
- `STR$ANALYZE_SDESC` and `STR$ANALYZE_SDESC_64` return a condition value
  (always `SS$_NORMAL`: a descriptor they do not read ends the process). On
  OpenVMS their function value is the length. `STR$ANALYZE_SDESC_64` reads
  64-bit descriptors only.
- A dynamic string is checked before it is read (see above); OpenVMS reads
  it as it is.
- No NCA arrays, no arrays as destinations (see above). `STR$APPEND` and
  `STR$PREFIX` write to every class that can be written; on OpenVMS the
  destination must be dynamic or varying.
- `STR$CONCAT` expects a list terminated by `NULL`, because C has no argument
  count, and has no limit of 254 strings.
- Not there: the arithmetic on decimal strings (`STR$ADD`, `STR$MUL`,
  `STR$DIVIDE`, `STR$RECIP`, `STR$ROUND`), `STR$COMPARE_MULTI`,
  `STR$FIND_FIRST_SUBSTRING`, the other `_64` routines and the JSB entry
  points.

What the manual leaves open. VMSRT decides these as follows; they are the
places to hold against an OpenVMS system:
- An end position that is less than the start position: `STR$POS_EXTR` and
  `STR$LEFT` copy the null string. The manual has the status for it
  (`STR$_ILLSTRSPE`) and says that default values were used, not which.
- Two alternate successes apply at once: `STR$_NEGSTRLEN` comes before
  `STR$_ILLSTRSPE`, and that before `STR$_ILLSTRPOS`.
- A start position behind the string (the null string is copied) has no
  status of its own. `STR$POS_EXTR` returns `STR$_ILLSTRPOS` for the end
  position that is then behind the string as well, `STR$LEN_EXTR`
  `STR$_ILLSTRSPE` for a length above 0, `STR$RIGHT` `SS$_NORMAL`.
- `STR$LEFT` is done as `STR$POS_EXTR` with the start position 1: an end
  position below 1 returns `STR$_ILLSTRSPE`. The manual explains that status
  for `STR$LEFT` in other words than for `STR$POS_EXTR`.
- `STR$REPLACE` returns `STR$_ILLSTRSPE` for an end position that is less
  than the start position, and for nothing else; the manual names a second
  reason, a substring too long for the string, without a case for it. With
  a start position behind the string, the replacement follows the whole
  string.
- `STR$FIND_FIRST_NOT_IN_SET` with a string and a set of no characters
  answers 0.
- `STR$POSITION` takes a start position below 1 as 1; with one behind the
  string, a substring that has characters is not found (0).

## The cluster's part

What follows is in the library only when it is built with it
(`VMSRT_CLUSTER`, README "The cluster's part"): ASTs, event flags, the lock
manager and the access modes on Linux, the farm on Linux and Windows.

## ASTs and event flags

**ASTs** follow the OpenVMS rules for the four access modes (kernel 0,
executive 1, supervisor 2, user 3). An AST of mode m is delivered only if
- ASTs of mode m are enabled (`SYS$SETAST` in mode m),
- no other AST of mode m is running (one after the other per mode, FIFO),
- no AST of a more privileged mode is running, and
- no thread is working in a more privileged mode (`SYS$CMKRNL`/`SYS$CMEXEC`).

So a user-mode AST waits while the mainline is in executive or kernel mode;
an executive-mode AST is delivered in executive mode too, and a kernel-mode
AST runs even while a user-mode AST is active. There is one delivery thread
per mode; the AST routine runs in the mode of its AST (`VRT$GET_MODE`).

- `SYS$SETAST` acts on the caller's mode (as on OpenVMS) and returns
  `SS$_WASSET`/`SS$_WASCLR`. `SYS$SETAST(0)` waits until a running AST of
  that mode has finished.
- **AST control blocks and ASTLM:** every AST takes an ACB, which counts
  against the AST limit (default 1024; `VRT_ASTLM` or `VRT$SET_ASTLM`; 0 = no
  limit). `SYS$DCLAST` returns `SS$_EXQUOTA` when the limit is reached and
  `SS$_INSFMEM` without memory – no AST is lost silently. A delivered AST no
  longer counts. `SYS$ENQ` allocates the ACBs for the completion and
  blocking AST when it is called and reports `SS$_EXQUOTA` there; the later
  delivery cannot fail any more. An invalid value in `VRT_ASTLM` is ignored
  (it does not become 0 = no limit); 0 as "no limit" is a VMSRT extension.
  A value is one to 23 decimal digits and nothing else - no blank, no
  sign.
- An AST that is queued while its own routine runs (a new blocking AST
  during the blocking-AST routine) is delivered once more afterwards; queued
  twice before delivery, it stays one AST.

**Event flags:** local clusters 0 and 1 (flags 0–63); `EFN$C_ENF` (128)
means "no flag".

Difference: the interrupted code is not stopped; it keeps running in
parallel with the AST. Critical sections are protected as on OpenVMS, with
`SYS$SETAST(0)`.

## $ENQ / $ENQW / $DEQ on the Linux DLM

Every VMS lock becomes a DLM lock, requested with the 11-argument call
`dlm_ls_lock()`. The lock modes NL to EX are identical in both lock managers.

| OpenVMS | Linux DLM |
|---|---|
| `LCK$M_VALBLK`, `CONVERT`, `NOQUEUE`, `QUECVT`, `NODLCKWT`, `NODLCKBLK`, `EXPEDITE` | the corresponding `DLM_LKF_*` |
| `LCK$M_SYNCSTS` | `SS$_SYNCH` when the grant arrives within `VRT_SYNCSTS_USEC` (default 2000 µs); then no AST and no event flag |
| `LCK$M_SYSTEM` | a name space of its own; requires SYSLCK |
| `parid` | name qualified with a hash of the parent's name; the parent must be granted |
| `rsdm_id` | a name space of its own per resource domain |
| `LCK$M_XVALBLK` | `SS$_UNSUPPORTED` (the DLM's user-space LVB has only 32 bytes) |
| `$DEQ` `DEQALL`, `CANCEL`, `INVVALBLK`, value block | `DEQALL` (children first), `DLM_LKF_CANCEL`, `DLM_LKF_IVVALBLK`, `DLM_LKF_VALBLK` |

More OpenVMS semantics:

- **Name space:** resource names are separated per Linux gid, like the UIC
  group, and also by the resource's access mode: a user-mode and an
  executive-mode resource of the same name are different resources.
- **Two access modes, as on OpenVMS:**
  - The *resource's* mode is the less privileged of `acmode` and the
    caller's mode; a sub-lock takes its parent's. According to the manual,
    `acmode` only affects the resource name; it "does not affect the access
    mode associated with the lock or its blocking and completion ASTs".
  - The *lock* belongs to the mode of the caller of `$ENQ`. From a less
    privileged mode it can be neither converted nor dequeued nor used as a
    parent (`SS$_IVLOCKID`). `$DEQ` with `LCK$M_DEQALL` dequeues only locks
    of the given mode (maximized with the caller's) and of less privileged
    modes.
  - Completion and blocking ASTs run in the mode of the caller of the
    request in question (new lock or conversion).
  - Example: executive-mode code with `acmode = PSL$C_USER` uses the
    user-mode resource, but the lock belongs to executive mode, and its ASTs
    run there.
- **Blocking AST:** a blocking AST that has not been delivered yet is not
  queued a second time; when the lock is dequeued, it is dropped. A lock that
  is converting gets no blocking AST (manual); the Linux DLM sends one
  anyway, and VMSRT holds it back and delivers it once the conversion has
  completed – after the completion AST. Dropping it would be unsafe: after a
  failed conversion the DLM does not repeat it, and the waiter would hang.
- **LKSB:** the lock id is in the LKSB as soon as the DLM has accepted the
  request, and always before the first AST – also when the grant arrives
  before `dlm_ls_lock()` returns, so the AST routine can `$DEQ` the lock at
  once. The status is in the LKSB only on completion. The 16-byte value
  block is read on grant and written on conversion or `$DEQ` from PW/EX
  (which also clears an invalid mark). `SS$_VALNOTVALID` reports an invalid
  value block; `LCK$M_INVVALBLK` takes effect only from PW/EX.
- **`NOQUEUE`:** on failure, returns `SS$_NOTQUEUED` directly as the status.
- **`$DEQ` of a waiting request:** the AST reports `SS$_ABORT`, also when
  another thread waits for the request in `$ENQW`. A `CANCEL` reports
  `SS$_CANCEL`; `CANCEL` on a lock that is already granted gives
  `SS$_CANCELGRANT`. If the DLM grants the request while `$DEQ` is
  cancelling it, `$DEQ` waits for that grant and then dequeues the lock.
- **Parent with sub-locks:** `$DEQ` returns `SS$_SUBLOCKS`.

**Operation:**
- Lockspace: `VMSRT` by default, changed with `VRT_LOCKSPACE` or
  `VRT$SET_LOCKSPACE`. A `VRT_LOCKSPACE` of more than 64 bytes is no lock
  space: `SS$_NOSUCHDEV`.
- The lockspace must exist (`dlm_controld`/corosync running). Root or
  `CAP_SYS_ADMIN` creates it the first time; other processes only open it.
- `VMSRT_CLUSTER=LIBDLM` links the library against `libdlm`. A process that
  uses `libdlm_lt` itself must not load it: the two do not go together.

## The farm: $ENQ / $DEQ on vmsrt's own lock manager

`VMSRT_CLUSTER=FARM` builds the library with `$ENQ/$DEQ` on a lock manager
of its own instead of libdlm: the **OpenVMS distributed lock manager on an
OpenVMS Cluster of servers that share nothing** (`src/vrt_farm.h` has the
definitions, term for term VMS's; `VRT_FARM_DLM` makes `enq.c` call it
through `src/vrt_dlm.h`, which has libdlm's interface). Built for servers
that are workgroup machines - no shared disk, no failover cluster service.
Without `VRT$FARM_START` the process is a node of its own (one vote,
EXPECTED_VOTES 1) and its locks are its own, as on a VMS system that is not
in a cluster.

| Piece | Source |
|---|---|
| SHA-256, HMAC, HKDF, ChaCha20-Poly1305 (RFC 8439) - for the circuits | `farm_crypto.c` |
| the virtual circuits: TCP, the handshake with the cluster group number and password, every message encrypted, the thread with the timers | `farm_net.c` |
| the connection manager: configuration, VOTES / EXPECTED_VOTES / QUORUM, state transitions with a coordinator, TIMVCFAIL and RECNXINTERVAL, the quorum hang, CLUEXIT, join and leave | `farm.c` |
| the lock manager: directory, masters, queues, value blocks, blocking ASTs, the rebuild after every transition, remastering | `farm_lock.c` |

The routines (`vrt$routines.h`):

| Routine | |
|---|---|
| `VRT$FARM_CREATE` | a farm of this node alone: its configuration and a new cluster password |
| `VRT$FARM_JOIN` | adds this node to the farm of any member; returns the configuration |
| `VRT$FARM_LEAVE` | removes a node (this one, or one gone for good) through any member |
| `VRT$FARM_START` | starts this process as its node; a save routine keeps the configuration, a message routine gets every `%CNXMAN, ...` console message |
| `VRT$FARM_STOP` | leaves the circuits; the others remove the node after RECNXINTERVAL |
| `VRT$FARM_SHOW`, `VRT$FARM_QUERY` | the farm as this node, or another process's node, sees it (SHOW CLUSTER) |
| `VRT$FARM_WATCH` | an AST at every change of this node's state |

Nothing is configured to be special: the coordinator of a transition is the
lowest node of those that reach each other, the farm gives the votes itself
(every node but the newest when their number is even - the number of voting
nodes is odd), the directory is spread over the members, and a resource
moves to the node that uses it (remastering). A configuration change takes
effect only when the nodes that accept it have quorum under the old
configuration and those that stay have quorum under the new one.

`farm_test` runs several nodes in one process on loopback
ports: the crypto against the published test vectors, forming, locks and
value blocks across nodes, blocking ASTs, remastering, a crash and
VALNOTVALID, the quorum hang, a partition and CLUEXIT, join and leave with
the votes balanced, wrong passwords. `vrt_cluster_test_farm` is the whole
`$ENQ/$DEQ` test on the farm's lock manager.

## $CMKRNL / $CMEXEC

Linux has no VMS access modes. VMSRT reproduces their observable rules:

- **Mode per thread:** every thread has a current mode, `PSL$C_USER` at
  first.
- **Privileges:** from user or supervisor mode, changing to kernel mode
  requires CMKRNL, and to executive mode CMEXEC (or CMKRNL). Code that
  already runs in executive or kernel mode needs neither – as on OpenVMS,
  where executive-mode code may call `$CMKRNL` without CMKRNL. The new mode
  is the more privileged of the current and the target mode.
- **In an inner mode:**
  - user-mode ASTs are held back;
  - `SIGINT`, `SIGQUIT`, `SIGTSTP`, `SIGHUP`, `SIGTERM`, `SIGALRM` and
    `SIGUSR1/2` are blocked;
  - ASTs of less privileged modes are held back (see ASTs);
  - hardware exceptions come back as the condition values OpenVMS signals
    for them, instead of ending the process: `SS$_ACCVIO`, `SS$_ALIGN`,
    `SS$_INTDIV`, `SS$_INTOVF`, `SS$_FLTDIV`, `SS$_FLTOVF`, `SS$_FLTUND`,
    `SS$_FLTINV`, `SS$_FLTINE`, `SS$_SUBRNG`, `SS$_HPARITH`, `SS$_OPCDEC`,
    `SS$_RADRMOD` (`VRT$LAST_FAULT` returns signal and address).
- **Argument list:** 64-bit elements, the first element is the count (up to
  32). This corresponds to `SYS$CMKRNL_64`. `VRT$ARG_COUNT` replaces
  `va_count`.
- **Where privileges come from:**
  - `euid 0` has every privilege.
  - Otherwise each Linux group `vms_<privilege>` grants one privilege, for
    example `vms_cmkrnl`, `vms_cmexec`, `vms_syslck`.
  - `SYS$SETPRV` follows the rules of the manual: `enbflg`/`prmflg` other than
    0 and 1 give `SS$_IVSTSFLG`. Temporarily (`prmflg` 0), authorised
    privileges can be enabled, any privilege from executive or kernel mode,
    and any privilege while SETPRV is enabled (the counterpart of an image
    installed with SETPRV). Permanently (`prmflg` 1), only authorised ones or
    any from executive/kernel mode – SETPRV alone is not enough for that.
    SETPRV among the authorised privileges authorises all. Not every
    requested privilege enabled: `SS$_NOTALLPRIV` (a success status).
    `VRT$GET_PRIVS(0/1/2)` returns the current, authorised and permanent
    privileges.

This reproduces the semantics; it is **not a protection boundary**: inner
modes run in the same address space with the same Linux rights.
