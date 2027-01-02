# Datafriend

Datafriend is a C99 database for local applications. It was extracted from the DrawDo workspace.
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

Native applications use [`datafriend_db.h`](../datafriend_db.h): typed
database/result handles, numeric query clauses, atomic edit batches and watches.
Watches dispatch automatically after both local commits and remote imports.
See the [C API guide](../docs/datafriend-c-api.md) for examples and ownership rules.

`datafriend_call` remains a compatibility interface. The
application's `datafriend_ui.c` now only adds profiling, error presentation and
text-buffer conversion; it no longer encodes database requests or owns watches.

## Watch changes

Call `datafriend_view_changes(view, &changes)` inside a native watch callback.
This borrows the two sets of changed IDs directly from the result. Iteration
does not allocate or encode a reply. Read the full view on first registration,
including when sharing an existing view, and on reset.

```c
static void changed(void *context, DatafriendView *view) {
  model *m = context;
  DatafriendChanges it;
  if (!m->initialized || !datafriend_view_changes(view, &it) || it.reset) {
    rebuild(m, view);
    return;
  }
  uint32_t id;
  while (datafriend_changes_next_entity(&it, &id))
    refresh_or_remove(m, view, id);
  if (it.membership)
    invalidate_order(m);
}
```

`datafriend_changes_next_attribute` iterates changed attribute IDs independently.
Each cursor yields unique IDs in unspecified order, including removals.
The two sequences have no positional correspondence. Finish both before
any nested edits or returning from the callback. The existing
`datafriend_result_changes` encoded interface remains available for bindings.

## Saved queries

Include [datafriend_queries.h](../datafriend_queries.h) and link `datafriend::datafriend`
to interpret saved definitions with a catalog per database. The interpreter is
opt-in. See [Saved queries](queries.md) for the fact vocabulary, subscription
rules, result lifetimes and tests.

## Optional projection

Use `DF_PULL` in the projection slot of a native `DatafriendMatch` to read an
attribute when present. Required matches still determine membership.
For example, this query returns every task's kind, along with any owner
reference and the owner's name when available.

```c
DatafriendMatch fields[] = {
    {datafriend_var(0), KIND, datafriend_string_z("task"), true},
    {datafriend_var(0), OWNER, datafriend_var(1), DF_PULL},
    {datafriend_var(1), NAME, datafriend_var(2), DF_PULL}
};
DatafriendQuerySpec tasks = {fields, 3, false};
```

Use the same spec with `datafriend_query_once` or `datafriend_watch_query`. The result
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

## Querying a read-only array

`datafriend_relation_query_once` applies a native `DatafriendQuerySpec` to
a borrowed array. It needs no open database. Rows have dense IDs starting
at zero. The getter returns `DF_ABSENT` for missing fields and `DF_ERROR`
to fail the whole query. A value may borrow a buffer until the next call.
Keep the relation stable until the query finishes.

```c
enum { Name = 1 };
static DatafriendStatus get_name(const void *context, uint32_t row, uint32_t field,
                                 DatafriendValue *out) {
  const char *const *names = context;
  if (field != Name) return DF_ABSENT;
  *out = datafriend_string_z(names[row]);
  return DF_OK;
}

static DatafriendView *names_view(const char *const *names, uint32_t count) {
  DatafriendRelation rows = {.context = names, .count = count, .get = get_name};
  DatafriendMatch name = {datafriend_var(0), Name, datafriend_var(1), true};
  return datafriend_relation_query_once(rows, (DatafriendQuerySpec){&name, 1, false});
}
```

The caller releases the returned snapshot with `datafriend_view_release`.
NULL indicates failure. No matches yields an empty view. To use `.all = true`,
supply `attributes` and `attribute_count` listing the available fields.

The native planner and evaluator handle bindings, joins within the array,
set membership, projections and optional pulls. Bound row IDs read directly.
Unbound subjects scan the array, so joining multiple unbound subjects can be
expensive. Only the result survives the call. No indexes, watches or durable
facts are installed. To refresh, query again when the source changes.

## Reading a database's live view

A query describes which facts to project. A watch keeps that result current.
`datafriend_database_view(ns)` borrows the union of the active watch projections on
that database handle. Each key appears once and shares its immutable value with
the projections. Use a watch's own result for membership, order and changes.
One-shot queries never contribute to the union.

