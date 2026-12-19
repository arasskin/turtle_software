#!/bin/sh
# macOS arm64. Build both variants from exactly the current checkout.
set -eu
cd "$(dirname "$0")/../../.."
lab="$PWD/datafriend/experiments/mapped-values"
out="$PWD/build/mapped-values"
mkdir -p "$out"
vendor="$PWD/third_party/aelmdb/src"
flags="-O3 -g"
if [ "${1:-}" = check ]; then
  flags="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -DDATAFRIEND_TESTING"
fi
inc="-DMDB_HASH_SIZE=8 -I$vendor -I$PWD/third_party/xxhash -I$PWD/littlebear -I$PWD/datafriend -I$PWD"
for variant in boxed mapped; do
  src="$out/$variant-src"
  mkdir -p "$src"
  cp datafriend/*.c datafriend/*.h "$src"
  mode=""
  if [ "$variant" = mapped ]; then
    (cd "$src" && patch -s -p0 < "$lab/prototype.patch")
    mode=-DMAPPED
  fi
  cc -std=gnu11 -O3 -g $mode $inc -DMDB_USE_POSIX_MUTEX=1 -DMDB_USE_ROBUST=0 \
    -c "$lab/pages.c" -o "$out/$variant-pages.o"
  cc -std=gnu11 -O3 -g -I"$vendor" -c "$vendor/midl.c" -o "$out/midl.o"
  cc -std=c99 $flags $mode -I"$src" $inc -Wall -Wextra -Werror \
    "$lab/bench.c" "$src/db.c" "$src/engine.c" "$src/flush.c" "$src/query.c" \
    "$src/range.c" "$src/sync.c" "$src/result.c" "$src/memory.c" \
    "$out/$variant-pages.o" "$out/midl.o" -o "$out/$variant"
done
if [ "${1:-}" = check ]; then
  "$out/boxed" stress
  "$out/mapped" stress
elif [ "${1:-}" != build ]; then
  for payload in ${SIZES:-0 64 256 1024 4096}; do
    for variant in boxed mapped mapped boxed boxed mapped; do
      "$out/$variant" "$payload"
    done
  done
fi
