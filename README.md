# libvmsrt 1.0

VMSRT, the OpenVMS run-time in C, as one shared library for macOS, iOS,
Windows and Linux: named memory zones that find a buffer overflow, a second
free and a write into freed memory and give their memory back as a whole,
strings and arrays that are passed as OpenVMS descriptors, the `STR$`
routines on them, and `LIB$MOVC3`/`LIB$MOVC5` in place of the C library's
memory functions.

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

The settings are in `projects\common.props`: ClangCL, `link.exe`, the C
runtime inside the DLL, Control Flow Guard, and after each build a look for
calls of the C library's memory functions. The DLL imports nothing but
`KERNEL32.dll` and `bcrypt.dll` and takes both from System32 only.

To have the library in the solution of a program, add `vmsrt.vcxproj` and
`vmsrt_static.vcxproj` to it and refer to `vmsrt`.

#### Code signing

A Release build signs `vmsrt.dll` when its project has been built (target
`VmsrtSign` in `projects\common.props`). `tools\sign-files.ps1` runs
`signtool` with SHA-256 and a timestamp and then looks at the file itself:
the step succeeds only if the file carries the signature of the certificate
and a timestamp. The static library cannot carry a signature, and the test
programs are not shipped; neither is signed.

- **The certificate** is named by its SHA-256 hash, `$DefaultCertificateHash`
  at the top of the script - the hash of the certificate's DER encoding, what
  a certificate viewer calls its SHA-256 fingerprint. It is not the
  "Thumbprint" of the certificate dialog of Windows, which is the SHA-1 hash;
  a value of 40 hex digits is refused with that hint. The certificate is
  looked for, with its private key, in the personal certificate store of the
  account that builds, then in that of the computer. `signtool` itself
  selects a certificate by the SHA-1 hash alone; the script hands it the
  SHA-1 hash of the certificate it found, so there is one setting. A renewed
  certificate has a new hash; that line is the one to change.
- **The timestamp** comes from an RFC 3161 server: the first of
  `$DefaultTimestampUrls` that answers. There is no switch for signing
  without one - a signature without a timestamp stops counting on the day
  the certificate expires - so the machine that builds needs HTTP access to
  a timestamp server.
- **Whether it signs** is decided by the environment variable `VMSRT_SIGN`:
  `required` (the build fails if the file cannot be signed and timestamped),
  `auto` (sign if the certificate is on the machine, otherwise warn and go
  on) or `off`. Without the variable a Release build is `auto` and a Debug
  build `off`, so the solution still builds on a machine that does not have
  the certificate - the DLL comes out unsigned, with a warning `VMSRTSIGN`
  that lists the code-signing certificates that are there.
- `VMSRT_SIGN_HASH` (the SHA-256 hash, as above) and `VMSRT_SIGN_TIMESTAMP`
  (several servers separated by `;`) replace the certificate and the servers
  for one machine; `VMSRT_SIGNTOOL` names `signtool.exe` where it is not
  found by itself (it comes with the Windows SDK).
- **A key on a USB token** is used the same way, once the token's software
  has put the certificate into the personal store; `signtool` asks for the
  PIN. If the key cannot be used - the token not plugged in, the PIN prompt
  cancelled - the script does not try again: wrong PINs lock a token.

A file that already carries the signature and its timestamp is left alone.
To check a file by hand:

```
powershell -NoProfile -ExecutionPolicy Bypass -File tools\sign-files.ps1 -Verify -Path bin\x64\Release\vmsrt.dll
```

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
static copy stays inside the one module that uses it (a module a server
loads, linked with `--exclude-libs`).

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
| long moves and fills | `REP MOVSB`/`STOSB` on x86-64, steps of 32 bytes (`LDP`/`STP`) on arm64, else C | the same: arm64 is what Apple's M and A processors are | `REP MOVSB`/`STOSB` |

A program that handles `SIGSEGV` to write a report has to handle `SIGBUS` on
macOS and iOS as well.

The code is in `vm_zone.c`, `fatal.c`, `vrt_plat.h` and `vrt_int.h`;
`VRT$APPLE` stands for macOS, iOS and the simulator.

## Tests

The project `check` of Visual Studio, the scheme `check` of Xcode and `ctest`
run, depending on the platform:

| Test | |
|---|---|
| `vrt_core_test` | every platform: block moves, zones, damaged lists, freed memory and the quarantine, arrays and overwritten array descriptors, STR$ against the manual, threads, program errors, the guard pages |
| `vrt_shared_test` | every platform: the finished shared library, used as a program uses it - every routine under its name, both spellings |
| `ots_sdesc64_test` | every platform: `OTS$MOVE3/5`, 64-bit descriptors |
| `vrt_lists_test` | macOS, Linux: a zone's lists damaged by hand, among them a ring and a list cut short |
| `vrt_mem_test`, `vrt_zone_test` | Linux: memory, zones and STR$ in more depth |
| `..._san`, `..._O0` | Linux: the same with the address and undefined-behaviour sanitizers, and without optimisation |
| `vrt_core_test_winsim` | Linux: the Windows code on an emulation of the Win32 calls (`test/winsim`) |
| `..._applesim` | Linux: the macOS and iOS code on an emulation of the Mach calls, with pages of 16 KiB (`test/applesim`) |
| `vrt_cluster_test`, `vrt_cluster_test_farm`, `farm_test` | Linux, with the cluster's part |
| `check_calls` | the objects call nothing outside the library that is not on a list with its reason (`calls-*.txt`, `toolchain.txt`); with the cluster's part, the lists of what it needs beyond the core |
| `check_exports` | the library, the export lists and the public headers name the same routines |
| `check_headers`, `check_jumps` | the coding standards |
| `check_projects` | the projects of Visual Studio, Xcode and CMake against each other; that every list of calls is read by a build; the signing step and, as text, the PowerShell scripts |

The checks need Python 3; without it the build says so and leaves them out. On
Windows `check` runs `check_calls` and `check_projects` of them, and
`check-syms.ps1` looks at the library after every build.
The emulations check the use of the system's calls and do not replace the
run on the system itself.

## Programs written on an earlier vmsrt

The public headers have kept their names and their contents, with one
exception: the limit of 255 dimensions is `VRT$K_MAX_DIMCT`, in
`vrt$routines.h`. It was `DSC$K_MAX_DIMCT`, in `descrip.h` - a name of
OpenVMS's form for a constant OpenVMS does not have. A program that uses it
is changed there; all other sources stay as they are. It links the shared
library or the static one in place of the vmsrt sources it compiled.

## Licence

| | |
|---|---|
| The library, its headers and its tests | LGPL-2.1-or-later, `COPYING.LESSER` |
| `standards/`, the tools that check the coding standards, and `tools/sign-files.ps1`, which signs the DLL; no part of the library | GPL-3.0-only, `standards/COPYING` |