```c
DatafriendView *view = datafriend_database_view(ns);
DatafriendValue value;
DatafriendStatus status = datafriend_view_get(view, entity, attribute, &value);
if (status == DF_UNKNOWN)
  status = datafriend_get_fresh(ns, entity, attribute, &value);
```

`DF_OK` returns a borrowed value. `DF_ABSENT` means coverage proves the
field is missing, for example an unrestricted column watch or an optional
field on a matched row. A filtered-out row, a key outside a range and
conflicting projections give `DF_UNKNOWN` unless other evidence resolves
the lookup. Individual query results keep their existing membership semantics.

Enable `datafriend_database_prefer_view(ns, true)` to give ordinary `datafriend_get`
and text reads the fallback behavior above. The default is off. An explicit
`datafriend_get_fresh` always reads the underlying database. A remote watch can
lag until poll, and different watches can reflect different commits.
Use a single query when the whole result must come from one snapshot.

The first request creates the shared index. Positive lookups use a hash
table. Checking a miss or reconciling an updated key can scan the watches.
Removing the last watch covering a key drops it from the index. Retaining
the live view extends its lifetime only. It empties when the database closes.

## Watching a query across databases

On desktop, include `datafriend_ipc.h` and use a database from storage or an
IPC connection as the anchor. This example uses the `tasks` spec above.

```c
DatafriendDatabaseWatch *work = datafriend_watch_databases(anchor, tasks, (DatafriendDatabaseOptions){0});
if (!work)
    return false;

// Creation delivers the initial results. Poll on subsequent updates.
if (datafriend_databases_poll(work) == DF_OK) {
    size_t cursor = 0;
    DatafriendView *tasks_here;
    while ((tasks_here = datafriend_databases_next(work, &cursor))) {
        const uint8_t *name;
        size_t length;
        datafriend_view_database(tasks_here, &name, &length);
        show_tasks(name, length, tasks_here);
    }
}

// When the consumer goes away, before closing the databases.
datafriend_databases_remove(&work);
```

The group owns a copy of the query and runs it independently in each
readable database, including the anchor. Joins stay within one database.
Iteration skips empty views and preserves origin, so entity 2 in two databases
can produce two results. Start a fresh cursor after a poll. Views are
borrowed and can change on ordinary database edits or polls.

Use `options.include(context, name)` to narrow the readable set before
opening databases. Use `options.changed(context, work)` to process the initial
results and subsequent changes once per poll. Membership changes also
trigger this callback. Keep the context alive until removal.

Polling enumerates the current readable names, installs and removes ordinary
watches, then polls each included remote database. Existing database handles and
identical queries are reused. The anchor must remain readable. A failed
poll returns `DF_ERROR` and clears the group until the next successful poll.
Each database has its own revision. A poll does not freeze a common revision
across databases. Revocation removes a view from the group on the next poll
and cannot recall previously delivered bytes.

## Source layout

Implementation files, platform bridges, and headers live at the repository root.
CMake keeps public includes spelled `datafriend_db.h` and `datafriend_network.h`.

| Path | Responsibility |
| --- | --- |
| `datafriend_db.h`, `datafriend_db.c` | Native values, query watches, direct reads and database options |
| `datafriend_c_api.h`, `datafriend_core.h` | C database operations, retained results, borrowed reads and sync hooks |
| `datafriend_network.h`, `datafriend_identity.h` | C network and secure owner identity APIs |
| `datafriend_engine.c` | Database lifetime, transactions, edit publication and C wire dispatch |
| `datafriend_queries.h`, `datafriend_queries.c` | Saved definitions, shared result subscriptions and inspection |
| `datafriend_query.c` | AEV/AVE updates, query compilation/evaluation and dependency routing |
| `datafriend_radix.h`, `datafriend_radix_edit.h` | Attribute directories, radix traversal and copy-on-write paths |
| `datafriend_range.c` | Shared numeric indexes and absolute and relative range watches |
| `datafriend_result.c` | Retained result lifetime, direct reads and ordered enumeration |
| `datafriend_sync.c` | AELMDB snapshots, reconciliation, staged transfers and delta validation |
| `datafriend_network.c` | Nonblocking sockets, protocol state, scheduling and reconnect |
| `datafriend_flush.c` | Pthread worker for coalesced disk flushes |
| `datafriend_identity.c` | Private signing state and validated owner-write signing |
| `datafriend_common.h`, `datafriend_namespace.h` | Internal codecs, dense maps, ownership and module contracts |
| `datafriend_memory.c` | Allocation-failure injection, compiled only in test builds |
| `datafriend_keystore.c`, `IdentityStore.java`, `datafriend_keychain.c` | Android Keystore/JNI and Apple Keychain identity storage |
| `datafriend_vendor_*.c` | CocoaPods compilation bridges for upstream C dependencies |
| `tests/attributes.h` | Test-only vocabulary; production accepts arbitrary numeric attributes |
| `tests/` | Direct C, engine, flush, identity, allocator and reconciliation correctness |

