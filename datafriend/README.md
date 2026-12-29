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

## Watch changes

Call `df_view_changes(view, &changes)` inside a native watch callback.
This borrows the two sets of changed IDs directly from the result. Iteration
does not allocate or encode a reply. Read the full view on first registration,
including when sharing an existing view, and on reset.

```c
static void changed(void *context, df_view *view) {
  model *m = context;
  df_changes it;
  if (!m->initialized || !df_view_changes(view, &it) || it.reset) {
    rebuild(m, view);
    return;
  }
  uint32_t id;
  while (df_changes_next_entity(&it, &id))
    refresh_or_remove(m, view, id);
  if (it.membership)
    invalidate_order(m);
}
```

`df_changes_next_attribute` iterates changed attribute IDs independently.
Each cursor yields unique IDs in unspecified order, including removals.
The two sequences have no positional correspondence. Finish both before
any nested edits or returning from the callback. The existing
`df_result_changes` encoded interface remains available for bindings.

## Saved queries

Include [datafriend/queries.h](queries.h) and link `datafriend::datafriend`
to interpret saved definitions with a catalog per store. The interpreter is
opt-in. See [Saved queries](queries.md) for the fact vocabulary, subscription
rules, result lifetimes and tests.

## Optional projection

Use `DF_PULL` in the projection slot of a native `df_match` to read an
attribute when present. Required matches still determine membership.
For example, this query returns every task's kind, along with any owner
reference and the owner's name when available.

```c
df_match fields[] = {
    {df_var(0), KIND, df_string_z("task"), true},
    {df_var(0), OWNER, df_var(1), DF_PULL},
    {df_var(1), NAME, df_var(2), DF_PULL}
};
df_query_spec tasks = {fields, 3, false};
```

Use the same spec with `df_query_once` or `df_watch_query`. The result
contains ordinary facts at their original entity and attribute keys.
A missing owner contributes no owner or name fact. A dangling reference
still contributes the owner fact. Watches pick up fields as they appear
and drop unreachable facts when references move.

Include at least one required clause. Project a required fact with `true`
to keep a visible record even when all optional fields are absent.
Use `false` for a required filter without output. Each pull writes a
fresh variable usable only as the subject of other pulls. Paths may be
listed in any order and must start at a fixed entity or required binding.
Pulls count toward the existing 32-clause limit. Both IPC peers must
support pulls to send queries using them. Older queries keep their wire format.

## Reading a store's live view

A query describes which facts to project. A watch keeps that result current.
`df_store_view(store)` borrows the union of the active watch projections on
that store handle. Each key appears once and shares its immutable value with
the projections. Use a watch's own result for membership, order and changes.
One-shot queries never contribute to the union.

```c
df_view *view = df_store_view(store);
df_value value;
df_status status = df_view_get(view, entity, attribute, &value);
if (status == DF_UNKNOWN)
  status = df_store_get_fresh(store, entity, attribute, &value);
```

`DF_OK` returns a borrowed value. `DF_ABSENT` means coverage proves the
field is missing, for example an unrestricted column watch or an optional
field on a matched row. A filtered-out row, a key outside a range and
conflicting projections give `DF_UNKNOWN` unless other evidence resolves
the lookup. Individual query results keep their existing membership semantics.

Enable `df_store_prefer_view(store, true)` to give ordinary `df_store_get`
and text reads the fallback behavior above. The default is off. An explicit
`df_store_get_fresh` always reads the underlying store. A remote watch can
lag until poll, and different watches can reflect different commits.
Use a single query when the whole result must come from one snapshot.

The first request creates the shared index. Positive lookups use a hash
table. Checking a miss or reconciling an updated key can scan the watches.
Removing the last watch covering a key drops it from the index. Retaining
the live view extends its lifetime only. It empties when the store closes.

## Watching a query across namespaces

On desktop, include `datafriend/ipc.h` and use a store from a database or
IPC connection as the anchor. This example uses the `tasks` spec above.

```c
df_namespace_watch *work = df_watch_namespaces(anchor, tasks, (df_namespace_options){0});
if (!work)
    return false;

// Creation delivers the initial results. Poll on subsequent updates.
if (df_namespaces_poll(work) == DF_OK) {
    size_t cursor = 0;
    df_view *tasks_here;
    while ((tasks_here = df_namespaces_next(work, &cursor))) {
        const uint8_t *name;
        size_t length;
        df_view_namespace(tasks_here, &name, &length);
        show_tasks(name, length, tasks_here);
    }
}

// When the consumer goes away, before closing the stores.
df_namespaces_remove(&work);
```

