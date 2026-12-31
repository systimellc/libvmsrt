#!/bin/sh
# Copyright (C) Bruli, 2026-2027
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# copy-headers.sh - the public headers into vmsrt.framework (a step of the
# target vmsrt in libvmsrt.xcodeproj)
#
# Why a script and not Xcode's own "Headers" phase: Xcode takes a '$' in the
# path of a file for the beginning of a build setting. lib$routines.h is then
# lib.h, which does not exist. The four headers with a '$' in their names are
# therefore in no list of the project; the project shows the directory
# include/ as a folder.
#
# The headers of the cluster's part are not among them: it is not in a
# library for macOS and iOS. test/check_projects.py compares this list with
# the one in CMakeLists.txt.
set -eu
from=$SRCROOT/include
to=$TARGET_BUILD_DIR/$PUBLIC_HEADERS_FOLDER_PATH
mkdir -p "$to"
for h in vmsrt.h descrip.h libdef.h libvmdef.h ssdef.h stsdef.h strdef.h vrtdef.h \
         'lib$routines.h' 'ots$routines.h' 'str$routines.h' 'vrt$routines.h'; do
    # the time stamp is kept: a program that uses the framework is not
    # compiled anew after every build of it
    cp -p "$from/$h" "$to/$h"
done
# A framework of macOS has its files under Versions/A and a link at its top
# for each directory; Xcode makes the one for Headers only with a phase of
# its own. (iOS: no versions, nothing to link.)
if [ -d "$TARGET_BUILD_DIR/$WRAPPER_NAME/Versions" ]; then
    ln -sfn Versions/Current/Headers "$TARGET_BUILD_DIR/$WRAPPER_NAME/Headers"
fi