The core does not depend on an app, renderer, C++ runtime or benchmark worktree.
AELMDB and Monocypher compile as explicit C dependency targets. Reconciliation
uses `littlebear_reconcile.h`; no copied fact tree is built for a sync.
Applications and tests call the same C APIs directly. There is no separate
ownership, exception, networking or container facade.

The engine coordinates storage, query evaluation, results and sync. Values have
one allocation containing their reference count, cached hash and bytes. Indexes
and results share them. Each database has four in-memory attribute roots.
The top two bits select a root and the remaining bits identify a column.
A column holds both the entity-to-box tree and the reverse tree keyed by
the full 64-bit value hash. Equal hashes still require full value equality.
A singleton stores its ID directly. Larger groups use an ID tree.

The radix trees read five bits at a time starting at the low end. Sparse
nodes pack entries behind a bitmap and dense nodes use direct indexing.
Each tree maintains its count. Enumeration order is unspecified. Retaining
a directory or sharing a column protects its contents through copy-on-write.
These references are local to the database thread. Replicas still exchange
facts using the original full keys. No on-disk conversion is needed.

Queries use general attribute, fixed-entity and literal-predicate routes.
A join following an entity reference from a fixed subject watches the
resolved entity and attribute, even if that fact is missing. Changing
the reference moves the watch to the new target. Unrooted variables keep
general routes. Each query tracks its direct subscribers, so publication
visits only affected queries and their subscribers. Failed precommit edits
rebuild the existing live handles from committed storage, or poison reads if
recovery itself fails.

On scoped databases, `datafriend_local_batch_begin` and `datafriend_local_batch_end` group
local writes to existing entities into one AELMDB transaction. Each edit
still updates queries and delivers callbacks immediately. Shared writes,
ID allocation and explicit flushes commit any pending local changes first.
A storage failure restores the last committed local values and resets
live views. Transient facts remain in memory. Keep batches on the calling
thread and end them before yielding control.

`datafriend_view_get` borrows encoded value bytes until mutation or release of the view.
Retained box handles keep their bytes independently. Copy borrowed bytes when
keeping a plain value across edits. The C network driver calls internal database
functions directly.

`IdentityStore.java` is the Android Keystore bridge invoked by `datafriend_keystore.c` through
JNI. It encrypts the Ed25519 seed using a Keystore AES-GCM key and stores the
ciphertext in private, non-backed-up app storage. Android apps compile this file
and call `dev.drawdo.datafriend.IdentityStore.install(context)` before opening
a persistent identity. Apple uses `datafriend_keychain.c`; neither bridge is built on Linux.

CocoaPods compiles the small vendor adapter files because it collects sources
beneath its pod root. CMake compiles the original vendor C files directly.

See the [network contract](../docs/datafriend-network.md),
[C ABI contract](../docs/datafriend-native.md), and [source notices](NOTICE.md).

## Member records

Build the native client with `-DDATAFRIEND_MEMBER_IDS=ON` to namespace and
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
delta encoding, and application on a second database. It prints CPU time in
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
`libdatafriend`. Numeric wire bindings use `datafriend_api_version() == 2`. `Datafriend.podspec` packages Apple
clients. Historical performance experiments remain in the original DrawDo workspace.

CMake defaults to a shared library. The iOS Sokol client sets
`DATAFRIEND_SHARED=OFF` for static linkage and selects `MDB_USE_POSIX_SEM=1` for
AELMDB, since iOS does not support its Darwin-default System V semaphore path.
The CocoaPods integration selects the same semaphore backend.


The native network client is `datafriend_network.h`: attach owner/replica databases,
then call `datafriend_network_pump()` on the application thread. It detects local edits by revision,
handles signed writes and server-initiated reconciliation, and dispatches query watches after remote commits. The compatibility subscription
API also supports an explicit changed-ID callback. `datafriend_identity.h` provides the secure native
owner identity. See [API and protocol](../docs/datafriend-network.md).

