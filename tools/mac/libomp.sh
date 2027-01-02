#!/bin/bash
# LLVM's OpenMP library for the Mac build (Apple's clang has none). libomp.sh <work dir>: builds it into <work dir>/tools/libomp; cmake and ninja on PATH
set -euo pipefail
mkdir -p "$1/downloads/llvm"; cd "$1/downloads/llvm"
[ -d src ] || git clone -q --depth 1 --filter=blob:none --sparse -b llvmorg-23.1.8 https://github.com/llvm/llvm-project.git src
cd src; [ "$(git rev-parse HEAD)" = 8bd1f7f0e77138b8a5a310dd1d74e74510aa32a3 ] || { echo "libomp: llvmorg-23.1.8 is another commit now" >&2; exit 1; }
git sparse-checkout set openmp cmake runtimes llvm/cmake llvm/utils third-party
# A named critical section keeps the address of its lock for ever, but the library frees that lock when the last thread that used it ends: the next
# decoding thread then crashes. The simplest kind of lock lives in the section's own name, with nothing to free.
sed -i '' 's/^kmp_dyna_lockseq_t __kmp_user_lock_seq = lockseq_queuing;/kmp_dyna_lockseq_t __kmp_user_lock_seq = lockseq_tas;/' openmp/runtime/src/kmp_lock.cpp
sed -i '' '/__kmp_user_lock_kind == lk_default/{n;s/lk_queuing/lk_tas/;}' openmp/runtime/src/kmp_settings.cpp
[ "$(git diff --numstat | awk '{n += $1} END {print n}')" = 2 ] || { echo "libomp: the lock lines have changed" >&2; exit 1; }
cmake -S runtimes -B ../build -G Ninja -DLLVM_ENABLE_RUNTIMES=openmp -DCMAKE_BUILD_TYPE=Release -DLIBOMP_ENABLE_SHARED=OFF -DLIBOMP_OMPD_SUPPORT=OFF \
  -DLIBOMP_OMPT_SUPPORT=OFF -DOPENMP_ENABLE_LIBOMPTARGET=OFF -DOPENMP_ENABLE_OMPT_TOOLS=OFF -DLLVM_INCLUDE_TESTS=OFF \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=26.0 -DCMAKE_INSTALL_PREFIX="$1/tools/libomp"
ninja -C ../build install
cp openmp/LICENSE.TXT "$1/tools/libomp/"   # make-app.sh puts it into the app
