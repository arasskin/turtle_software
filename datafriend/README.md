# Datafriend

Datafriend is a C99 store for local applications. It was extracted from the DrawDo workspace.
It owns local facts, query indexes,
shared live results, reconciliation state and owner identities. Local edits block
until affected results and native watches are published; disk flushing is asynchronous by default.
The Sokol demo exercises local storage, queries and signed document sync through
the native nonblocking TCP client. Language bindings are maintained by their applications.

## Execution and subscriptions

Datafriend executes directly in the application's serialized calling context.
There is no private engine thread, job queue or future per call. Edits commit and
update affected live results before returning; callers then dispatch their UI
notifications. Serialize all engine calls, result reads, network imports and
close operations. Network I/O may run asynchronously, but its received updates
must enter through that same application context. The disk-flush worker only
syncs the file descriptor and never touches queries, indexes or result maps.

Native applications use [`datafriend/db.h`](db.h): typed
store/result handles, numeric query clauses, atomic edit batches and watches.
Watches dispatch automatically after both local commits and remote imports.
See the [C API guide](../docs/datafriend-c-api.md) for examples and ownership rules.

`df_call` remains a compatibility interface. The
application's `datafriend_ui.c` now only adds profiling, error presentation and
text-buffer conversion; it no longer encodes database requests or owns watches.

## Source layout

Implementation files, platform bridges, and headers live directly in this directory.
CMake keeps public includes spelled `datafriend/db.h` and `datafriend/network.h`.

| Path | Responsibility |
| --- | --- |
| `db.h`, `db.c` | Native values, query watches, direct reads and store options |
| `c_api.h`, `core.h` | C store operations, retained results, borrowed reads and sync hooks |
| `network.h`, `identity.h` | C network and secure owner identity APIs |
| `engine.c` | Store lifetime, transactions, edit publication and C wire dispatch |
| `query.c` | AEV/AVE indexes, query compilation/evaluation and dependency routing |
| `range.c` | Shared numeric indexes and absolute and relative range watches |
| `result.c` | Retained result lifetime, direct reads and ordered enumeration |
| `sync.c` | AELMDB snapshots, reconciliation, staged transfers and delta validation |
| `network.c` | Nonblocking sockets, protocol state, scheduling and reconnect |
| `flush.c` | Pthread worker for coalesced disk flushes |
| `identity.c` | Private signing state and validated owner-write signing |
| `common.h`, `store.h` | Internal codecs, dense maps, ownership and module contracts |
| `memory.c` | Allocation-failure injection, compiled only in test builds |
| `keystore.c`, `IdentityStore.java`, `keychain.c` | Android Keystore/JNI and Apple Keychain identity storage |
| `vendor_*.c` | CocoaPods compilation bridges for upstream C dependencies |
| `tests/attributes.h` | Test-only vocabulary; production accepts arbitrary numeric attributes |
| `tests/` | Direct C, engine, flush, identity, allocator and reconciliation correctness |

The core does not depend on an app, renderer, C++ runtime or benchmark worktree.
AELMDB and Monocypher compile as explicit C dependency targets. Reconciliation
uses `littlebear/reconcile.h`; no copied fact tree is built for a sync.
Applications and tests call the same C APIs directly. There is no separate
ownership, exception, networking or container facade.

The engine coordinates storage, query evaluation, results and sync. Values have
one allocation containing their reference count, cached hash and bytes. Indexes
and results share them. Maps have dense 16-byte entries and 32-bit bucket
positions, with backward-shift deletion. Attribute columns use a dense map keyed by opaque uint32 IDs, so gaps in
attribute IDs do not allocate empty columns.
Queries use general attribute, fixed-entity and literal-predicate routes.
A join following an entity reference from a fixed subject watches the
resolved entity and attribute, even if that fact is missing. Changing
the reference moves the watch to the new target. Unrooted variables keep
general routes. Each query tracks its direct subscribers, so publication
visits only affected queries and their subscribers. Failed precommit edits
rebuild the existing live handles from committed storage, or poison reads if
recovery itself fails.

