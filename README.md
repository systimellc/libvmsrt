# libvmsrt 1.0

VMSRT, the OpenVMS run-time in C, as one shared library for macOS, iOS,
Windows and Linux: named memory zones that find a buffer overflow and give
their memory back as a whole, strings and arrays that are passed as OpenVMS
descriptors, the `STR$` routines on them, and `LIB$MOVC3`/`LIB$MOVC5` in
place of the C library's memory functions.

Copyright (C) Bruli, 2026.

| Platform | Form | Processors |
|---|---|---|
| macOS 14 and later | `vmsrt.framework` | Apple silicon and Intel, in one file |
| iOS and iPadOS 17 and later | `vmsrt.framework` | arm64; simulator arm64 and Intel |
| Windows | `vmsrt.dll` with `vmsrt.lib` | x64 |
| Linux | `libvmsrt.so.1` | x86-64, arm64 |

A static library is built beside each of them.

- [docs/ROUTINES.md](docs/ROUTINES.md): how the routines behave, and where they differ from OpenVMS
- [CODING-STANDARDS.md](CODING-STANDARDS.md): the rules the code is written to

## Building

| Platform | Project | Needs |
|---|---|---|
| Windows | `libvmsrt.sln` | Visual Studio 2022 with "C++ Clang tools for Windows" |
| macOS, iOS | `libvmsrt.xcodeproj` | Xcode 14 or later |
| Linux | `CMakeLists.txt` | CMake 3.21 or later, GCC or clang |

All three compile the same sources, and none needs a step before it: what is
made of the export list and of the version is in the repository.

### Windows

Open `libvmsrt.sln` and build. The results are in `bin\x64\Release`:

| Project | Result |
|---|---|
| `vmsrt` | `vmsrt.dll` and its import library `vmsrt.lib` |
| `vmsrt_static` | `vmsrt_static.lib`, for a program that is to have its own copy |
| `vrt_core_test`, `ots_sdesc64_test`, `vrt_shared_test` | the tests |
| `check` | runs the tests: right-click it, Build |

From a command line:

```
msbuild libvmsrt.sln /p:Configuration=Release /p:Platform=x64
msbuild projects\check.vcxproj /p:Configuration=Release /p:Platform=x64
```

The settings are those vmsrt has in the Open Office Online Server
(`projects\common.props`): ClangCL, `link.exe`, the C runtime inside the DLL,
Control Flow Guard, and after each build a look for calls of the C library's
memory functions. The DLL imports nothing but `KERNEL32.dll` and `bcrypt.dll`
and takes both from System32 only. It is not signed; that is for the program
that ships it.

To have the library in the solution of a program, add `vmsrt.vcxproj` and
`vmsrt_static.vcxproj` to it and refer to `vmsrt`.

### macOS and iOS

Open `libvmsrt.xcodeproj` and choose a scheme:

| Scheme | Result |
|---|---|
| `vmsrt` | `vmsrt.framework` for the destination chosen: Mac, iPhone and iPad, or simulator |
| `vmsrt_static` | `libvmsrt.a`, the same |
| `check` | builds the tests for the Mac and runs them: a test that fails is an error of the build |
| `xcframework` | `build/xcframework/vmsrt.xcframework`: the frameworks of all three platforms in one bundle |

From a command line:

```
xcodebuild -project libvmsrt.xcodeproj -scheme check -destination platform=macOS
sh tools/build-xcframework.sh
```

In an app: add `vmsrt.xcframework` - or this project itself - under
"Frameworks, Libraries, and Embedded Content" and choose "Embed & Sign".
Xcode signs the framework with the app's certificate. A framework and not a
bare dylib, because the App Store takes no other form of shared library in an
app for iOS.

The public headers are in the framework but in no list of the project: Xcode
takes the `$` of `lib$routines.h` for the beginning of a build setting. The
script `tools/copy-headers.sh` copies them.

### Linux

