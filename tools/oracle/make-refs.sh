#!/bin/bash
# Make (or refresh) references of the dataset OTARU_ORACLE_REF_DIR (default C:/tmp/otaru-oracle-refs); plan 17b, owner 2026-12-06.
# Normal ctest runs only compare against the dataset. This runs spektrafilm, for the missing or stale entries only, one test at a time
# (ctest's RESOURCE_LOCK oracle_python), inside tools/run-guarded.ps1 with a 10 GB cap on the whole process tree.
#   bash tools/oracle/make-refs.sh                       every full-frame reference
#   bash tools/oracle/make-refs.sh fullframe_cc0_Sony    the _ref tests whose name matches this regex (a name or a part of it)
# A current entry is left alone; to force one, delete its folder in the dataset first.
set -e
cd "$(dirname "$0")/../.."
export PATH="$HOME/devtools/cmake/bin:$HOME/devtools/mingw64/bin:$HOME/devtools/ninja:$PATH"
export OTARU_MAKE_REFS=1
re="${1:-^fullframe}"
powershell -NoProfile -ExecutionPolicy Bypass -File tools/run-guarded.ps1 -MaxMinutes 600 -MaxMemoryGB 10 \
    -Command "ctest --preset release -R '(${re}).*_ref\$' --output-on-failure"