On scoped stores, `df_local_batch_begin` and `df_local_batch_end` group
local writes to existing entities into one AELMDB transaction. Each edit
still updates queries and delivers callbacks immediately. Shared writes,
ID allocation and explicit flushes commit any pending local changes first.
A storage failure restores the last committed local values and resets
live views. Transient facts remain in memory. Keep batches on the calling
thread and end them before yielding control.

`df_view_get` borrows encoded value bytes until mutation or release of the view.
Retained box handles keep their bytes independently. Copy borrowed bytes when
keeping a plain value across edits. The C network driver calls internal store
functions directly.

`IdentityStore.java` is the Android Keystore bridge invoked by `keystore.c` through
JNI. It encrypts the Ed25519 seed using a Keystore AES-GCM key and stores the
ciphertext in private, non-backed-up app storage. Android apps compile this file
and call `dev.drawdo.datafriend.IdentityStore.install(context)` before opening
a persistent identity. Apple uses `keychain.c`; neither bridge is built on Linux.

CocoaPods compiles the small vendor adapter files because it collects sources
beneath its pod root. CMake compiles the original vendor C files directly.

See the [network contract](../docs/datafriend-network.md),
[C ABI contract](../docs/datafriend-native.md), and [source notices](NOTICE.md).

## Build and check

This component builds with the sibling `containers/`, `littlebear/`, and
`third_party/` directories included in Turtle Software. Commands below run from
the repository root. Applications own their attribute enums; the engine has no
attribute dictionary or schema generator.

```sh
make -C datafriend native
# Library only
cmake -S datafriend -B datafriend/build/c-only -DDATAFRIEND_TESTS=OFF
cmake --build datafriend/build/c-only
make -C datafriend test
# Linux ASan/UBSan:
make -C datafriend sanitize
```

The C99 tests use independent reference models and pthreads for concurrency
fixtures. `tests/test_support.h` contains test data and wire-packet builders.

`BUILD=build/native` and `JOBS=2` are configurable. Direct CMake:

```sh
cmake -S datafriend -B datafriend/build/native -DCMAKE_BUILD_TYPE=Release
cmake --build datafriend/build/native -j 4
ctest --test-dir datafriend/build/native --output-on-failure
```

Set `DATAFRIEND_TESTS=OFF` for library-only builds. The target
`datafriend::datafriend` supplies public includes; the shared library remains
`libdatafriend`. Numeric wire bindings use `df_api_version() == 2`. `Datafriend.podspec` packages Apple
clients. Historical performance experiments remain in the original DrawDo workspace.

CMake defaults to a shared library. The iOS Sokol client sets
`DATAFRIEND_SHARED=OFF` for static linkage and selects `MDB_USE_POSIX_SEM=1` for
AELMDB, since iOS does not support its Darwin-default System V semaphore path.
The CocoaPods integration selects the same semaphore backend.


The native network client is `datafriend/network.h`: attach owner/replica stores,
then call `df_network_pump()` on the application thread. It detects local edits by revision,
handles signed writes and server-initiated reconciliation, and dispatches query watches after remote commits. The compatibility subscription
API also supports an explicit changed-ID callback. `datafriend/identity.h` provides the secure native
owner identity. See [API and protocol](../docs/datafriend-network.md).

`build/native/transport_test HOST PORT` exercises the production TCP server with
ephemeral identities and synthetic data. It is separate from CTest because it
requires a running endpoint. The app-level CRDT is intentionally outside this library.

## Shared containers and dynamic channels

The live C implementation uses the header-only primitives in
[`../containers/`](../containers/README.md): dense integer maps, growable storage
and byte buffers. Protocol codecs, query routing and value ownership stay in
Datafriend. Allocator model tests call the shared C tree and pool directly.