The group owns a copy of the query and runs it independently in each
readable namespace, including the anchor. Joins stay within one namespace.
Iteration skips empty views and preserves origin, so entity 2 in two stores
can produce two results. Start a fresh cursor after a poll. Views are
borrowed and can change on ordinary store edits or polls.

Use `options.include(context, name)` to narrow the readable set before
opening stores. Use `options.changed(context, work)` to process the initial
results and subsequent changes once per poll. Membership changes also
trigger this callback. Keep the context alive until removal.

Polling enumerates the current readable names, installs and removes ordinary
watches, then polls each included remote store. Existing store handles and
identical queries are reused. The anchor must remain readable. A failed
poll returns `DF_ERROR` and clears the group until the next successful poll.
Each store has its own revision. A poll does not freeze a common revision
across stores. Revocation removes a view from the group on the next poll
and cannot recall previously delivered bytes.

## Source layout

Implementation files, platform bridges, and headers live directly in this directory.
CMake keeps public includes spelled `datafriend/db.h` and `datafriend/network.h`.

| Path | Responsibility |
| --- | --- |
| `db.h`, `db.c` | Native values, query watches, direct reads and store options |
| `c_api.h`, `core.h` | C store operations, retained results, borrowed reads and sync hooks |
| `network.h`, `identity.h` | C network and secure owner identity APIs |
| `engine.c` | Store lifetime, transactions, edit publication and C wire dispatch |
| `queries.h`, `queries.c` | Saved definitions, shared result subscriptions and inspection |
| `query.c` | AEV/AVE updates, query compilation/evaluation and dependency routing |
| `radix.h`, `radix_edit.h` | Attribute namespace directories, radix traversal and copy-on-write paths |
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
and results share them. Each store has four in-memory attribute roots.
The top two bits select a root and the remaining bits identify a column.
A column holds both the entity-to-box tree and the reverse tree keyed by
the full 64-bit value hash. Equal hashes still require full value equality.
A singleton stores its ID directly. Larger groups use an ID tree.

The radix trees read five bits at a time starting at the low end. Sparse
nodes pack entries behind a bitmap and dense nodes use direct indexing.
Each tree maintains its count. Enumeration order is unspecified. Retaining
a directory or sharing a column protects its contents through copy-on-write.
These references are local to the store thread. Replicas still exchange
facts using the original full keys. No on-disk conversion is needed.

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

## Member records

Build the native client with `-DDATAFRIEND_MEMBER_IDS=ON` to store and
synchronize individual members of declared `df_many` attributes. This mode
requires a fresh database directory and a matching Littlebear
`server-members` endpoint. The default build continues to use the original
database format and LBS6. Each build refuses the other database format.

