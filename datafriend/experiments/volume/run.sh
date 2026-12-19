#!/bin/sh
# macOS only. The mount is temporary and serves a new fixture.
set -eu
cd "$(dirname "$0")/../../.."
lab="$PWD/datafriend/experiments/volume"
out="$PWD/build/volume"
test "$(uname -s)" = Darwin
command -v rg >/dev/null
headers=$(node -p "require('node:path').resolve(process.execPath, '../../include/node')")
test -r "$headers/node_api.h" || { echo "Node headers missing in $headers" >&2; exit 1; }
cmake -S datafriend -B "$out" -DDATAFRIEND_TESTS=OFF -DDATAFRIEND_SHARED=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build "$out" --target datafriend --parallel 4
cc -O2 -Wall -Wextra -Werror -bundle -undefined dynamic_lookup -I. -I"$headers" \
  "$lab/fixture.c" "$out/libdatafriend.a" -framework Security -framework CoreFoundation \
  -o "$out/fixture.node"
if [ "${1:-}" != build ]; then
  exec node "$lab/nfs.cjs" "$out/fixture.node"
fi
