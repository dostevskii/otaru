#!/bin/bash
# The build tools of a Mac release, each from its maker's own address and checked against its SHA-256, and Qt and OpenMP built from source:
#   bash tools/mac/fetch-tools.sh <work dir>      everything goes into <work dir>/downloads and <work dir>/tools; what is there already is left alone
# Needs macOS 26 on Apple silicon and Xcode 27. For a clean Mac (.github/workflows/build.yml).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$1"; work="$(cd "$1" && pwd)"; down="$work/downloads"; tools="$work/tools"
mkdir -p "$down" "$tools"

get() {   # get <url> <sha256>: the file's path
    local file="$down/$(basename "$1")"
    [ -f "$file" ] || curl -fsSL --retry 3 -o "$file" "$1"
    echo "$2  $file" | shasum -a 256 -c - >&2 || { rm -f "$file"; exit 1; }
    echo "$file"
}

if [ ! -d "$tools/cmake" ]; then
    f="$(get https://github.com/Kitware/CMake/releases/download/v4.5.2/cmake-4.5.2-macos-universal.tar.gz 55d0cc30ab949dfa074a84cce5b90b45554ed035e032cd6470bc8dae09e86778)"
    tar -xzf "$f" -C "$tools"; mv "$tools/cmake-4.5.2-macos-universal" "$tools/cmake"
fi
if [ ! -d "$tools/ninja" ]; then
    f="$(get https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-mac.zip c99048673aa765960a99cf10c6ddb9f1fad506099ff0a0e137ad8960a88f321b)"
    mkdir "$tools/ninja"; unzip -q "$f" -d "$tools/ninja"
fi
if [ ! -d "$tools/VulkanSDK/1.4.370.0/macOS" ]; then   # the loader, glslc and KosmicKrisp (Vulkan on Metal)
    f="$(get https://sdk.lunarg.com/sdk/download/1.4.370.0/mac/vulkansdk-macos-1.4.370.0.zip 9129b49478ec1712354b67b48bc862875cde6616eb8477a994c41b3d8aac8348)"
    unzip -q "$f" -d "$down/vulkan"
    "$down/vulkan/vulkansdk-macOS-1.4.370.0.app/Contents/MacOS/vulkansdk-macOS-1.4.370.0" --root "$tools/VulkanSDK/1.4.370.0" \
        --accept-licenses --default-answer --confirm-command install com.lunarg.vulkan.core > "$down/vulkan.log" || { tail -20 "$down/vulkan.log" >&2; exit 1; }
fi
# only our tools and the system on the PATH, and no Homebrew library: nothing else of the Mac gets into OTARU (make-app.sh checks it)
export PATH="$tools/cmake/CMake.app/Contents/bin:$tools/ninja:/usr/bin:/bin:/usr/sbin:/sbin"
[ -f "$tools/libomp/LICENSE.TXT" ] || bash "$here/libomp.sh" "$work"
if [ ! -f "$tools/Qt/6.11.3/lib/libQt6Core.6.dylib" ]; then
    f="$(get https://download.qt.io/official_releases/qt/6.11/6.11.3/submodules/qtbase-everywhere-src-6.11.3.tar.xz 46de0710b594945a5d446ae44354daa386141c6903c53781b2ca547bc62f8f8f)"
    mkdir -p "$down/qt/build"; tar -xJf "$f" -C "$down/qt"; cd "$down/qt/build"
    ../qtbase-everywhere-src-6.11.3/configure -prefix "$tools/Qt/6.11.3" -release -opensource -confirm-license -nomake examples -nomake tests \
        -no-framework -no-openssl -securetransport -qt-zlib -qt-libpng -qt-libjpeg -qt-freetype -qt-harfbuzz -qt-pcre -qt-sqlite -no-icu -no-glib \
        -no-dbus -- -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 -DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew
    cmake --build . --parallel
    cmake --install . > /dev/null
fi
