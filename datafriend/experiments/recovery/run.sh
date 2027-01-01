#!/bin/sh
# Experiment only. Patch a private copy and keep the production store unchanged.
set -eu
cd "$(dirname "$0")/../../.."
lab="$PWD/datafriend/experiments/recovery"
out="$PWD/build/recovery"
mkdir -p "$out"
cp datafriend_engine.c "$out/datafriend_engine.c"
(cd "$out" && patch -s -p0 < "$lab/prototype.patch")
vendor="$PWD/third_party/aelmdb/src"
flags="-O3 -g"
if [ "${1:-}" = check ]; then
  flags="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"
fi
cc -std=gnu11 -DMDB_HASH_SIZE=8 -DMDB_USE_POSIX_MUTEX=1 -DMDB_USE_ROBUST=0 -O3 \
  -c "$vendor/mdb.c" -o "$out/mdb.o"
cc -O3 -c "$vendor/midl.c" -o "$out/midl.o"
cc -std=c11 $flags -DMDB_HASH_SIZE=8 -I"$lab" -I"$out" -I. -Ithird_party/xxhash \
  -I"$vendor" -Wall -Wextra -Werror "$lab/bench.c" datafriend_db.c datafriend_query.c \
  datafriend_flush.c datafriend_range.c datafriend_result.c datafriend_sync.c datafriend_memory.c \
  "$out/mdb.o" "$out/midl.o" -o "$out/bench"
"$out/bench" "$@"
