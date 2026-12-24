#!/bin/sh
# Build the generator locally. Nothing is installed on the system.
set -eu
cd "$(dirname "$0")/../.."
mkdir -p build
cd build
if [ ! -f csmith.tar.gz ]; then
  curl -fsSL https://codeload.github.com/csmith-project/csmith/tar.gz/refs/tags/csmith-2.3.0 -o csmith.tar.gz
fi
echo '9d024a6b202f6a1b9e01351218a85888c06b67b837fe4c6f8ef5bd522fae098c  csmith.tar.gz' | shasum -a 256 -c
tar xzf csmith.tar.gz
src=csmith-csmith-2.3.0
# Clang rejects the out-of-range enum cast in this bitset size.
sed 's/bitset<MAX_FILTER_KIND_SIZE>/bitset<fDFS + 1>/' "$src/src/Filter.h" > Filter.h
cp Filter.h "$src/src/Filter.h"
cmake -S "$src" -B obj -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DCMAKE_INSTALL_PREFIX="$PWD/install" -DCMAKE_BUILD_TYPE=Release
cmake --build obj -j 6 --target install
