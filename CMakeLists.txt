# Copyright (C) Bruli, 2026-2027
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License as published by the Free Software Foundation; either
# version 2.1 of the License, or (at your option) any later version.
#
# This library is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Lesser General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public
# License along with this library; if not, see
# <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: LGPL-2.1-or-later

# libvmsrt - the OpenVMS run-time in C (memory zones, descriptors, STR$,
# LIB$MOVC3/5) as a shared library: the build for Linux.
#
#   cmake --preset linux && cmake --build --preset linux && ctest --preset linux
#
# Windows has libvmsrt.sln, macOS and iOS libvmsrt.xcodeproj. This file
# builds the DLL and the dylib too, for a program that is itself built with
# CMake. The three name the same sources: test/check_projects.py.

cmake_minimum_required(VERSION 3.21)
file(STRINGS VERSION VMSRT_VERSION LIMIT_COUNT 1)
project(vmsrt VERSION ${VMSRT_VERSION} LANGUAGES C
        DESCRIPTION "OpenVMS run-time: memory zones, descriptors, STR$ and LIB$MOVC5")
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(VMSRT_STATIC "Build the static library as well" ON)
set(VMSRT_CLUSTER OFF CACHE STRING
    "The cluster's part: OFF, FARM (VMSRT's own lock manager) or LIBDLM (Linux: $ENQ on the kernel's DLM)")
set_property(CACHE VMSRT_CLUSTER PROPERTY STRINGS OFF FARM LIBDLM)

# ---- what goes into the library --------------------------------------------
set(VMSRT_CORE_SOURCES src/movc.c src/ots.c src/vm_zone.c src/fatal.c src/descrip.c src/str.c)
set(VMSRT_SOURCES ${VMSRT_CORE_SOURCES})
set(VMSRT_EXPORT_LISTS exports/core.txt)
set(VMSRT_HEADERS
    include/vmsrt.h include/descrip.h include/libdef.h include/libvmdef.h include/ssdef.h
    include/stsdef.h include/strdef.h include/vrtdef.h
    "include/lib$routines.h" "include/ots$routines.h" "include/str$routines.h" "include/vrt$routines.h")
set(VMSRT_LIBS "")
set(VMSRT_DEFS "")

if(VMSRT_CLUSTER)
    if(APPLE)
        message(FATAL_ERROR "VMSRT_CLUSTER: the cluster's part is not ported to macOS and iOS")
    endif()
    set(CLUSTER_KINDS FARM LIBDLM)
    if(NOT VMSRT_CLUSTER IN_LIST CLUSTER_KINDS OR (WIN32 AND VMSRT_CLUSTER STREQUAL "LIBDLM"))
        message(FATAL_ERROR "VMSRT_CLUSTER=${VMSRT_CLUSTER}: not a kind of cluster this platform has")
    endif()
    if(NOT WIN32)
        # ASTs, $ENQ/$DEQ, changes of mode: not ported to Windows
        list(APPEND VMSRT_SOURCES src/ast.c src/enq.c src/cmode.c)
        list(APPEND VMSRT_EXPORT_LISTS exports/services.txt)
        list(APPEND VMSRT_HEADERS include/starlet.h include/efndef.h include/lckdef.h include/lksbdef.h
             include/prvdef.h include/psldef.h)
    endif()
    if(VMSRT_CLUSTER STREQUAL "FARM")
        list(APPEND VMSRT_SOURCES src/farm.c src/farm_lock.c src/farm_net.c src/farm_crypto.c)
        list(APPEND VMSRT_EXPORT_LISTS exports/farm.txt)
        list(APPEND VMSRT_DEFS VRT_FARM_DLM)
        if(WIN32)
            list(APPEND VMSRT_LIBS ws2_32)
        endif()
    else()
        list(APPEND VMSRT_LIBS dlm)
    endif()
endif()
if(WIN32)
    list(APPEND VMSRT_LIBS bcrypt)                 # BCryptGenRandom: the key of a zone
else()
    find_package(Threads REQUIRED)
    list(APPEND VMSRT_LIBS Threads::Threads)
endif()

# ---- the compiler ----------------------------------------------------------
# Without -fno-builtin GCC and clang recognise a loop over bytes and compile
# it into a call of memset or memcpy - the functions movc.c is there to
# replace (GCC for a fill also needs the second option). For every source:
# movc.c is not the only one with such a loop. test/check_syms.py looks at
# the result.
if(CMAKE_C_COMPILER_ID MATCHES "Clang" AND CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    set(VMSRT_WARN /W4 -Wno-unused-parameter)
    set(VMSRT_NOBUILTIN "/clang:-fno-builtin")
elseif(CMAKE_C_COMPILER_ID MATCHES "Clang")
    set(VMSRT_WARN -Wall -Wextra -Wno-unused-parameter)
    set(VMSRT_NOBUILTIN "-fno-builtin")
elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    set(VMSRT_WARN -Wall -Wextra -Wno-unused-parameter)
    set(VMSRT_NOBUILTIN "-fno-builtin;-fno-tree-loop-distribute-patterns")
else()
    # cl.exe: the sources use GCC's atomic operations, which it does not have
    message(FATAL_ERROR "libvmsrt is built with clang, clang-cl (Visual Studio: -T ClangCL) or GCC")
endif()

# The objects once, for both libraries: position-independent also for the
# static one, because it goes into shared objects (a module a program loads)
add_library(vmsrt_objects OBJECT ${VMSRT_SOURCES})
set_target_properties(vmsrt_objects PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON)
target_include_directories(vmsrt_objects PRIVATE include src)
target_compile_options(vmsrt_objects PRIVATE ${VMSRT_WARN} ${VMSRT_NOBUILTIN})
target_compile_definitions(vmsrt_objects PRIVATE ${VMSRT_DEFS})

# ---- the shared library ----------------------------------------------------
# The three forms of the export list, made of exports/*.txt
set(NAMES "")
foreach(list ${VMSRT_EXPORT_LISTS})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${list})
    file(STRINGS ${list} lines REGEX "^[a-z]")
    list(APPEND NAMES ${lines})