```
cmake --preset linux
cmake --build --preset linux
ctest --preset linux
cmake --install build/linux --prefix /usr/local
```

`CMakeLists.txt` builds the DLL (`--preset windows-x64`) and the dylib
(`--preset macos`) as well, for a program that is itself built with CMake.
`VMSRT_STATIC=OFF` leaves the static library out.

### After a change

A source, a public header, a routine or the version is named in more than one
place. `test/check_projects.py` compares the three projects and says what is
missing where; with `--write` it makes the files anew that follow from
`exports/*.txt` and `VERSION`:

```
python3 -I test/check_projects.py --write
```

It runs with the tests on every platform, where Python 3 is installed.

## Using it

```c
#include "vmsrt.h"                 /* <vmsrt/vmsrt.h> with the framework */

$DESCRIPTOR(greeting, "Hello");
struct dsc$descriptor s = { 0, DSC$K_DTYPE_T, DSC$K_CLASS_D, 0 };

if ($VMS_STATUS_SUCCESS(str$copy_dx(&s, &greeting))) str$append(&s, &greeting);
str$free1_dx(&s);
```

With CMake, installed or as a subdirectory:

```cmake
find_package(vmsrt 1.0 REQUIRED)           # or add_subdirectory(libvmsrt)
target_link_libraries(program PRIVATE vmsrt::vmsrt)          # shared
target_link_libraries(module  PRIVATE vmsrt::vmsrt_static)   # static
```

**One library, one state.** The zones, the zone of the dynamic strings and
the handler of `VRT$SET_FATAL_HANDLER` belong to the library. A process that
loads the shared library has them once, for every module in it; each static
copy has its own, and a block or a dynamic string of one copy is not known to
another. So either everything in a process uses the shared library, or the
static copy stays inside the one module that uses it (an nginx module, linked
with `--exclude-libs`).

## What it exports

`exports/core.txt` is the interface: 57 routines, each under two names -
`lib$get_vm` as in VMS C, `LIB$GET_VM` for other languages. The version
script of Linux, the exported-symbols list of macOS and iOS and the
module definition file of Windows are made of this one list, so the
interface is the same on every platform. Internal routines (`vrt$$...`) are
not visible outside the shared library.

The library's version is that of its interface: within 1.x nothing is taken
away and no routine changes its arguments (`libvmsrt.so.1`,
`libvmsrt.1.dylib`).

## The cluster's part

`VMSRT_CLUSTER` (CMake) or `/p:VmsrtCluster=FARM` (Visual Studio) adds the
routines of an OpenVMS Cluster. They are a part of
their own because only a server needs them: they listen on the network and
start threads, which no other program should have to take along.

| Value | What is added | Platforms |
|---|---|---|
| `FARM` | the lock manager over servers that share nothing (`VRT$FARM_...`), and on Linux ASTs, event flags, `$ENQ`/`$DEQ` and `$CMKRNL`/`$CMEXEC` | Linux, Windows |
| `LIBDLM` | the same without the farm: `$ENQ`/`$DEQ` on the kernel's lock manager | Linux |

## The platforms' differences

One set of sources; what differs is here.

| | Linux | macOS, iOS | Windows |
|---|---|---|---|
| a zone's memory | `mmap`, `mprotect` | the same | `VirtualAlloc`, reserved and then committed |
| the guard page behind it | `PROT_NONE` | the same | reserved, never committed |
| a page | 4 KiB | 16 KiB on Apple silicon, 4 KiB on Intel | 4 KiB |
| what an overflow into it raises | `SIGSEGV` | `SIGBUS` | an access violation |
| the zone's name outside the program | `/proc/<pid>/maps` | `Memory Tag 240` in `vmmap`, for all zones | none |
| `VRT$ZONE_CHECK_NX` asks | `/proc/self/maps` | `vm_region_64` | `VirtualQuery` |
| the key of a zone | `getrandom` | `arc4random_buf` | `BCryptGenRandom` |
| the environment | `environ` | `_NSGetEnviron` | `GetEnvironmentVariableA` |
| threads | pthreads | pthreads | SRW locks, `InitOnceExecuteOnce` |
| the end after a program error | the call stack, `abort` | the call stack, `abort` | `RaiseFailFastException` |
| long moves and fills | `REP MOVSB`/`STOSB` on x86-64, else C | the same | the same |

