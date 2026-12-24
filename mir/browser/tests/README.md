# Browser compiler tests

Run from the `mir` directory with Node 22+, Chrome, Emscripten 6.0.13 and
its wasm-enabled Clang. Csmith also needs CMake, a C++ compiler and curl.
Use trusted fixtures. See the [runtime limits](../README.md#limits).

```sh
mkdir -p build
cp browser/package*.json build/
npm ci --prefix build --ignore-scripts --no-audit --no-fund
export CHROME="$(command -v google-chrome)"  # Linux
# On macOS set CHROME='/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'
export WASM_CLANG="$EMSDK/upstream/bin/clang"
sh browser/build.sh
node browser/tests/run.mjs regression
node browser/tests/run.mjs upstream --baseline
node browser/tests/run.mjs abi
sh browser/tests/csmith.sh
COUNT=32 node browser/tests/run.mjs csmith
COUNT=100000 node browser/tests/run.mjs bounded
```

Each execution starts with fresh compiler state. Compiled cases receive an
independent guest runtime. Chrome workers compare the full 32-bit result and
stdout, then check any expected exit code (low byte), stdout and stderr.
Workers that time out are replaced. Use `JOBS`, `TIMEOUT_MS`, `VERBOSE=1`
and a regular expression in `FILTER` to investigate individual failures.

## Reading the results

* **regression** runs 16 controls including old-style function pointers,
  integer literal widths, bitfield initialization, callbacks, and diagnostics.
  The isolation test loads the same image twice, checks memory and table
  identities, mutates one guest, then runs the other after closing MIR.
* **upstream** checks 1,123 fixtures. The raw suite returns nonzero for
  known failures. With `--baseline` it requires the full count and an exact
  match to [known.json](known.json) for every non-pass category. Review
  fixture changes before editing this list. **legacy** runs just the 656
  unmodified GCC cases.
* **abi** compares six fixtures with Clang targeting wasm32. Three process
  results and two printed outputs differ from their native expectations.
  All five agree across the three wasm32 engines. The sixth fixture asserts
  64-bit layouts, and all three engines must abort.
* **csmith** uses a checksum-verified Csmith 2.3.0 source archive. It
  compares each program's full checksum against freestanding Clang at -O1.
  Generated loops can time out. **csmith-no-jumps** restricts generation.
* **bounded** generates a separate deterministic C function for each seed
  with bounded loops, branches, integer conversions, pointers and array
  updates. Each batch of up to 64 functions shares one translation unit.
  Each function emits a distinct eight-character checksum field. The harness
  checks complete output from the interpreter, emitter and Clang. The local
  100,000-seed run passed all 1,563 batches. This count is independent of
  the Csmith sample.

| Raw upstream outcome | Count |
| --- | ---: |
| Execution pass | 1,016 |
| Expected rejection | 32 |
| Unsupported emitter feature | 38 |
| Skipped by fixture mode, platform, module count or missing entry point | 16 |
| Frontend error | 12 |
| Missing header or main | 3 |
| Native expectations checked separately in abi | 6 |

Reports and incremental JSON lines go to `build/<mode>/report.json` and
`report.jsonl`. Filtered runs use `filtered.json`. Generated failures save
C source alongside the report. Inspect `divergent` for mismatched seed
numbers and replay a single case with `SEED=123 COUNT=1 node browser/tests/run.mjs bounded`.
Use the original range to reproduce a batch-dependent issue.

[CI](../../../.github/workflows/mir.yml) runs 1,024 bounded seeds on changed
paths and 100,000 on scheduled and manual runs. Nightly runs rotate the
starting seed. A manual run starts at one.
