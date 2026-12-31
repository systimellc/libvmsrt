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

# tests.cmake - the tests of libvmsrt (included by CMakeLists.txt)
#
# Tests that call internal routines (vrt$$...) are linked with the objects;
# vrt_shared_test is linked with the shared library as a program is.

# test(name SOURCES ... [DEFS ...] [INCLUDES ...] [OPTIONS ...] [OBJECTS])
# With OBJECTS the test takes the library's own objects, exactly as they
# are delivered; without, it compiles the sources with its own options.
function(vmsrt_test name)
    cmake_parse_arguments(T "OBJECTS" "" "SOURCES;DEFS;INCLUDES;OPTIONS" ${ARGN})
    add_executable(${name} ${T_SOURCES})
    if(T_OBJECTS)
        target_sources(${name} PRIVATE $<TARGET_OBJECTS:vmsrt_objects>)
        target_compile_definitions(${name} PRIVATE ${VMSRT_DEFS})
    endif()
    target_include_directories(${name} PRIVATE ${T_INCLUDES} include src)
    target_compile_definitions(${name} PRIVATE ${T_DEFS})
    target_compile_options(${name} PRIVATE ${T_OPTIONS})
    target_link_options(${name} PRIVATE ${T_OPTIONS})
    target_link_libraries(${name} PRIVATE ${VMSRT_LIBS})
    set_target_properties(${name} PROPERTIES C_STANDARD 11)
    if(WIN32)
        target_compile_definitions(${name} PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    add_test(NAME ${name} COMMAND ${name})
    # the zones keep their memory until the process ends: no leak
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")
endfunction()

# ---- every platform --------------------------------------------------------
vmsrt_test(vrt_core_test SOURCES test/vrt_core_test.c OBJECTS)
vmsrt_test(ots_sdesc64_test SOURCES test/ots_sdesc64_test.c OBJECTS)
# assert is that test's whole reporting: not to be compiled away
target_compile_options(ots_sdesc64_test PRIVATE -UNDEBUG)
add_executable(vrt_shared_test test/vrt_shared_test.c)
target_link_libraries(vrt_shared_test PRIVATE vmsrt::vmsrt)
add_test(NAME vrt_shared_test COMMAND vrt_shared_test)
if(WIN32)
    # the DLL beside the program: Windows has no other place to look for it
    add_custom_command(TARGET vrt_shared_test POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:vmsrt> $<TARGET_FILE_DIR:vrt_shared_test>)
endif()

# ---- macOS and Linux -------------------------------------------------------
if(NOT WIN32)
    vmsrt_test(vrt_lists_test SOURCES test/vrt_lists_test.c OBJECTS)
endif()

# ---- Linux -----------------------------------------------------------------
# With the sanitizers movc.c is its C loops alone, and a finding ends the
# test (-fno-sanitize-recover). At -O0 a read the optimiser would leave out
# is made: one fault of the zones showed only there.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(SAN -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    # clang without its compiler-rt package has no sanitizer to link: the same
    # tests are then run without one
    include(CheckCSourceCompiles)
    set(CMAKE_REQUIRED_FLAGS "-fsanitize=address,undefined")
    check_c_source_compiles("int main(void) { return 0; }" VMSRT_HAVE_SANITIZERS)
    unset(CMAKE_REQUIRED_FLAGS)
    if(NOT VMSRT_HAVE_SANITIZERS)
        message(WARNING "the compiler has no sanitizers: their tests run without them")
        set(SAN -O1)
    endif()
    foreach(t vrt_mem_test vrt_zone_test)
        vmsrt_test(${t} SOURCES test/${t}.c OBJECTS)
    endforeach()
    foreach(t vrt_core_test vrt_lists_test vrt_mem_test vrt_zone_test ots_sdesc64_test)
        vmsrt_test(${t}_san SOURCES test/${t}.c ${VMSRT_CORE_SOURCES} OPTIONS ${SAN} -UNDEBUG)
    endforeach()
    foreach(t vrt_core_test vrt_lists_test vrt_zone_test)
        vmsrt_test(${t}_O0 SOURCES test/${t}.c ${VMSRT_CORE_SOURCES} OPTIONS -O0)
    endforeach()
    # the code of the other platforms, on emulations of their system calls
    vmsrt_test(vrt_core_test_winsim SOURCES test/vrt_core_test.c test/winsim/winsim.c ${VMSRT_CORE_SOURCES}
               DEFS _WIN32 VRT_WINSIM INCLUDES test/winsim OPTIONS ${SAN})
    foreach(t vrt_core_test vrt_lists_test)
        vmsrt_test(${t}_applesim SOURCES test/${t}.c test/applesim/applesim.c ${VMSRT_CORE_SOURCES}
                   DEFS VRT_APPLESIM INCLUDES test/applesim OPTIONS ${SAN})
    endforeach()
    if(VMSRT_CLUSTER)
        set(CLUSTER_SOURCES ${VMSRT_CORE_SOURCES} src/ast.c src/enq.c src/cmode.c)
        vmsrt_test(vrt_cluster_test SOURCES test/vrt_cluster_test.c test/dlm_mock.c ${CLUSTER_SOURCES}
                   INCLUDES test/mock OPTIONS ${SAN})
        if(VMSRT_CLUSTER STREQUAL "FARM")
            list(APPEND CLUSTER_SOURCES src/farm.c src/farm_lock.c src/farm_net.c src/farm_crypto.c)
            vmsrt_test(vrt_cluster_test_farm SOURCES test/vrt_cluster_test.c test/farm_shim.c ${CLUSTER_SOURCES}
                       DEFS VRT_FARM_DLM OPTIONS ${SAN})
            vmsrt_test(farm_test SOURCES test/farm_test.c ${CLUSTER_SOURCES} DEFS VRT_FARM_DLM OPTIONS ${SAN})
        endif()
    endif()
endif()

# ---- what the library takes and gives; the coding standards ----------------
find_package(Python3 COMPONENTS Interpreter)
find_program(VMSRT_NM NAMES llvm-nm nm HINTS "${CMAKE_C_COMPILER}/..")
if(Python3_FOUND)
    set(PY ${Python3_EXECUTABLE} -I)
    if(APPLE)
        set(CALLS calls-apple.txt)
        set(MACHO --macho)
    elseif(WIN32)
        set(CALLS calls-windows.txt)
    else()
        set(CALLS calls-linux.txt)
    endif()
    set(HEADERS "include/lib$routines.h" "include/ots$routines.h" "include/str$routines.h"
        "include/vrt$routines.h" include/starlet.h)
    # the cluster's part is held to what it needs beyond the core: on
    # Windows that is the farm alone
    if(VMSRT_CLUSTER AND WIN32)
        list(APPEND CALLS calls-cluster-windows.txt)
    elseif(VMSRT_CLUSTER)
        list(APPEND CALLS calls-cluster.txt)
    endif()
    if(VMSRT_NM)
        add_test(NAME check_calls WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                 COMMAND ${PY} test/check_syms.py --nm ${VMSRT_NM} ${MACHO} --objects $<TARGET_OBJECTS:vmsrt_objects>
                         --calls ${CALLS} toolchain.txt COMMAND_EXPAND_LISTS)
    endif()
    # Windows: the export list is the .def file itself, which the linker
    # refuses if a name is missing
    if(VMSRT_NM AND NOT WIN32)
        add_test(NAME check_exports WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                 COMMAND ${PY} test/check_syms.py --nm ${VMSRT_NM} ${MACHO} --library $<TARGET_FILE:vmsrt>
                         --exports ${VMSRT_EXPORT_LISTS}
                         --all-exports exports/core.txt exports/farm.txt exports/services.txt --headers ${HEADERS})
    endif()
    add_test(NAME check_headers WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
             COMMAND ${PY} standards/tools/fnheader.py --config standards.json --check)
    add_test(NAME check_jumps WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
             COMMAND ${PY} standards/test/check_jumps.py --config standards.json)
    add_test(NAME check_projects WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
             COMMAND ${PY} test/check_projects.py)
else()
    message(WARNING "no Python 3: the checks of the coding standards and of the symbols are not run")
endif()
