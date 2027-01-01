# Datafriend native C interface

Include `datafriend_db.h` for storage, values, edits and watches; include
`datafriend_network.h` for synchronization. The implementation is C99. The older
`datafriend_call` binary interface and C++ adapters remain available for existing callers.
Native apps no longer need to construct operation packets or attribute names.

## Storage and databases

A `DatafriendStorage` owns a directory and its shared resources. A `DatafriendDatabase` is one
named collection of facts. Pass the database to application code for reads,
edits and watches. The storage owner controls when those handles expire.

```c
DatafriendBuffer error = {0};
DatafriendStorage *storage = datafriend_storage_open("./tasks", DF_ASYNC, 1u << 28, &error);
DatafriendDatabase *db = storage ? datafriend_database_open(storage, "local-tasks", &error) : NULL;
if (db) {
    /* Use db here. */
}
datafriend_free(error.data);
if (storage) {
    datafriend_storage_close(storage, &error);
    datafriend_free(error.data);
}
```

Select buffered, synchronous or asynchronous durability when opening storage.
Zero map size selects 1 GiB of virtual address space. Local names are arbitrary
within the directory limits. Littlebear uses hex-encoded public keys for network namespaces.

Databases opened with `datafriend_database_open` enforce a schema.
Include `datafriend_spaces.h` and call `datafriend_ensure_attribute` or
`datafriend_ensure_schema` before committing the first values. The initial defaults
are persistent, local and single-valued. See the
[initialization example](../datafriend/README.md#attribute-policy-in-scoped-databases).
Unscoped databases treat all keys as shared. Explicit wire-mode opens retain
legacy storage prefixes until a schema is installed.

Use `DF_LOCAL_VALUE_MAX` for the encoded size of local and transient
values and `DF_PUBLISHED_VALUE_MAX` for all others. Subtract five bytes
for the text or binary payload limit. A plain database checks the published
limit at apply time even if the edit builder interpreted high attribute
bits as local. Presence also has a 64 KiB limit on the complete image.

An entity ID and an attribute ID are both uint32. Together they identify one
value. Applications define their own stable nonzero uint32 attribute IDs; Datafriend
indexes and queries the numbers without a semantic dictionary. Zero is reserved.
For the examples below, define a local enum:

```c
enum { DF_ATTR_KIND = 1, DF_ATTR_TITLE = 2, DF_ATTR_DONE = 3, DF_ATTR_ORDER = 4 };
```

`datafriend_int`, `datafriend_bool`, `datafriend_real`, `datafriend_entity`, `datafriend_string`, `datafriend_string_z` and
`datafriend_bytes_value` construct typed values. `datafriend_encoded` accepts opaque already
encoded bytes, including application CRDT payloads. Typed encodings are unchanged.
Strings carry an explicit length; the `_z` helper computes it from a C string.
NaN/infinity are rejected and negative zero is normalized. Constructors borrow
input. Edits copy caller spans and retain immutable set roots. Constants in a
query are copied before subscription returns.

`datafriend_get`, `datafriend_view_get` and `datafriend_view_get_checked` write a borrowed `DatafriendValue`
on success and an empty value on `DF_ABSENT`. Handle `DF_ERROR` and aggregate
view `DF_UNKNOWN` separately from absence. Use the same value
as an edit argument or a query constant. A read from a database or live view
expires when its owner changes or is released. A snapshot keeps its values
alive until release. Copying the handle does not extend its lifetime.

```c
DatafriendValue title;
if (datafriend_get(ns, 1, DF_ATTR_TITLE, &title) == DF_OK)
    datafriend_set(&edit, 2, DF_ATTR_TITLE, title);
```

`datafriend_value_type` returns the field type, or zero for an unrecognized or invalid
encoding. Use `datafriend_value_int`, `datafriend_value_bool`, `datafriend_value_real` and
`datafriend_value_entity` for scalars. For text and binary values, `datafriend_size(v)` counts
payload bytes. `datafriend_read(v, offset, destination, length)` copies that range
without a header or terminator. An invalid range returns `DF_ERROR` without
changing the destination. A zero-length read at the end is valid. For stored
text, `datafriend_value_text_z` also provides a borrowed C string.

Rebuild clients against the new headers. Existing scalar encodings are
unchanged. `DatafriendSlice` still describes raw buffers. Trusted in-process adapters
can include `datafriend_borrow.h` for direct spans.
Keep handles within the runtime that produced them.

Use `datafriend_database_error` for native database errors. Open and close operations return
owned error buffers that remain available after database release.

## Owned values and sets

`DatafriendBorrowedValue` is the explicit spelling of `DatafriendValue`. To keep one across
a mutation, use `DatafriendOwnedValue saved = datafriend_value_retain(value)`. An owner has
one release obligation. Copying the C struct does not acquire another reference.
Use `datafriend_value_retain(datafriend_borrow(&saved))` for a second independent owner.

```c
DatafriendStatus add_tags(DatafriendDatabase *ns, uint32_t document, uint32_t tags,
                   DatafriendBorrowedValue inherited) {
    DatafriendBorrowedValue current;
    DatafriendStatus status = datafriend_get(ns, document, tags, &current);
    if (status != DF_OK && status != DF_ABSENT) return status;

    DatafriendOwnedValue updated = datafriend_union(current, inherited);
    DatafriendEdit edit = {0};
    bool ok = datafriend_set(&edit, document, tags, datafriend_borrow(&updated));
    datafriend_value_release(&updated);
    status = ok ? datafriend_edit_apply(ns, &edit) : DF_ERROR;
    datafriend_edit_free(&edit);
    return status;
}
```

The union is ready to read before the edit exists. The edit retains its own
reference to an immutable tree or stored set. Apply encodes the tree once per
write. Apply, clear and free each release any references still held by the
batch. For borrowed caller bytes, the edit makes its own copy at append.
An allocation failure or an incompatible member type produces an invalid
owner. Check `datafriend_value_valid(datafriend_borrow(&updated))` for a standalone computation.
Passing an invalid result to an edit makes the entire batch fail.

Declare a field in `datafriend_spaces.h` with `.cardinality = df_many` and
`.type = df_reference` or `.type = df_integer_value`. Scoped databases validate
the final policy and values together. New typed attributes default to one.
Use `df_one` to explicitly change a declaration back. A missing fact is
`datafriend_empty()`. Setting an empty result removes the fact. Zero, empty strings
and empty blobs are singletons. A one-member result uses the scalar encoding.
Multiple members use a versioned header and sorted, unique 64-bit keys.
By default, published and local size limits apply to the entire encoding.
With [member records](datafriend-network.md#member-records), a persistent
published `df_many` value can use the local size limit. The published limit
applies to each physical record. Presence retains its existing size limit.

Use `datafriend_add`, `datafriend_remove`, `datafriend_union`, `datafriend_intersection` and `datafriend_difference`
to produce independent owners. `datafriend_value_count`, `datafriend_is_empty`, `datafriend_contains`
and `datafriend_equal_values` operate on borrows. The iterator borrows its input.

Use `datafriend_insert` and `datafriend_erase` to update an owned value repeatedly. Each call
accepts one member. Inserting a duplicate or erasing a missing member succeeds.
An invalid argument or allocation failure returns false and leaves the logical
contents intact. Obtain fresh borrows and iterators after either call, even
if it failed. Retained snapshots and values already passed to an edit stay
independent.

```c
DatafriendOwnedValue tags = datafriend_value_retain(datafriend_empty());
bool ok = datafriend_insert(&tags, datafriend_entity(7)) && datafriend_insert(&tags, datafriend_entity(9));
DatafriendOwnedValue before = datafriend_value_retain(datafriend_borrow(&tags));
if (ok) ok = datafriend_erase(&tags, datafriend_entity(7));
/* On success, before still contains 7 and 9, and tags contains only 9. */
datafriend_value_release(&before);
datafriend_value_release(&tags);
```

Initialize an empty owner with `datafriend_value_retain(datafriend_empty())`. A zeroed owner
is invalid. When iterating over a set that you plan to change, retain a
snapshot and iterate over that snapshot.

```c
DatafriendIterator it = datafriend_each(current);
DatafriendBorrowedValue member;
while (datafriend_next(&it, &member)) {
    uint32_t id;
    if (datafriend_value_entity(member, &id) == DF_OK) visit_tag(id);
}
```

Scalar query constants test membership. A multi-member query constant
and a conditional retraction compare the entire value. A stored set supports
direct binary search. The first mutation of packed data builds a
radix tree, and subsequent operations on that owned result can share branches.

## Multiple databases in one directory

For an application that hosts several workspaces, open storage once and
pass each workspace its own scoped database. Here is a complete lifetime example.

```c
DatafriendBuffer error = {0};
DatafriendStorage *storage = datafriend_storage_open("./workspaces", DF_ASYNC, 0, &error);
if (storage) {
    DatafriendDatabase *calendar = datafriend_database_open(storage, "calendar", &error);
    DatafriendDatabase *desktop = calendar ? datafriend_database_open(storage, "desktop", &error) : NULL;
    if (desktop) {
        /* Pass calendar and desktop to the usual edit, query and watch APIs. */
    }
    datafriend_free(error.data);
    datafriend_storage_close(storage, &error);
}
datafriend_free(error.data);
```

Use a fresh directory. The two directory formats reject each other on open.
Existing single-database directories use `datafriend_database_open_standalone` or
`datafriend_database_open_scoped` and `datafriend_database_close`.

- A name is nonempty and case-sensitive. Its length in bytes is limited to
  the smaller of 1024 and the AELMDB maximum key size minus one.
  First open creates the database. Later opens return the same borrowed handle.
- Each database owns its entity counter, query indexes, watches, transient
  facts, revision and sync state. An entity reference is relative to its database.
  To refer to another workspace, keep the database name alongside the ID.
- Storage loads a database's indexes on first use and retains them until
  close. Call `datafriend_storage_close` once for the whole storage environment. Calling
  `datafriend_database_close` on a borrowed database returns `DF_ERROR`. Detach all network
  channels, finish callbacks and end local batches before closing. Violating
  these conditions leaves storage open. A final flush error consumes it.
- Serialize calls across all databases in the same storage. One local batch may be active at a time.
  Editing another database, creating a database or flushing any database commits
  pending local writes first. A callback may edit a different database. The
  two edits commit separately. Durability and flush errors apply to the whole file.

Three trees hold metadata, shared facts and local facts. The metadata tree maps
names to storage-local IDs. Persistent fact keys start with this four-byte ID
followed by the usual entity and attribute. Littlebear receives the usual
eight-byte keys and fact fingerprints. A sync snapshot can delay page reuse
for every database in this file. Keep exchanges short and cancel abandoned ones.

## Local worker processes

Desktop Unix builds include `datafriend_ipc.h` by default. Set
`-DDATAFRIEND_IPC=OFF` to omit this feature. A shared host uses the same
multi-database directory format. Sharing only changes where the live
immutable value bytes reside.

**Processes attached with `datafriend_host_attach` can read every database**, including local and
transient facts and bytes remaining in unused slots. Give the socket only
to a process allowed to read this data. The host selects one writable
database per connection. Pass NULL in place of the writable database to
make the connection read-only.

For a restricted worker, call
`datafriend_host_attach_restricted(storage, host_fd, authorize, context, &error)`. The
callback receives the context and the database name as a byte span.
Return `DF_ACCESS_NONE`, `DF_ACCESS_READ` or `DF_ACCESS_WRITE` (includes read).
Keep the context alive until disconnect. The host filters database lists
and rechecks open handles on each request. Restricted clients receive
selected values inline and never map the arena. Revocation blocks further
delivery. A worker retains any values it has already read. An application
must separately restrict access to its database files and other sockets.

`datafriend_database_find` opens an existing host database without creating it.

Use a connected Unix stream socket, for example a pair from
`socketpair(AF_UNIX, SOCK_STREAM, 0, fds)`. Give the worker only its own
endpoint. Close redundant copies so process exit produces EOF. Start the
worker before opening storage or use a fresh executable so it does
not inherit the host's writable mappings. See the
[IPC test](../datafriend/tests/ipc_test.c) for complete setup and cleanup.

On the host, enable sharing before opening the first database. This
example assumes successful calls and an already distributed socket pair.

```c
DatafriendBuffer error = {0};
DatafriendStorage *storage = datafriend_storage_open("./workspaces", DF_ASYNC, 0, &error);
datafriend_host_enable(storage, 0, &error);
DatafriendDatabase *calendar = datafriend_database_open(storage, "calendar", &error);
DatafriendDatabase *desktop = datafriend_database_open(storage, "desktop", &error);
datafriend_host_attach(storage, host_fd, calendar, &error);

/* Repeatedly service connected workers on the serialized database thread. */
size_t connected = datafriend_host_pump(storage);
```

The pump handles at most one request per peer per pass and uses nonblocking
socket I/O. It runs queries, commits and host callbacks on the calling thread.
Keep servicing it while workers are active. A worker waiting on a synchronous
call waits until the host runs the pump. Waiting for a worker from inside a
host callback can deadlock. The host owns persistence, local write batches
and Littlebear synchronization.

On the worker, use the native database and watch API.

```c
DatafriendBuffer error = {0};
DatafriendDatabase *calendar = datafriend_database_connect(worker_fd, "calendar", &error);
DatafriendDatabase *desktop = datafriend_database_sibling(calendar, "desktop", &error);
uint32_t fields[] = {1};
DatafriendWatch *title = datafriend_watch_entity(desktop, 1, fields, 1, (DatafriendClosure){0});

DatafriendEdit edit = {0};
datafriend_set(&edit, 1, 1, datafriend_string_z("Monday"));
datafriend_edit_apply(calendar, &edit);
datafriend_edit_free(&edit);

/* Poll each database whose externally driven updates are needed. */
datafriend_database_poll(desktop);
const char *text = datafriend_view_text_z(title->result, 1, 1);

/* After using text, close each worker handle independently. */
datafriend_watch_remove(desktop, &title);
datafriend_database_close(desktop, &error);
datafriend_database_close(calendar, &error);
```

- Attach and connect take ownership of their socket descriptors even on
  failure. One connection supports one open handle per name. Use
  `datafriend_databases_list` to list existing names as consecutive NUL-terminated
  strings in an owned `DatafriendBuffer`. Release its data with `datafriend_free`.
  Opening a missing database from a worker fails without creating it.
- Subscribing delivers a snapshot. Subsequent edits and polls deliver changed
  keys with shared offsets or inline values. Each worker keeps its own view maps and range
  indexes. A view read stays local. Direct `datafriend_get`, creating the first
  entity in an edit, watch setup and teardown require host round trips.
- An edit refreshes all affected local views of that database before callbacks
  run. Callbacks may submit nested edits. Other workers see changes on their
  next poll or edit. Multiple changes to the same key may coalesce. Poll each
  handle independently. The binary `datafriend_call` interface is local to the host.
- For unrestricted connections the host passes a read-only shared memory descriptor over the socket.
  The default arena is 64 MiB per storage environment. Its size is fixed independently
  of the AELMDB map. Slots are reused in powers of two from 16 B to 16 MiB.
  Each slot includes one trailing byte after the encoded value.
  Size the arena for current values, pending edits and retained versions.
  Allocation can fail if its size class runs out of space. Protocol frames
  have a 64 MiB limit.
- Every shared reference has a connection-local ticket. The worker
  returns released tickets on its next request. Retained results and boxes
  keep the mapping and connection alive after database close. Disconnect
  releases outstanding host references when the host next pumps. If transport
  fails during a write, reopen and check the state before retrying because the
  host may already have committed it.

## Atomic edits

```c
DatafriendEdit edit = {0};
uint32_t task = datafriend_edit_create_entity(&edit, db);
datafriend_set(&edit, task, DF_ATTR_KIND, datafriend_string_z("task"));
datafriend_set(&edit, task, DF_ATTR_TITLE, datafriend_string_z("Take a walk"));
datafriend_set(&edit, task, DF_ATTR_DONE, datafriend_bool(false));
datafriend_set(&edit, task, DF_ATTR_ORDER, datafriend_int(0));
DatafriendStatus status = datafriend_edit_apply(db, &edit);
datafriend_edit_free(&edit);
```

Check the apply status; a failed append marks the whole batch failed. No subset
is committed. A batch processes operations in append order:

- `datafriend_set`: insert or replace a field.
- `datafriend_unset`: remove a field regardless of its previous value.
- `datafriend_edit_retract`: remove only when its value equals the expected value.
- `datafriend_edit_delete`: remove all fields on an entity.

`datafriend_edit_reserve_entities(&edit, db, count)` returns the first of `count` consecutive
IDs. `datafriend_edit_create_entity(&edit, db)` reserves one. Both advance the same cursor
within the edit without writing placeholder facts. Zero count and exhaustion
return zero and mark the edit failed. Compute the exclusive end in 64 bits
because the last usable ID is `UINT32_MAX`.

The counter and fields commit together. Another intervening allocation
invalidates the batch. A discarded or failed batch consumes no IDs. A
successful reservation persists even when the edit contains no facts. Wait
for a successful apply before handing a range to a pool. The caller owns
reuse and must retire outstanding references before recycling IDs.

Apply and clear retain the builder's capacity, including after failure. Free
releases it. A reusable builder can be kept in an application model across edits.
The demo's short-lived edit wrappers free their builders after each action.

### Queuing edits

Use `datafriend_edit_apply_async` when the caller can keep working with committed values
until its next turn. A submission moves the edit into a FIFO on the database
handle. Each entry commits independently.

```c
static void failed(void *context, DatafriendStatus status) {
    *(DatafriendStatus *)context = status;
}

DatafriendStatus submit(DatafriendDatabase *db, DatafriendEdit *edit, DatafriendStatus *last_failure) {
    return datafriend_edit_apply_async(db, edit, (DatafriendFailure){
        .callback = failed,
        .context = last_failure,
    });
}
```

- A return of `DF_OK` means accepted. The edit is reset and immediately reusable.
  An immediate error leaves the edit with the caller. Check the return even
  when passing a callback. The current limit is 256 pending edits per handle.
- On the owning thread call `datafriend_database_drain(db)` between turns. It processes
  the entries present at entry and returns true if more work remains. Service
  those entries on a later turn. Draining inside notifications, another drain
  or an open local batch leaves the work pending.
- Successful changes follow the normal watch path. A no-op has no completion
  notification. A rejected edit can cause a watch reset and invokes the optional
  failure callback once. `DF_ERROR` indicates failure. `DF_UNKNOWN` indicates
  that the connection failed during the operation and the outcome is uncertain.
  Reconcile before retrying. Pass `(DatafriendFailure){0}` to omit the callback.
- Keep the callback and context alive through the drain. Finish draining before
  closing the database or its storage. A close with pending work fails.
- A synchronous apply can run ahead of pending edits. Drain first if ordering
  matters. Avoid making several independent provisional ID reservations against
  the same uncommitted counter. Put dependent operations in one edit.
- This is cooperative scheduling. Connected clients use the existing blocking
  transport during the drain. Submission itself does no socket I/O.

## Producers

In a scoped database a producer is an ordinary entity. Each execution describes
the complete set of facts it maintains. Use an ordinary edit for independent
state, such as the counter value in this example.

```c
DatafriendEdit edit = {0};
DatafriendProducer layout = datafriend_producer_begin(ns, &edit, Layout);
datafriend_producer_set(layout, Plus, X, datafriend_int(100));
datafriend_producer_set(layout, Plus, Y, datafriend_int(200));
datafriend_producer_apply(layout);
datafriend_set(&edit, Model, Count, datafriend_int(5));
DatafriendStatus result = datafriend_edit_apply(ns, &edit);
datafriend_edit_free(&edit);
```

The edit owns the temporary handles and values. Finish each producer once.
Discard the whole edit with `datafriend_edit_clear` if a build is cancelled. Only
`datafriend_edit_apply` publishes the result. The writer checks all claims against
the current reverse index and computes withdrawals before committing.
An unfinished execution, a duplicate execution of one producer, or two
producers claiming the same pair fail the edit. Different attributes on one
entity may have different producers. A transfer succeeds in either order if
the previous producer gives up the pair in that edit.

Before sealing a producer, call `datafriend_producer_pending_outputs(layout, &keys)`
to borrow the keys it currently claims across all lifetimes. For example,
`datafriend_contains(keys, datafriend_output_key(Plus, X))` tests this execution's claim.
The borrow ends when you change or seal the producer or clear its edit.
Use `datafriend_value_retain` to keep a snapshot. An empty execution returns
`DF_OK` with an empty set. Invalid and sealed handles return `DF_ERROR`.
Compare these keys with the committed `DF_INSTANCE_OUTPUTS` to find
instance outputs the producer has stopped supplying. Another producer
may still supply the same key in this edit.

Omitting a pair withdraws it unless the same edit supplies a replacement.
An empty execution releases all outputs. Deleting the producer also releases
its outputs. Ordinary writes do not claim ownership or release an existing
claim. To change a produced value into independent state, omit it from the
producer and set it directly in the same edit.

The ordinary query API exposes both directions of ownership. Read the
producer's row for each lifetime, or match a packed key to find the producer.
This query looks for a persistent output.

```c
uint64_t key = ((uint64_t)Plus << 32) | (uint32_t)X;
DatafriendMatch owns = {datafriend_var(0), DF_OUTPUTS, datafriend_int((int64_t)key), true};
DatafriendView *owners = datafriend_query_once(ns, (DatafriendQuerySpec){&owns, 1, false});
/* The subject of the matching fact is the producer. */
datafriend_view_release(owners);
```

### Reserved attributes

Attribute zero is invalid everywhere. In scoped databases Datafriend reserves
`DF_SCHEMA_VERSION` on entity zero and five local facts on each allocated
descriptor. `DF_ATTRIBUTE_ID`, `DF_ATTRIBUTE_TYPE` and
`DF_ATTRIBUTE_CARDINALITY` are immutable. Use
`datafriend_attribute_entity(ns, attribute)` to locate the subject for changes
to `DF_ATTRIBUTE_LIFETIME` or `DF_ATTRIBUTE_DISTRIBUTION`. Applications
cannot redefine the policy of a reserved attribute.

The writer splits each producer's ownership keys by output lifetime. The
three reserved attributes are local, read-only integer sets. Each subject is
the producer entity. Distribution of the output is independent of ownership.

| Output lifetime | Ownership attribute | Removed when |
| --- | --- | --- |
| `df_instance` | `DF_INSTANCE_OUTPUTS` | Host replaces the instance or closes the database |
| `df_session` | `DF_SESSION_OUTPUTS` | Database closes |
| `df_persistent` | `DF_OUTPUTS` | Producer withdraws the output |

Use `datafriend_producer_begin_instance` for reusable worker-local identities. The
writer rejects any longer-lived output from this handle. Empty execution
only withdraws instance outputs. Use `datafriend_producer_begin` with a stable ID to
own any combination of lifetimes. That execution replaces all three groups.
Include the producer execution or release in the same edit when changing a
claimed attribute's lifetime. Old ownership rows are cleaned of memory-only
keys on cold open. Plain unscoped databases retain their nonzero key space.

## Queries and watches

```c
static void changed(void *context, DatafriendView *view) {
    /* Read the new result and update application caches. */
}

DatafriendMatch clauses[] = {
    {datafriend_var(0), DF_ATTR_KIND, datafriend_string_z("task"), false},
    {datafriend_var(0), DF_ATTR_TITLE, datafriend_var(1), true},
    {datafriend_var(0), DF_ATTR_DONE, datafriend_var(2), true},
};
DatafriendQuerySpec query = {clauses, 3, false};
DatafriendWatch *watch = datafriend_watch_query(db, query, (DatafriendClosure){changed, context});
/* ... */
datafriend_watch_remove(db, &watch);
```

Clauses constrain entity/attribute/value facts. Ordinary values are
constants, including values borrowed from previous reads. Use `datafriend_entity(7)`
for a fixed subject or reference and `datafriend_var(0)` through `datafriend_var(63)` for
bindings. Repeating a variable joins clauses. A query variable cannot be
stored in a fact or used in set operations. `project` selects the facts retained in the result. The existing
limits of 32 clauses and 64 variables remain. An all-facts query is
`(DatafriendQuerySpec){NULL, 0, true}`. Native queries use numeric attributes and a
normalized key for sharing, then compile directly without decoding a request.
Identical native queries share live results. Legacy packet queries retain their
own query-key representation and do not share results with native queries.

### Matching and pulling members

A required clause binds its value variable once per eligible member. Each
successful binding contributes its projected members to the result. A view
holds one value per entity and attribute, with duplicates removed. A pull
reads the complete value of a matching entity and follows every reference
when another pull uses its output as a subject.

```c
DatafriendMatch red_tags[] = {
    {datafriend_var(0), TAGS, datafriend_var(1), true},
    {datafriend_var(1), COLOR, datafriend_string_z("red"), false},
};

DatafriendMatch all_tags_on_matching_documents[] = {
    {datafriend_var(0), TAGS, datafriend_var(1), false},
    {datafriend_var(1), COLOR, datafriend_string_z("red"), false},
    {datafriend_var(0), TAGS, datafriend_var(2), DF_PULL},
};
```

Suppose Personal and Work are red and Favorite is blue. The first query
projects Personal and Work. The second projects all three tags. Removing
Favorite changes only the second view. Removing the last red tag removes
the document from both views. Multiple successful paths to the same member
produce one result, which remains until the last path disappears.

Use `datafriend_view_get` on the query result to read the matched subset and
`datafriend_each` to iterate it. The aggregate returned by `datafriend_database_view` needs a
complete projection before it can answer a whole-set read. With only
filtered member projections it can return `DF_UNKNOWN`. In that case
`datafriend_get` falls through to the database even with preferred views enabled.

The native engine indexes the whole value and each distinct member for
reverse probes. Replacing a set updates only changed member postings.
The forward index and persistence retain one encoded value per pair.
Use a scalar field for numeric ordering.

Watches receive an initial result and subsequent changes from local edits
and network imports. A callback can edit the publishing database. A successful
edit commits immediately and calls affected watches directly, including the
same watch if its result changes again. Copy borrowed data before editing.
Callbacks may add or remove watches. Keep the context alive until removal.
Close the database and detach or destroy its network outside callbacks.

Direct input is synchronous. Follow-up callbacks share a cooperative time
limit, by default 3 ms per pass. Datafriend checks time before calling the
next watch. An already running callback or transaction can run past the
limit. Long chains unwind periodically to keep stack use bounded. At the
deadline Datafriend retains the remaining watch IDs and the next position.
Removed watches are skipped. Resumed callbacks read the current result with
a reset change summary. Failed edits may also refresh query results, so
avoid repeating external actions on reset.

For a shared frame budget, keep the allowance alive until detached. Refill
it once per frame and resume any remaining work on the owner thread.

```c
DatafriendBudget budget = {3000};
datafriend_database_set_budget(db, &budget);
/* At the start of each frame */
budget.remaining_us = 3000;
bool more = datafriend_propagate(db);
/* At shutdown */
datafriend_database_set_budget(db, NULL);
```

`datafriend_watch_entity` is shorthand for a fixed entity with required projected fields:
all requested fields must exist for it to match. `datafriend_query_once` returns an owned,
detached result. It shares immutable values, but its map stays unchanged even if
an identical live query exists. Release it with `datafriend_view_release`.

A watch owns its result. `datafriend_view_retain` allows a result to outlive its watch or
database; after the last live subscription is removed it keeps its final contents.

`datafriend_view_entities` fills a reusable `DatafriendEntities` buffer with distinct entity IDs,
optionally ordered by two int64 attributes and then ID. Missing sort fields sort
last. Keep the scratch object to reuse its capacity. Datafriend reuses its output and sort-key storage when capacity is sufficient;
sorting itself uses the platform `qsort`. Call `datafriend_entities_free` at teardown.
The general change-summary compatibility API remains `datafriend_result_changes`.

## Ordered range watches

Use `datafriend_order` on a live query result that projects the ordering attribute.
The query shares one index per attribute across its watches. Only entities with
numeric keys participate. Equal values sort by entity ID.

```c
DatafriendIndex *order = datafriend_order(tasks->result, ORDER);
DatafriendWatch *prev = datafriend_watch_relative(order, task_id, -1, -1,
                                   (DatafriendClosure){predecessor_changed, task});
DatafriendIndex *positions = datafriend_order(tasks->result, Y);
DatafriendWatch *visible = datafriend_watch_range(positions, datafriend_real(0), datafriend_real(600),
                                   (DatafriendClosure){visible_changed, list});
```

Both endpoints are inclusive. Relative offsets count positions from the
anchor entity. An absent anchor or a missing predecessor gives an empty result.
A concrete range compares the key values directly. Read the projected facts
as usual. Use `datafriend_range_ids(view, &ids, &count)` to borrow the IDs in index
order until the next mutation or release. Use `datafriend_view_entities(view, 0, 0,
&scratch)` for a copy.

`datafriend_range_set(visible, datafriend_real(40), datafriend_real(640))` moves both bounds of an
absolute range in place. The watch, result and callback stay the same. A move
updates facts only for entering and leaving entities. A move with unchanged
membership is silent, and the new bounds still apply to future edits. Source
edits to projected facts continue to notify normally. The callback can run
before the call returns and can remove the watch. Reversed, nonnumeric or
nonfinite bounds and attempts to move relative watches return `DF_ERROR`
and leave the range intact.

While at least one range watch is active, `datafriend_index_at(index, position, &id)`
reads a single entity ID in constant time from the whole index. Zero selects
the first entry and -1 selects the last. An out-of-bounds position returns
`DF_ABSENT`. An index without a watch returns `DF_ERROR`.

The index is borrowed from the live query. Each range watch keeps the query
alive independently, even after the original watch is removed. Release each
watch with `datafriend_watch_remove`. The last range on an index releases its sorted
array. A detached result or another range cannot serve as the source.

## Networking and lifetime

```c
DatafriendNetwork *connection = datafriend_network_open("147.182.181.182", 7777, &error);
uint32_t owner_channel = datafriend_network_push(connection, own_namespace, identity, &error);
uint32_t friend_channel = datafriend_network_follow(connection, friend_namespace, &error);
/* From the application's serialized loop: */
datafriend_network_pump(connection, 1500);
/* Outside pump/callbacks, when this friend is no longer needed: */
datafriend_network_detach(connection, friend_channel, &error);
```

These three operations are functions, not callbacks:

- **Push** attaches the owner's authoritative database. Revisions schedule uploads.
- **Follow** subscribes to the database already recorded in a friend's database.
  Remote changes publish that database's query watches automatically.
- **Pump** progresses connection, reads, writes, reconciliation and notification
  on the calling thread. Its budget is soft between operations.

For event-driven integration, call `datafriend_network_prepare(connection)` after pumping
or changing connection/database state. It returns a borrowed socket, read/write
interest, and a relative timeout in microseconds. Wait for either readiness or
the timeout, pump on the same owning thread, then refresh the watch. A zero
timeout means work remains (including complete messages buffered after the pump
budget expires); `UINT64_MAX` means no timer. Local writes, attach/detach, and
online changes must also wake that thread. Datafriend does not create a thread
or install platform callbacks. Polling `datafriend_network_pump` remains supported.

The compatibility `datafriend_network_subscribe` accepts an explicit public key and one
optional publication callback `(context, changed_view_ids, count)`. It runs after
remote commit and native watch dispatch. Ordinary native applications use follow
and watches instead of forwarding those IDs themselves. There are no separate
push/subscribe/pump callbacks. Connection state/errors remain polled getters.

Channel IDs are stable, monotonic and never reused during a connection object's
lifetime. The channel array is dense; removing an entry moves its last entry and
repairs ID lookup. Detach queues unsubscribe behind existing traffic, cancels the
local exchange, and releases the database immediately. Replies for retired IDs are
ignored. It preserves other channels and the socket; removing the last channel
closes the socket. Failed detach leaves the attachment intact. Detach must run
outside pump/callbacks. New attachments are allowed inside publication callbacks.

Only one network may attach a given database. Databases and signer identities must
outlive their attachment. Close the network or detach first, then close databases
and identities. `datafriend_database_close` rejects an attached database or a close from its
callback; otherwise it flushes and consumes the database even on flush failure.

Authority and cache semantics are unchanged: owner data restores the server;
an absent server database preserves a friend's last state, while an existing
empty database reconciles to empty. This API adds no new network round trips.