A program that handles `SIGSEGV` to write a report has to handle `SIGBUS` on
macOS and iOS as well.

The code is in `vm_zone.c`, `fatal.c`, `vrt_plat.h` and `vrt_int.h`;
`VRT$APPLE` stands for macOS, iOS and the simulator.

## Tests

The project `check` of Visual Studio, the scheme `check` of Xcode and `ctest`
run, depending on the platform:

| Test | |
|---|---|
| `vrt_core_test` | every platform: block moves, zones, damaged lists, arrays, STR$ against the manual, threads, program errors, the guard pages |
| `vrt_shared_test` | every platform: the finished shared library, used as a program uses it - every routine under its name, both spellings |
| `ots_sdesc64_test` | every platform: `OTS$MOVE3/5`, 64-bit descriptors |
| `vrt_lists_test` | macOS, Linux: a zone's lists damaged by hand, among them a ring and a list cut short |
| `vrt_mem_test`, `vrt_zone_test` | Linux: memory, zones and STR$ in more depth |
| `..._san`, `..._O0` | Linux: the same with the address and undefined-behaviour sanitizers, and without optimisation |
| `vrt_core_test_winsim` | Linux: the Windows code on an emulation of the Win32 calls (`test/winsim`) |
| `..._applesim` | Linux: the macOS and iOS code on an emulation of the Mach calls, with pages of 16 KiB (`test/applesim`) |
| `vrt_cluster_test`, `vrt_cluster_test_farm`, `farm_test` | Linux, with the cluster's part |
| `check_calls` | the objects call nothing outside the library that is not on a list with its reason (`calls-*.txt`, `toolchain.txt`) |
| `check_exports` | the library, the export lists and the public headers name the same routines |
| `check_headers`, `check_jumps` | the coding standards |
| `check_projects` | the projects of Visual Studio, Xcode and CMake against each other |

The checks need Python 3; without it the build says so and leaves them out. On
Windows `check` runs `check_projects` of them, and `check-syms.ps1` looks at
the library after every build.
The emulations check the use of the system's calls and do not replace the
run on the system itself.

## Where the sources come from

| Source | Taken |
|---|---|
| Open Office Online Server, `base/vmsrt` (commit `2c0a8c8`) | the base: every source, the Windows code, the settings read without `getenv`, the cluster's part, `vrt_core_test`, `winsim` |
| nginx-ntlm-libvmsrt, `vmsrt` (commit `3d2f3db`) | the form of the free list: the count of its nodes and the head without a previous one, which find a ring and a list cut short; `vrt_lists_test`, `vrt_mem_test`, `vrt_zone_test` |
| iFoo Analyzer 1.0.16, `vmsrt` | an earlier state of the first; nothing in it that the other two do not have |
| new here | macOS and iOS, the shared library and its export list, the upper-case names of `VRT$SET_FATAL_HANDLER` and `VRT$STR_CHECK` |

## Programs written on an earlier vmsrt

The public headers have kept their names and their contents, with one
exception: the limit of 255 dimensions is `VRT$K_MAX_DIMCT`, in
`vrt$routines.h`. It was `DSC$K_MAX_DIMCT`, in `descrip.h` - a name of
OpenVMS's form for a constant OpenVMS does not have. A program that uses it
is changed there; all other sources stay as they are. It links the shared library or the static one in
place of the vmsrt sources it compiled.

## Licence

| | |
|---|---|
| The library, its headers and its tests | LGPL-2.1-or-later, `COPYING.LESSER` |
| `standards/`: the tools that check the coding standards, from the Open Office Online Server; no part of the library | GPL-3.0-only, `standards/COPYING` |