`df_network_push` and `df_network_subscribe` can append channels at runtime,
including during a publication callback. Storage grows geometrically and channel
IDs remain stable across growth and reconnect. The network pump rotates its
starting channel to avoid repeatedly favoring low IDs when the budget expires.
There is no 64-channel cap. Allocation and the nonzero 32-bit channel ID space
bound growth. Calls remain serialized on the application thread; callbacks must
not recursively pump or destroy the network. Detach runs outside pump/callbacks; it releases a store without reconnecting other
channels. Attached stores and signing identities must outlive their attachment.

`channel_test HOST PORT` exercises 140 channels against the real server, including
native-watch growth, failed allocation/retry, late updates, reconnect and
middle/in-flight detachment. `db_test` covers the direct C interface, rollback,
ID allocation, snapshots, watch mutation, joins and allocation failures.

## Application-owned attributes

By default, attributes are opaque nonzero `uint32_t` IDs, including `UINT32_MAX`. Zero is
reserved for optional fields such as no sort key. Names, enums, value meanings,
and application migrations belong to clients. Preserve IDs across app versions.
Columns and predicate routing use the shared `ct_map` dense map, keyed by numeric
attribute; queries can subscribe before an attribute has appeared. Unknown IDs
survive edits, enumeration, export/import, persistence, and synchronization.

### Multiple namespaces

Use `df_database_open` and `df_namespace_open` to keep multiple scoped stores
in one AELMDB environment. All namespaces share three trees and a single writer.
Each has its own queries, watches, entity IDs and sync stream.
See [the C API guide](../docs/datafriend-c-api.md#multiple-namespaces-in-one-directory)
for the directory format and ownership rules.

### Local worker processes

The [desktop worker API](../docs/datafriend-c-api.md#local-worker-processes)
supports two kinds of Unix socket connection. Trusted workers attached with
`df_host_attach` map the whole immutable arena and can write at most one
namespace. Use `df_host_attach_restricted` for a namespace allowlist. The
host checks each request and sends the selected values inline. Both kinds
of worker maintain local view maps and receive changes on edit or poll.

[GenesisDF](volume/README.md) exposes an application's authorized
namespaces as files on macOS.

### Scoped stores

Call `df_store_open_scoped` once to opt a database into attribute storage
classes. The directory remembers this on ordinary opens. Conversion refuses
existing facts with either high bit set. Keep all clients of a namespace on
the same attribute convention. The server receives ordinary shared facts.

| Attribute | Reopens with store | Exported and synchronized |
| --- | --- | --- |
| `DF_SHARED \| id` or plain 30-bit ID | Yes | Yes |
| `DF_LOCAL \| id` | Yes | No |
| `DF_TRANSIENT \| id` | No | No |

The remaining scope (both bits set) is reserved. The full ID is the query
key. All classes can participate in a single watch and a single atomic edit.
The local table shares a transaction with the shared facts, but has no role
in reconciliation, fingerprints or the network journal. `df_revision` tracks
shared commits in a scoped store. Use a watch for local changes. Transient
writes on existing entities skip the write transaction. Reserving entity IDs
still persists the counter. Entity deletion through the edit API clears all
classes. Incoming sync and imports can only replace shared facts.

The disk codec is `datafriend/4;xor64;ea32;fact-v1`. Known v3 numeric fact stores
upgrade their metadata on open without rewriting fact keys or values. Older
engines cannot reopen an upgraded directory. The binary binding API is version 2;
entity export envelopes use codec 2 with numerically sorted uint32 attributes.
Native and binding format checks are independent of application vocabulary.

Networking uses LBS6, with no semantic schema fingerprint. Updated native clients
and the Littlebear server must be rolled out together; LBS5 is rejected. Signing,
namespace ownership, challenge/sequence validation, and replay protection remain
in force. The separate `datafriend-web` fork is not migrated by this change.