`build/native/transport_test HOST PORT` exercises the production TCP server with
ephemeral identities and synthetic data. It is separate from CTest because it
requires a running endpoint. The app-level CRDT is intentionally outside this library.

## Shared containers and dynamic channels

The live C implementation uses the header-only primitives in
[`../containers/`](../containers/README.md): dense integer maps, growable storage
and byte buffers. Protocol codecs, query routing and value ownership stay in
Datafriend. Allocator model tests call the shared C tree and pool directly.

`datafriend_network_push` and `datafriend_network_subscribe` can append channels at runtime,
including during a publication callback. Storage grows geometrically and channel
IDs remain stable across growth and reconnect. The network pump rotates its
starting channel to avoid repeatedly favoring low IDs when the budget expires.
There is no 64-channel cap. Allocation and the nonzero 32-bit channel ID space
bound growth. Calls remain serialized on the application thread; callbacks must
not recursively pump or destroy the network. Detach runs outside pump/callbacks; it releases a database without reconnecting other
channels. Attached databases and signing identities must outlive their attachment.

A streamed update can be queued without a success reply. Before detaching a
publisher that needs confirmation, call `datafriend_network_confirm_push(network, channel)`
after each pump until it returns true. It schedules an ordered comparison
when necessary. Confirmation covers the current durable revision of that
publisher independently of other channels on the connection.

`channel_test HOST PORT` exercises 140 channels against the real server, including
native-watch growth, failed allocation/retry, late updates, reconnect and
middle/in-flight detachment. `db_test` covers the direct C interface, rollback,
ID allocation, snapshots, watch mutation, joins and allocation failures.

## Application-owned attributes

By default, attributes are opaque nonzero `uint32_t` IDs, including `UINT32_MAX`. Zero is
reserved for optional fields such as no sort key. Names, enums, value meanings,
and application migrations belong to clients. Preserve IDs across app versions.
Predicate routes still use `ContainersMap` and the full numeric attribute key.
Queries can subscribe before an attribute has appeared. Plain databases accept
arbitrary keys. Scoped databases enforce the application schema on writes.

### Choosing an attribute accessor

Use `datafriend_set(&edit, 1, CountId, datafriend_int(37))` for a numeric key. The optional
`datafriend_set_checked(&edit, 1, &count, datafriend_int(37))` also checks the C declaration
at the call site. Both forms enforce the database's schema when committing.
Neither accessor implicitly registers attributes.

| Operation | Declaration (`&count`) | Numeric key (`CountId`) |
| --- | --- | --- |
| Set | `datafriend_set_checked` | `datafriend_set` |
| Unset | `datafriend_unset_checked` | `datafriend_unset` |
| Set a producer output | `datafriend_producer_set_checked` | `datafriend_producer_set` |
| Read a query view | `datafriend_view_get_checked` | `datafriend_view_get` |
| Read the database | `datafriend_get_checked` | `datafriend_get` |
| Bypass the preferred view | `datafriend_get_fresh_checked` | `datafriend_get_fresh` |

### Multiple databases

