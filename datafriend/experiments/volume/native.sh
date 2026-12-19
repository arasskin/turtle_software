#!/bin/sh
# Standalone macOS 27 probes. No extension registration or actual mounts.
set -eu
cd "$(dirname "$0")/../../.."
lab="$PWD/datafriend/experiments/volume"
out="$PWD/build/volume"
cmake -S datafriend -B "$out" -DDATAFRIEND_TESTS=OFF -DDATAFRIEND_SHARED=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build "$out" --target datafriend --parallel 4
for f in query fskit; do
  clang -O2 -Wall -Wextra -Werror -I. -fobjc-arc "$lab/$f.m" "$out/libdatafriend.a" \
    -framework Foundation -framework Security -framework FSKit -o "$out/$f"
done
"$out/fskit"
query() { printf '%s\n' "$1" | "$out/query"; }
expect() {
  result=$(query "$1")
  if [ "$result" != "$2" ]; then echo "Unexpected result for $1 => $result" >&2; exit 1; fi
}
reject() {
  status=0
  query "$1" 2>/dev/null || status=$?
  if [ "$status" != 2 ]; then echo "Expected query rejection for $1" >&2; exit 1; fi
}
expect 'df_match rows[] = {
  {df_var(0), DF_LOCAL | TITLE, df_const(df_string_z("Layout\n")), false},
  {df_var(0), DF_LOCAL | SOURCE, df_var(1), true},
};' '[{"attribute":"source","entity":42,"value":"int x = 1;\n"}]'
expect '{df_id(0), POINTER_X, df_var(0), true}' '[{"attribute":"pointer_x","entity":0,"value":100}]'
expect '{df_var(0), DF_LOCAL | TITLE, df_var(1), true}' '[{"attribute":"title","entity":42,"value":"Layout\n"}]'
expect '{df_id(43), DF_LOCAL | TITLE, df_var(1), true}' '[]'
expect '{df_id(43), DF_LOCAL | TITLE, df_var(0), false},
        {df_id(42), DF_LOCAL | SOURCE, df_var(1), true}' '[]'
reject '{df_var(0), DF_LOCAL | PRIVATE, df_var(1), false},
        {df_var(0), DF_LOCAL | TITLE, df_var(2), true}'
reject '{df_var(0), DF_LOCAL | SOURCE, df_var(64), true}'
reject '{df_var(0), POINTER_X, df_var(1), true}; arbitrary_code()'
reject '{df_var(0), SAMPLE_GRANT, df_var(1), true}'
reject '{df_id(0), POINTER_X, df_const(df_int(100)), false}'
echo 'Query tests passed for joins, projections, hidden attributes, hidden entities and malformed input.'
