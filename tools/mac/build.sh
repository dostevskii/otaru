#!/bin/bash
# OTARU for the Mac from this source: bash tools/mac/build.sh <work dir of fetch-tools.sh>. Output: build/release/dmg/OTARU-<version>-arm64.dmg
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"; tools="$(cd "$1" && pwd)/tools"
export VULKAN_SDK="$tools/VulkanSDK/1.4.370.0/macOS" QT_DIR="$tools/Qt/6.11.3"
export PATH="$tools/cmake/CMake.app/Contents/bin:$tools/ninja:$VULKAN_SDK/bin:/usr/bin:/bin:/usr/sbin:/sbin"
cd "$root"
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=26.0 -DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew \
    -DOTARU_OMP_DIR="$tools/libomp" -DCMAKE_PREFIX_PATH="$QT_DIR" -DCMAKE_BUILD_RPATH="$VULKAN_SDK/lib"
cmake --build build/release
bash tools/mac/make-app.sh
