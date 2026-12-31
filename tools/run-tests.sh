#!/bin/sh
# Copyright (C) Bruli, 2026-2027
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# run-tests.sh - runs the tests on a Mac (the target "check" of
# libvmsrt.xcodeproj)
#
#   xcodebuild -project libvmsrt.xcodeproj -scheme check -derivedDataPath build/check
#
# or in Xcode: the scheme "check", Product > Build. A test that fails is an
# error of that build; the build log has what it said.
set -eu
cd "$SRCROOT"
bad=0
for t in vrt_core_test vrt_lists_test ots_sdesc64_test vrt_shared_test; do
    echo "== $t"
    if ! "$BUILT_PRODUCTS_DIR/$t"; then
        # the form Xcode shows in its list of issues
        echo "error: $t failed"
        bad=1
    fi
done
# What the library takes from the system and what it exports, the coding
# standards, and whether the projects and the lists fit together. python3
# comes with Xcode's command line tools.
if xcrun --find python3 >/dev/null 2>&1; then
    py() { xcrun python3 -I "$@" || bad=1; }
    nm=$(xcrun --find llvm-nm)
    py test/check_syms.py --nm "$nm" --macho --objects "$BUILT_PRODUCTS_DIR/libvmsrt.a" \
        --calls calls-apple.txt toolchain.txt
    py test/check_syms.py --nm "$nm" --macho --library "$BUILT_PRODUCTS_DIR/vmsrt.framework/vmsrt" \
        --exports exports/core.txt --all-exports exports/core.txt exports/farm.txt exports/services.txt \
        --headers 'include/lib$routines.h' 'include/ots$routines.h' 'include/str$routines.h' \
                  'include/vrt$routines.h' include/starlet.h
    py standards/tools/fnheader.py --config standards.json --check
    py standards/test/check_jumps.py --config standards.json
    py test/check_projects.py
else
    echo "warning: no python3: the checks of the coding standards and of the symbols did not run"
fi
[ $bad = 0 ] && echo "libvmsrt: all tests passed"
exit $bad