Configure the same attribute IDs, types and cardinalities on every peer
before syncing. Integer and reference sets still appear as one value in
reads, edits, queries and logical exports. Local policy controls whether a
set is published. See [the record format](../docs/datafriend-network.md#member-records)
for limits and the distinction between local edit cost and delta size.

Run `member_cost` in the CMake test build to compare single-member edits,
delta encoding, and application on a second store. It prints CPU time in
microseconds and the number of bytes in each delta before transport framing.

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
Predicate routes still use `ct_map` and the full numeric attribute key.
Queries can subscribe before an attribute has appeared. Unknown IDs
survive edits, enumeration, export/import, persistence, and synchronization.

### Choosing an attribute accessor

Prefer the checked form whenever the declaration is available. Include
`datafriend/spaces.h` and pass the declaration itself, for example
`df_set_checked(&edit, 1, &count, df_int(37))`. It validates the declaration
and checks the value's type and cardinality immediately. Use the plain form
for numeric keys supplied by a framework or discovered at runtime. Both
forms enforce the store's policy when committing an edit.

| Operation | Declaration (`&count`) | Numeric key (`CountId`) |
| --- | --- | --- |
| Set | `df_set_checked` | `df_set` |
| Unset | `df_unset_checked` | `df_unset` |
| Set a producer output | `df_producer_set_checked` | `df_producer_set` |
| Read a query view | `df_view_get_checked` | `df_view_get` |
| Read the store | `df_store_get_checked` | `df_store_get` |
| Bypass the preferred view | `df_store_get_fresh_checked` | `df_store_get_fresh` |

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

### Attribute policy in scoped stores

Each scoped store has one set of attribute IDs. An attribute is an entity.
Its type, lifetime and distribution are persistent local integer facts on
that entity. Include `spaces.h` and install metadata with the initial data.

```c
static const df_attribute count = {
  .id=4200, .type=df_integer_value, .lifetime=df_persistent, .distribution=df_local
};
df_edit edit = {0};
df_declare_attribute(&edit, &count);
df_set_checked(&edit, 1, &count, df_int(37));
df_status result = df_edit_apply(store, &edit);
df_edit_free(&edit);
```

Here `(1,4200)` is the value and `(4200,DF_ATTRIBUTE_LIFETIME)` is its
lifetime. The other keys are `DF_ATTRIBUTE_TYPE` and `DF_ATTRIBUTE_DISTRIBUTION`.
Reserve all three metadata keys. `df_declare_attribute` explicitly writes all
three facts, defaulting to persistent and local. To preserve later edits,
declare once. A typed reference alone binds a key without installing policy.

Use an ordinary edit to set a metadata fact. The engine plans all affected
values with the final policy, validates types and size limits and commits the
column move and metadata together. Invalid edits leave the previous policy
intact. Set policy explicitly instead of removing the metadata. The cache
is rebuilt at open. The first metadata write upgrades the database codec,
so back up before upgrading and update all clients together.

Published durable values participate in synchronization. Changing back to
local withdraws the records but cannot revoke previously delivered copies.
Published transient values use presence in multi-namespace databases. Set up
the same policies at each peer before syncing. Metadata is always local.

Standalone databases opt into this model with `df_store_open_scoped`.
Conversion refuses existing facts with either high bit set. Undeclared wire keys retain their storage prefixes. A typed field can name a
store explicitly for joined reads. Its owner declares policy in that store.

| Attribute | Reopens with store | Exported and synchronized |
| --- | --- | --- |
| `DF_SHARED \| id` or plain 30-bit ID | Yes | Yes |
| `DF_LOCAL \| id` | Yes | No |
| `DF_TRANSIENT \| id` | No | No |
| `DF_PRESENCE \| id` | No | Live only, by opt-in |

The encoded value limit follows the attribute's distribution, even when
the store is offline. `DF_LOCAL` and `DF_TRANSIENT` accept up to
`DF_LOCAL_VALUE_MAX` (16 MiB minus one byte). Shared, presence and
unscoped attributes keep `DF_PUBLISHED_VALUE_MAX` (65,527 bytes).
Subtract five bytes for the type tag and length of text or binary data.
The presence image limit below also applies. Upgrade all readers before
writing larger local values. Older builds reject those records on open.

Standalone scoped stores reserve presence for multi-namespace databases.
The local table shares a transaction with the shared facts, but has no role
in reconciliation, fingerprints or the network journal. `df_revision` tracks
shared commits in a scoped store. Use a watch for local changes. Transient
writes on existing entities skip the write transaction. Reserving entity IDs
still persists the counter. Entity deletion through the edit API clears all
classes. Durable sync and imports can only replace shared facts.

Call `df_network_enable_presence` before attaching any channels on a compatible
relay. Only a published store sends presence. The complete encoded image must
fit in 64 KiB. Oversized edits fail atomically. Remote images replace only the
presence namespace and expire if refreshes stop. Keep pumping the network to
process expiry, even during reconnects. See the [wire format](../docs/datafriend-network.md).

The disk codec is `datafriend/4;xor64;ea32;fact-v1`. Known v3 numeric fact stores
upgrade their metadata on open without rewriting fact keys or values. Older
engines cannot reopen an upgraded directory. The binary binding API is version 2;
entity export envelopes use codec 2 with numerically sorted uint32 attributes.
Native and binding format checks are independent of application vocabulary.

Networking uses LBS6, with no semantic schema fingerprint. Updated native clients
and the Littlebear server must be rolled out together; LBS5 is rejected. Signing,
namespace ownership, challenge/sequence validation, and replay protection remain
in force. The separate `datafriend-web` fork is not migrated by this change.