endforeach()
set(ELF_LIST "")
set(MACHO_LIST "")
set(COFF_LIST "")
foreach(name ${NAMES})
    string(TOUPPER ${name} upper)
    string(APPEND ELF_LIST "    \"${name}\";\n    \"${upper}\";\n")
    string(APPEND MACHO_LIST "_${name}\n_${upper}\n")
    string(APPEND COFF_LIST "    ${name}\n    ${upper}\n")
endforeach()
file(CONFIGURE OUTPUT vmsrt.map CONTENT "VMSRT_1 {\nglobal:\n@ELF_LIST@local:\n    *;\n};\n" @ONLY)
file(CONFIGURE OUTPUT vmsrt.exp CONTENT "@MACHO_LIST@" @ONLY)
file(CONFIGURE OUTPUT vmsrt.def CONTENT "LIBRARY vmsrt\nEXPORTS\n@COFF_LIST@" @ONLY)

add_library(vmsrt SHARED $<TARGET_OBJECTS:vmsrt_objects>)
add_library(vmsrt::vmsrt ALIAS vmsrt)
set_target_properties(vmsrt PROPERTIES
    LINKER_LANGUAGE C VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR}
    PUBLIC_HEADER "${VMSRT_HEADERS}")
target_include_directories(vmsrt PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/vmsrt>)
target_link_libraries(vmsrt PRIVATE ${VMSRT_LIBS})
if(WIN32)
    enable_language(RC)
    # vmsrt.dll with every compiler: MinGW would call it libvmsrt.dll
    set_target_properties(vmsrt PROPERTIES PREFIX "")
    target_sources(vmsrt PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/vmsrt.def src/vmsrt.rc)
    set_source_files_properties(src/vmsrt.rc PROPERTIES INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/src)
elseif(APPLE)
    target_link_options(vmsrt PRIVATE "LINKER:-exported_symbols_list,${CMAKE_CURRENT_BINARY_DIR}/vmsrt.exp")
    set_target_properties(vmsrt PROPERTIES
        LINK_DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/vmsrt.exp MACOSX_RPATH ON
        INSTALL_NAME_DIR "@rpath" BUILD_WITH_INSTALL_NAME_DIR ON)
else()
    # -z defs: a name nobody defines fails here, not in the program
    target_link_options(vmsrt PRIVATE "LINKER:--version-script,${CMAKE_CURRENT_BINARY_DIR}/vmsrt.map" "LINKER:-z,defs"
                        "LINKER:-z,relro" "LINKER:-z,now")
    set_target_properties(vmsrt PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/vmsrt.map)
endif()

# ---- the static library ----------------------------------------------------
if(VMSRT_STATIC)
    add_library(vmsrt_static STATIC $<TARGET_OBJECTS:vmsrt_objects>)
    add_library(vmsrt::vmsrt_static ALIAS vmsrt_static)
    set_target_properties(vmsrt_static PROPERTIES LINKER_LANGUAGE C)
    if(NOT WIN32)
        # on Windows vmsrt.lib is the import library of the DLL
        set_target_properties(vmsrt_static PROPERTIES OUTPUT_NAME vmsrt)
    endif()
    target_include_directories(vmsrt_static PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/vmsrt>)
    target_link_libraries(vmsrt_static PUBLIC ${VMSRT_LIBS})
endif()

# ---- installation ----------------------------------------------------------
set(VMSRT_TARGETS vmsrt)
if(VMSRT_STATIC)
    list(APPEND VMSRT_TARGETS vmsrt_static)
endif()
install(TARGETS ${VMSRT_TARGETS} EXPORT vmsrtTargets
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/vmsrt)
install(EXPORT vmsrtTargets NAMESPACE vmsrt:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/vmsrt)
configure_package_config_file(cmake/vmsrtConfig.cmake.in vmsrtConfig.cmake
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/vmsrt)
write_basic_package_version_file(vmsrtConfigVersion.cmake COMPATIBILITY SameMajorVersion)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/vmsrtConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/vmsrtConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/vmsrt)
install(FILES COPYING.LESSER DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/vmsrt)

# ---- tests -----------------------------------------------------------------
include(CTest)
if(BUILD_TESTING)
    include(test/tests.cmake)
endif()
