#!/bin/sh
# Compile the browser test driver and a separate guest libc.
set -eu
cd "$(dirname "$0")/.."
mkdir -p build
common="-O2 -I. -Ic2mir -sMODULARIZE -sEXPORT_ES6 -sALLOW_TABLE_GROWTH=1 -sALLOW_MEMORY_GROWTH -sMAXIMUM_MEMORY=256MB"
emcc $common browser/tests/driver.c mir.c c2mir/c2mir.c -o build/test.mjs \
  -sSTACK_SIZE=8MB -sEXPORTED_RUNTIME_METHODS=cwrap,FS
emcc $common browser/guest.c '-DGUEST_IMPORTS="tests/imports.h"' -Dguest_import=test_import \
  -sFORCE_FILESYSTEM=1 -sSTACK_SIZE=512KB -sEXPORTED_RUNTIME_METHODS=cwrap -o build/guest.mjs
cp browser/isolated.mjs build/isolated.mjs
