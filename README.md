# Turtle Software

Building blocks for native and browser applications. DrawDo uses Sokol for
native graphics and input. Janet provides development tools and local web
services. Datafriend provides local state and queries, and Littlebear supports
synchronization between clients.

## Library layout

Include library headers directly from the repository root. For example,
`datafriend_db.h` declares `DatafriendDatabase` and `datafriend_get`, and
DrawDo exposes `DrawdoUiRect` in `drawdo_ui.h` and `drawdo_ui_inset` in
`drawdo_ui_components.h`. Component directories hold build recipes, guides,
tests, platform resources and tools. Apps, the MIR fork and external
dependencies keep their own layouts.

| Library files | Role |
| --- | --- |
| `canvas.h`, `canvas.c`, `canvas_renderer.*` | CPU display list, ordered markers and optional Sokol renderer |
| `collaboration.h`, `collaboration.c`, `collaboration_*` | Live documents, version history and plain-text file bindings |
| `containers_*` | Header-only containers |
| `datafriend_*` | Native database, including `datafriend_subscriptions_*` and `datafriend_volume_*` |
| `datafriend_web_*` | Separate browser fork and its protocol adapters |
| `drawdo_*` | UI, native services and platform adapters |
| `filesystem_watch.h`, `filesystem_watch.c` | Native directory notifications |
| `fugue.h`, `fugue.c` | C99 replicated UTF-8 text and replayable updates |
| `genesis.h`, `genesis.c`, `genesis_*` | Runtime, source loading and compilation |
| `littlebear_*` | Reusable server and protocol headers used by `littlebear/server.c` |
| `text.h`, `text.c`, `text_*` | Shaped UTF-8 lines, caret and selection geometry, optional Canvas drawing |

Use the library prefix on files and functions, including both parts of nested
names such as `drawdo_text_buffers_`. Use UpperCamelCase for types, lower_snake_case
for functions and UPPER_SNAKE_CASE for macros. Preserve names imposed by external
interfaces such as JNI and the Genesis program entry points.

## Components

| Directory | Contents |
| --- | --- |
| [canvas/](canvas/README.md) | Drawing and marker ordering, transforms and tests |
| [collaboration/](collaboration/README.md) | Collaborative documents, immutable versions and local files on native Datafriend |
| [filesystem/](filesystem/README.md) | macOS, Linux and Windows notification backends |
| [fugue/](fugue/README.md) | Plain-text CRDT, update format, tests and native benchmarks |
| [genesis/](genesis/README.md) | Embeddable C runtime for Datafriend programs with native MIR reload and nested instances |
| [text/](text/README.md) | Core Text and portable HarfBuzz shaping, Metal and WebGL2 tests |
| [mir/](mir/browser/README.md) | MIR fork with a browser WebAssembly backend, isolated compiled workspaces and differential tests |
| [drawdo/](drawdo/README.md) | C99 canvas, native services and build and reload tools |
| [examples/curves/](examples/curves/README.md) | Mac desktop example with state-preserving reload |
| [third_party/sokol/](third_party/sokol/) | Sokol application, graphics, glue and logging headers |
| `datafriend/` | Native C99 database, queries, identities, and sync client |
| `littlebear/` | Linux io_uring synchronization server |
| `datafriend-web/` | Separate Emscripten/browser fork, including its JavaScript API |
| `janet-utils/` | Reusable HTTP, WebSocket, JSON, and tracing modules from Visualize |
| `containers/` | Shared header-only C containers |
| [third_party/aelmdb/](third_party/aelmdb/README.md) | AELMDB fork with private maps and incremental page storage for WebAssembly |
| `third_party/` | Janet runtime source, Monocypher, xxHash, and browser-fork test dependencies |
| `docs/` | Native API, protocol, storage, and reconciliation documentation |
| `examples/canvas/` | Multiplayer canvas: independent Janet/Datafriend hosts synchronized through external Littlebear |

These are the existing components brought together, not yet an application launcher
or distribution/update system. The native and browser database implementations remain
separate. Browser storage and identities are currently ephemeral; native Datafriend
provides persistent local storage. A general Janet-to-Datafriend binding is not yet
part of these utility modules.

## Try the native example

On macOS run `drawdo/tools/reload --mac` from the repository root. See the
[DrawDo guide](drawdo/README.md) for host tests and platform support.

## Try the browser drawing example

```sh
./examples/canvas/run
```

Strokes, cursors, and presence are native Datafriend records; the example does not
use Datafriend Web. It connects to external Littlebear by default. Follow the
[two-host setup](examples/canvas/README.md#two-independent-local-hosts-one-external-littlebear)
to test full sync between separate local databases. Two tabs on one host exercise
local browser fanout. See [deployment](deploy/README.md) for the external server's
build, release, and rollback procedure.

## Build and check

Native Datafriend requires CMake and a C99 compiler. Its tests also require
libsodium headers for the Littlebear network fixture.

```sh
make -C datafriend test
make -C containers test
```

Littlebear requires Linux, liburing, and libsodium for the server. Its portable tests
also run on macOS with libsodium installed.

```sh
make -C littlebear test
# Linux:
make -C littlebear server
```

Build the bundled Janet runtime and check the utilities:

```sh
make -C third_party/janet
third_party/janet/build/janet janet-utils/tests/run.janet
VISUALIZE_TRACE=1 third_party/janet/build/janet janet-utils/tests/run.janet
```

The browser fork requires Emscripten (originally tested with 6.0.13) and Node.js:

```sh
sh datafriend-web/browser/build.sh
node datafriend-web/browser/smoke.test.mjs
```

Builds go inside their component's ignored `build/` directory. See the component
READMEs for API details and live synchronization checks.

## Source migration

The initial source snapshot includes the working copies from DrawDo, Dinopolis,
and Visualize, including then-uncommitted changes. `SOURCE_PROVENANCE.json`
records base commits and pre-adaptation file hashes; it does not claim those base
commits contain every imported change. Original notices and dependency licenses
remain with their sources. Janet modules retain Visualize's MIT license.

DrawDo and Dinopolis now reference this sibling checkout explicitly. Dinopolis
copies the generated WASM assets into its own static directory. On the original
development machine, Visualize still uses compatibility links for its four Janet
modules and vendored runtime. Those links are not requirements for building Turtle
Software. Shared containers and vendor sources were copied, leaving other
applications' dependencies in place.

The original nested Datafriend/Littlebear Git metadata and source snapshots are
preserved locally under ignored `.migration/`; they are not part of this repository's
history. Existing build caches were retained, but a new build directory is recommended
because CMake caches absolute source paths.
