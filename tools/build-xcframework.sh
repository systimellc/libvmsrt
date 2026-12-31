#!/bin/sh
# Copyright (C) Bruli, 2026-2027
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# build-xcframework.sh - vmsrt.xcframework: the frameworks for macOS (Apple
# silicon and Intel), for iPhone and iPad and for their simulator, in one
# bundle Xcode takes the right one from
#
#   sh tools/build-xcframework.sh [output directory]
#
# The output directory is build/xcframework if none is given. The target
# "xcframework" of libvmsrt.xcodeproj runs this script too.
#
# A framework, not a bare dylib, because the App Store takes no other form of
# shared library in an app for iOS. Nothing is signed here: Xcode signs the
# framework with the app's certificate when it embeds it ("Embed & Sign").
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$root/build/xcframework}
mkdir -p "$out"
out=$(cd "$out" && pwd)
# Started from Xcode, this script has the build settings of the target in its
# environment - SDKROOT, ARCHS and hundreds more -, and they must not reach
# the builds it starts.
developer=$(xcode-select -p)
run() { env -i HOME="$HOME" PATH=/usr/bin:/bin:/usr/sbin:/sbin DEVELOPER_DIR="$developer" xcodebuild "$@"; }
set --
for platform in 'macOS' 'iOS' 'iOS Simulator'; do
    archive=$out/$(echo "$platform" | tr -d ' ').xcarchive
    rm -rf "$archive"
    run archive -quiet -project "$root/libvmsrt.xcodeproj" -scheme vmsrt -configuration Release \
        -destination "generic/platform=$platform" -archivePath "$archive" \
        -derivedDataPath "$out/derived" SKIP_INSTALL=NO
    set -- "$@" -framework "$archive/Products/Library/Frameworks/vmsrt.framework" \
                -debug-symbols "$archive/dSYMs/vmsrt.framework.dSYM"
done
rm -rf "$out/vmsrt.xcframework"          # xcodebuild does not write over an old one
run -create-xcframework "$@" -output "$out/vmsrt.xcframework"
echo "$out/vmsrt.xcframework"
