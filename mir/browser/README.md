# MIR to WebAssembly

This fork lets a browser compile C to MIR, then emit a WebAssembly binary
and instantiate it in a private workspace runtime. Desktop MIR retains its
native backends. See the [test guide](tests/README.md) for a standalone build
and [the CI workflow](../../.github/workflows/mir.yml) for automated checks.

## Source

The base is [Turmeric MIR at dc4be671](https://github.com/turmeric-lang/mir/tree/dc4be671d47db36195622093f78a74c812390144),
including the C frontend, wasm32 ABI and interpreter. The original
[license](../LICENSE) and per-file notices apply. The source archive from
`https://codeload.github.com/turmeric-lang/mir/tar.gz/dc4be671d47db36195622093f78a74c812390144`
has SHA-256 `725c20df8cb1c15eaea7bc906b5ea9eb58fcf8ca7c6dabd89781d52cd25b19cc`.
The import omits upstream CI configuration and the optional benchmark
recording `c-benchmarks/jfk_1963_0626_berliner.wav`.

Our changes include [the emitter](../mir-gen-wasm.c), this browser runtime
and tests, and [frontend fixes](../c2mir/c2mir.c) for calls without a
prototype, decimal integer types and partially initialized bitfields.
The browser adapter handles binary64 C2MIR long doubles in formatted output.

## Execution model

1. The host builds C2MIR and MIR with Emscripten. It includes
   [compiler.h](compiler.h) once, links one MIR module and chooses a function
   as the entry point. [driver.c](tests/driver.c) is a complete example.
2. `_emit_program()` emits typed functions, ordinary control flow, a bounded
   1 MiB stack, function slots and a layout descriptor. Inspect diagnostics
   when emission returns zero. Compiled mode has no interpreter fallback.
3. [prepare](isolated.mjs) compiles the program and instantiates a fresh
   [guest runtime](guest.c) with its own libc, memory and callback table.
   Only the compiled guest runtime code is cached. Host bindings resolve by
   name through the application's import list. The program imports only
   the guest memory and a new program table.
4. After checking the build is still current, call `activate(compiler, install)`
   synchronously. This copies just the linked data sections at their original
   wasm32 offsets. Static state, data pointers and callback indices survive.
   The compiler can release the MIR context before the first compiled call.

The loader reserves an address span in guest memory to preserve absolute
pointers. It rejects images overlapping the runtime or ending above 128 MiB.
The test guest can grow to 256 MiB. A portable artifact needs the emitted
bytes, layout, data snapshot and compatible guest bindings.

## Limits

Use trusted fixtures. The compiled workspace cannot write through its memory
or table into the compiler. The interpreter still executes inside the compiler
instance, and promotion does not migrate arbitrary interpreter heap allocations.
The host still supplies imports and controls scheduling. This prototype does
not sandbox the entire compile, link and execution pipeline for public uploads.

Examples of unsupported MIR include label-address relocations, some overflow
and tail-call operations, multiple results, raw variadic calls and extended
precision operations. The [baseline](tests/known.json) names affected fixtures.
The browser frontend lowers supported C variadic calls to the wasm32 argument
buffer convention. The standalone host supplies only a subset of libc.