Use `datafriend_storage_open` and `datafriend_database_open` to keep multiple scoped databases
in one AELMDB environment. All databases share three trees and a single writer.
Each has its own queries, watches, entity IDs and sync stream.
See [the C API guide](../docs/datafriend-c-api.md#multiple-databases-in-one-directory)
for the directory format and ownership rules.

### Local worker processes

The [desktop worker API](../docs/datafriend-c-api.md#local-worker-processes)
supports two kinds of Unix socket connection. Trusted workers attached with
`datafriend_host_attach` map the whole immutable arena and can write at most one
database. Use `datafriend_host_attach_restricted` for a database allowlist. The
host checks each request and sends the selected values inline. Both kinds
of worker maintain local view maps and receive changes on edit or poll.

[GenesisDF](volume/README.md) exposes an application's authorized
namespaces as files on macOS.

### Attribute policy in scoped databases

Attribute IDs and entity IDs are independent. Include `datafriend_spaces.h` and
ensure the schema in the same edit as the first writes. This example uses
the same number for a model and an attribute.

```c
enum { Model = 1000, Count = 1000, Title };
const DatafriendAttribute schema[] = {
    {.id = Count, .type = df_integer_value},
    {.id = Title, .type = df_text_value},
};
DatafriendEdit edit = {0};
datafriend_ensure_schema(&edit, ns, schema, sizeof schema / sizeof schema[0]);
datafriend_set(&edit, Model, Count, datafriend_int(37));
DatafriendStatus result = datafriend_edit_apply(ns, &edit);
datafriend_edit_free(&edit);
```

`datafriend_ensure_attribute(&edit, ns, schema[0])` returns the descriptor entity
or zero on failure. New IDs are provisional until commit. Once committed,
`datafriend_attribute_entity(ns, Count)` uses the ordinary reverse index on
`DF_ATTRIBUTE_ID`. Descriptor entities start at 65,536 or the current
allocation counter, whichever is higher. Keep static subjects below 65,536.

The descriptor groups ID, type, cardinality, lifetime and distribution as
persistent local integer facts. Initial defaults are single, persistent and
local. Subsequent ensures reuse the descriptor and preserve edited policies.
Omission leaves descriptors in place. An unknown key, conflicting shape or
invalid value fails the whole edit. To change lifetime or distribution,
set that fact on the descriptor. The writer moves the affected column and
validates producer ownership in the same transaction.

Schema installation expects explicit descriptors. To restore a database
that stored policy on attribute numbers, first run the descriptor migration
with the previous build on a copy. Ensuring a field never moves or removes
facts from a subject with the same number. The writer rebuilds its in-memory
policy index on open and on schema edits.

Published durable values participate in synchronization. Changing back to
local withdraws the records but cannot revoke previously delivered copies.
Published transient values use presence in multi-database storage. Set up
the same policies at each peer before syncing. Metadata is always local.

Use `datafriend_database_open_scoped` for a standalone schema or `datafriend_storage_open`
for databases. Conversion rejects shared keys with high bits already set.
Low-level protocol databases that still encode storage in the wire key must open
with `datafriend_database_open_wire` or `datafriend_storage_open_wire`. Once a database has a
schema, reopening in wire mode cannot disable validation. The following table
describes the raw protocol layout.

| Attribute | Reopens with database | Exported and synchronized |
| --- | --- | --- |
| `DF_SHARED \| id` or plain 30-bit ID | Yes | Yes |
| `DF_LOCAL \| id` | Yes | No |
| `DF_TRANSIENT \| id` | No | No |
| `DF_PRESENCE \| id` | No | Live only, by opt-in |

The encoded value limit follows the attribute's distribution, even when
the database is offline. `DF_LOCAL` and `DF_TRANSIENT` accept up to
`DF_LOCAL_VALUE_MAX` (16 MiB minus one byte). Shared, presence and
unscoped attributes keep `DF_PUBLISHED_VALUE_MAX` (65,527 bytes).
Subtract five bytes for the type tag and length of text or binary data.
The presence image limit below also applies. Upgrade all readers before
writing larger local values. Older builds reject those records on open.

Presence requires multi-database storage.
The local table shares a transaction with the shared facts, but has no role
in reconciliation, fingerprints or the network journal. `datafriend_revision` tracks
shared commits in a scoped database. Use a watch for local changes. Transient
writes on existing entities skip the write transaction. Reserving entity IDs
still persists the counter. Entity deletion through the edit API clears all
classes. Durable sync and imports can only replace shared facts.

Call `datafriend_network_enable_presence` before attaching any channels on a compatible
relay. Only a published database sends presence. The complete encoded image must
fit in 64 KiB. Oversized edits fail atomically. Remote images replace only the
presence database and expire if refreshes stop. Keep pumping the network to
process expiry, even during reconnects. See the [wire format](../docs/datafriend-network.md).

The disk codec is `datafriend/4;xor64;ea32;fact-v1`. Known v3 numeric fact databases
upgrade their metadata on open without rewriting fact keys or values. Older
engines cannot reopen an upgraded directory. The binary binding API is version 2;
entity export envelopes use codec 2 with numerically sorted uint32 attributes.
Native and binding format checks are independent of application vocabulary.

Networking uses LBS6, with no semantic schema fingerprint. Updated native clients
and the Littlebear server must be rolled out together; LBS5 is rejected. Signing,
namespace ownership, challenge/sequence validation, and replay protection remain
in force. The separate `datafriend-web` fork is not migrated by this change.
