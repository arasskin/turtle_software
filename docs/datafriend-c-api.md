# Datafriend native C interface

Include `datafriend/db.h` for storage, values, edits and watches; include
`datafriend/network.h` for synchronization. The implementation is C99. The older
`df_call` binary interface and C++ adapters remain available for existing callers.
Native apps no longer need to construct operation packets or attribute names.

## Store and values

```c
df_buffer error = {0};
df_options options = {
    .directory = "./tasks",
    .namespace_name = "local-tasks",
    .durability = DF_ASYNC,
    .map_bytes = 1u << 28,
};
df_store *db = df_store_open(&options, &error);
/* On failure, error contains owned UTF-8 bytes. */
df_free(error.data);
```

Options explicitly select buffered, synchronous or asynchronous durability. A
zero map size selects 1 GiB of virtual address space, not an immediate RAM
allocation. One store represents one namespace. Network namespaces are public
key hex strings; local stores may have ordinary names.

Use `df_store_open_scoped` to opt a database into attribute storage classes.
In a scoped store, shared attributes synchronize, `DF_LOCAL | id` persists
only on this device and `DF_TRANSIENT | id` lives in memory until close.
The remaining high-bit combination is reserved. `df_store_is_scoped(db)`
checks the active mode. Check it before writing private attributes to an
existing handle. An unconverted store treats the full ID space as shared.

Use `DF_LOCAL_VALUE_MAX` for the encoded size of local and transient
values and `DF_PUBLISHED_VALUE_MAX` for all others. Subtract five bytes
for the text or binary payload limit. A plain store checks the published
limit at apply time even if the edit builder interpreted high attribute
bits as local. Presence also has a 64 KiB limit on the complete image.

An entity ID and an attribute ID are both uint32. Together they identify one
value. Applications define their own stable nonzero uint32 attribute IDs; Datafriend
stores and queries the numbers without a semantic dictionary. Zero is reserved.
For the examples below, define a local enum:

```c
enum { DF_ATTR_KIND = 1, DF_ATTR_TITLE = 2, DF_ATTR_DONE = 3, DF_ATTR_ORDER = 4 };
```

`df_int`, `df_bool`, `df_real`, `df_entity`, `df_string`, `df_string_z` and
`df_bytes_value` construct typed values. `df_encoded` accepts opaque already
encoded bytes, including application CRDT payloads. Typed encodings are unchanged.
Strings carry an explicit length; the `_z` helper computes it from a C string.
NaN/infinity are rejected and negative zero is normalized. Constructors borrow
input. Edits copy caller spans and retain immutable set roots. Constants in a
query are copied before subscription returns.

`df_store_get`, `df_view_get` and `df_view_get_checked` write a borrowed `df_value`
on success and an empty value on `DF_ABSENT`. Handle `DF_ERROR` and aggregate
view `DF_UNKNOWN` separately from absence. Use the same value
as an edit argument or a query constant. A read from a store or live view
expires when its owner changes or is released. A snapshot keeps its values
alive until release. Copying the handle does not extend its lifetime.

```c
df_value title;
if (df_store_get(store, 1, DF_ATTR_TITLE, &title) == DF_OK)
    df_set(&edit, 2, DF_ATTR_TITLE, title);
```

`df_value_type` returns the field type, or zero for an unrecognized or invalid
encoding. Use `df_value_int`, `df_value_bool`, `df_value_real` and
`df_value_entity` for scalars. For text and binary values, `df_size(v)` counts
payload bytes. `df_read(v, offset, destination, length)` copies that range
without a header or terminator. An invalid range returns `DF_ERROR` without
changing the destination. A zero-length read at the end is valid. For stored
text, `df_value_text_z` also provides a borrowed C string.

Rebuild clients against the new headers. Existing scalar encodings are
unchanged. `df_slice` still describes raw buffers. Trusted in-process adapters
can include `datafriend/borrow.h` for direct spans. Older C sources that use
slice getters can define `DATAFRIEND_LEGACY_SLICES` before including the SDK.
Keep handles within the runtime that produced them.

Use `df_store_error` for native store errors. Open and close operations return
owned error buffers that remain available after store release.

## Owned values and sets

`df_borrowed_value` is the explicit spelling of `df_value`. To keep one across
a mutation, use `df_owned_value saved = df_value_retain(value)`. An owner has
one release obligation. Copying the C struct does not acquire another reference.
Use `df_value_retain(df_borrow(&saved))` for a second independent owner.

```c
df_status add_tags(df_store *store, uint32_t document, uint32_t tags,
                   df_borrowed_value inherited) {
    df_borrowed_value current;
    df_status status = df_store_get(store, document, tags, &current);
    if (status != DF_OK && status != DF_ABSENT) return status;

    df_owned_value updated = df_union(current, inherited);
    df_edit edit = {0};
    bool ok = df_set(&edit, document, tags, df_borrow(&updated));
    df_value_release(&updated);
    status = ok ? df_edit_apply(store, &edit) : DF_ERROR;
    df_edit_free(&edit);
    return status;
}
```

The union is ready to read before the edit exists. The edit retains its own
reference to an immutable tree or stored set. Apply encodes the tree once per
write. Apply, clear and free each release any references still held by the
batch. For borrowed caller bytes, the edit makes its own copy at append.
An allocation failure or an incompatible member type produces an invalid
owner. Check `df_value_valid(df_borrow(&updated))` for a standalone computation.
Passing an invalid result to an edit makes the entire batch fail.

Declare a field in `datafriend/spaces.h` with `.cardinality = df_many` and
`.type = df_reference` or `.type = df_integer_value`. Scoped stores validate
the final policy and values together. New typed attributes default to one.
Use `df_one` to explicitly change a declaration back. A missing fact is
`df_empty()`. Setting an empty result removes the fact. Zero, empty strings
and empty blobs are singletons. A one-member result uses the scalar encoding.
Multiple members use a versioned header and sorted, unique 64-bit keys.
By default, published and local size limits apply to the entire encoding.
With [member records](datafriend-network.md#member-records), a persistent
published `df_many` value can use the local size limit. The published limit
applies to each physical record. Presence retains its existing size limit.

Use `df_add`, `df_remove`, `df_union`, `df_intersection` and `df_difference`
to produce independent owners. `df_value_count`, `df_is_empty`, `df_contains`
and `df_equal_values` operate on borrows. The iterator borrows its input.

```c
df_iterator it = df_each(current);
df_borrowed_value member;
while (df_next(&it, &member)) {
    uint32_t id;
    if (df_value_entity(member, &id) == DF_OK) visit_tag(id);
}
```

Scalar query constants test membership. A multi-member query constant
and a conditional retraction compare the entire value. A stored set supports
direct binary search. The first mutation of packed data builds a
radix tree, and subsequent operations on that owned result can share branches.

## Multiple namespaces in one directory

For an application that hosts several workspaces, open a database once and
pass each workspace its own scoped store. Here is a complete lifetime example.

```c
df_buffer error = {0};
df_database *db = df_database_open("./workspaces", DF_ASYNC, 0, &error);
if (db) {
    df_store *calendar = df_namespace_open(db, "calendar", &error);
    df_store *desktop = calendar ? df_namespace_open(db, "desktop", &error) : NULL;
    if (desktop) {
        /* Pass calendar and desktop to the usual edit, query and watch APIs. */
    }
    df_free(error.data);
    df_database_close(db, &error);
}
df_free(error.data);
```

Use a fresh directory. The two directory formats reject each other on open.
Existing single-store applications keep their current format and API.

- A name is nonempty and case-sensitive. Its length in bytes is limited to
  the smaller of 1024 and the AELMDB maximum key size minus one.
  First open creates the namespace. Later opens return the same borrowed handle.
- Each namespace owns its entity counter, query indexes, watches, transient
  facts, revision and sync state. An entity reference is relative to its store.
  To refer to another workspace, keep the namespace name alongside the ID.
- The database loads a namespace's indexes on first use and retains them until
  close. Call `df_database_close` once for the whole database. Calling
  `df_store_close` on a borrowed store returns `DF_ERROR`. Detach all network
  channels, finish callbacks and end local batches before closing. Violating
  these conditions leaves the database open. A final flush error consumes it.
- Serialize calls across the database. One local batch may be active at a time.
  Editing another namespace, creating a namespace or flushing any store commits
  pending local writes first. A callback may edit a different namespace. The
  two edits commit separately. Durability and flush errors apply to the whole file.

Three trees hold metadata, shared facts and local facts. The metadata tree maps
names to database-local IDs. Persistent fact keys start with this four-byte ID
followed by the usual entity and attribute. Littlebear receives the usual
eight-byte keys and fact fingerprints. A sync snapshot can delay page reuse
for every namespace in this file. Keep exchanges short and cancel abandoned ones.

## Local worker processes

Desktop Unix builds include `datafriend/ipc.h` by default. Set
`-DDATAFRIEND_IPC=OFF` to omit this feature. A shared host uses the same
multi-namespace directory format. Sharing only changes where the live
immutable value bytes reside.

**Processes attached with `df_host_attach` can read every namespace**, including local and
transient facts and bytes remaining in unused slots. Give the socket only
to a process allowed to read this data. The host selects one writable
namespace per connection. Pass NULL in place of the writable store to
make the connection read-only.

For a restricted worker, call
`df_host_attach_restricted(db, host_fd, authorize, context, &error)`. The
callback receives the context and the namespace name as a byte span.
Return `DF_ACCESS_NONE`, `DF_ACCESS_READ` or `DF_ACCESS_WRITE` (includes read).
Keep the context alive until disconnect. The host filters namespace lists
and rechecks open handles on each request. Restricted clients receive
selected values inline and never map the arena. Revocation blocks further
delivery. A worker retains any values it has already read. An application
must separately restrict access to its database files and other sockets.

`df_namespace_find` opens an existing host namespace without creating it.

Use a connected Unix stream socket, for example a pair from
`socketpair(AF_UNIX, SOCK_STREAM, 0, fds)`. Give the worker only its own
endpoint. Close redundant copies so process exit produces EOF. Start the
worker before opening the database or use a fresh executable so it does
not inherit the host's writable mappings. See the
[IPC test](../datafriend/tests/ipc_test.c) for complete setup and cleanup.

On the host, enable sharing before opening the first namespace. This
example assumes successful calls and an already distributed socket pair.

```c
df_buffer error = {0};
df_database *db = df_database_open("./workspaces", DF_ASYNC, 0, &error);
df_host_enable(db, 0, &error);
df_store *calendar = df_namespace_open(db, "calendar", &error);
df_store *desktop = df_namespace_open(db, "desktop", &error);
df_host_attach(db, host_fd, calendar, &error);

/* Repeatedly service connected workers on the serialized database thread. */
size_t connected = df_host_pump(db);
```

The pump handles at most one request per peer per pass and uses nonblocking
socket I/O. It runs queries, commits and host callbacks on the calling thread.
Keep servicing it while workers are active. A worker waiting on a synchronous
call waits until the host runs the pump. Waiting for a worker from inside a
host callback can deadlock. The host owns persistence, local write batches
and Littlebear synchronization.

On the worker, use the native store and watch API.

```c
df_buffer error = {0};
df_store *calendar = df_store_connect(worker_fd, "calendar", &error);
df_store *desktop = df_store_sibling(calendar, "desktop", &error);
uint32_t fields[] = {1};
df_watch *title = df_watch_entity(desktop, 1, fields, 1, (df_closure){0});

df_edit edit = {0};
df_set(&edit, 1, 1, df_string_z("Monday"));
df_edit_apply(calendar, &edit);
df_edit_free(&edit);

/* Poll each namespace whose externally driven updates are needed. */
df_store_poll(desktop);
const char *text = df_view_text_z(title->result, 1, 1);

/* After using text, close each worker handle independently. */
df_watch_remove(desktop, &title);
df_store_close(desktop, &error);
df_store_close(calendar, &error);
```

- Attach and connect take ownership of their socket descriptors even on
  failure. One connection supports one open handle per name. Use
  `df_store_namespaces` to list existing names as consecutive NUL-terminated
  strings in an owned `df_buffer`. Release its data with `df_free`.
  Opening a missing namespace from a worker fails without creating it.
- Subscribing delivers a snapshot. Subsequent edits and polls deliver changed
  keys with shared offsets or inline values. Each worker keeps its own view maps and range
  indexes. A view read stays local. Direct `df_store_get`, creating the first
  entity in an edit, watch setup and teardown require host round trips.
- An edit refreshes all affected local views of that namespace before callbacks
  run. Callbacks may submit nested edits. Other workers see changes on their
  next poll or edit. Multiple changes to the same key may coalesce. Poll each
  handle independently. The binary `df_call` interface is local to the host.
- For unrestricted connections the host passes a read-only shared memory descriptor over the socket.
  The default arena is 64 MiB per database. Its size is fixed independently
  of the AELMDB map. Slots are reused in powers of two from 16 B to 16 MiB.
  Each slot includes one trailing byte after the encoded value.
  Size the arena for current values, pending edits and retained versions.
  Allocation can fail if its size class runs out of space. Protocol frames
  have a 64 MiB limit.
- Every shared reference has a connection-local ticket. The worker
  returns released tickets on its next request. Retained results and boxes
  keep the mapping and connection alive after store close. Disconnect
  releases outstanding host references when the host next pumps. If transport
  fails during a write, reopen and check the state before retrying because the
  host may already have committed it.

## Atomic edits

```c
df_edit edit = {0};
uint32_t task = df_edit_create(&edit, db);
df_set(&edit, task, DF_ATTR_KIND, df_string_z("task"));
df_set(&edit, task, DF_ATTR_TITLE, df_string_z("Take a walk"));
df_set(&edit, task, DF_ATTR_DONE, df_bool(false));
df_set(&edit, task, DF_ATTR_ORDER, df_int(0));
df_status status = df_edit_apply(db, &edit);
df_edit_free(&edit);
```

Check the apply status; a failed append marks the whole batch failed. No subset
is committed. A batch processes operations in append order:

- `df_set`: insert or replace a field.
- `df_unset`: remove a field regardless of its previous value.
- `df_edit_retract`: remove only when its value equals the expected value.
- `df_edit_delete`: remove all fields on an entity.

Creation reserves IDs within the batch. The counter and fields commit in the
same transaction. Another intervening allocation invalidates that batch rather
than silently reusing its IDs. A discarded or failed batch does not consume IDs;
a successful creation with no fields still persists its reservation.

Apply and clear retain the builder's capacity, including after failure. Free
releases it. A reusable builder can be kept in an application model across edits.
The demo's short-lived edit wrappers free their builders after each action.

## Producers

In a scoped store a producer is an ordinary entity. Each execution describes
the complete set of facts it maintains. Use an ordinary edit for independent
state, such as the counter value in this example.

```c
df_edit edit = {0};
df_producer layout = df_producer_begin(store, &edit, Layout);
df_producer_set(layout, Plus, X, df_int(100));
df_producer_set(layout, Plus, Y, df_int(200));
df_producer_apply(layout);
df_set(&edit, Model, Count, df_int(5));
df_status result = df_edit_apply(store, &edit);
df_edit_free(&edit);
```

The edit owns the temporary handles and values. Finish each producer once.
Discard the whole edit with `df_edit_clear` if a build is cancelled. Only
`df_edit_apply` publishes the result. The writer checks all claims against
the current reverse index and computes withdrawals before committing.
An unfinished execution, a duplicate execution of one producer, or two
producers claiming the same pair fail the edit. Different attributes on one
entity may have different producers. A transfer succeeds in either order if
the previous producer gives up the pair in that edit.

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
df_match owns = {df_var(0), DF_OUTPUTS, df_int((int64_t)key), true};
df_view *owners = df_query_once(store, (df_query_spec){&owns, 1, false});
/* The subject of the matching fact is the producer. */
df_view_release(owners);
```

### Reserved attributes

Attribute zero is invalid everywhere. In scoped stores Datafriend reserves
`DF_ATTRIBUTE_LIFETIME`, `DF_ATTRIBUTE_DISTRIBUTION`, `DF_ATTRIBUTE_TYPE`
and `DF_ATTRIBUTE_CARDINALITY` for local policy facts about attributes.
Applications may set these fields on application attributes. They cannot
redefine the policy of a reserved attribute.

The writer splits each producer's ownership keys by output lifetime. The
three reserved attributes are local, read-only integer sets. Each subject is
the producer entity. Distribution of the output is independent of ownership.

| Output lifetime | Ownership attribute | Removed when |
| --- | --- | --- |
| `df_instance` | `DF_INSTANCE_OUTPUTS` | Host replaces the instance or closes the store |
| `df_session` | `DF_SESSION_OUTPUTS` | Store closes |
| `df_persistent` | `DF_OUTPUTS` | Producer withdraws the output |

Use `df_producer_begin_instance` for reusable worker-local identities. The
writer rejects any longer-lived output from this handle. Empty execution
only withdraws instance outputs. Use `df_producer_begin` with a stable ID to
own any combination of lifetimes. That execution replaces all three groups.
Include the producer execution or release in the same edit when changing a
claimed attribute's lifetime. Old ownership rows are cleaned of memory-only
keys on cold open. Plain unscoped stores retain their nonzero key space.

## Queries and watches

```c
static void changed(void *context, df_view *view) {
    /* Read the new result and update application caches. */
}

df_match clauses[] = {
    {df_var(0), DF_ATTR_KIND, df_string_z("task"), false},
    {df_var(0), DF_ATTR_TITLE, df_var(1), true},
    {df_var(0), DF_ATTR_DONE, df_var(2), true},
};
df_query_spec query = {clauses, 3, false};
df_watch *watch = df_watch_query(db, query, (df_closure){changed, context});
/* ... */
df_watch_remove(db, &watch);
```

Clauses constrain entity/attribute/value facts. Ordinary values are
constants, including values borrowed from previous reads. Use `df_entity(7)`
for a fixed subject or reference and `df_var(0)` through `df_var(63)` for
bindings. Repeating a variable joins clauses. A query variable cannot be
stored in a fact or used in set operations. `project` selects the facts retained in the result. The existing
limits of 32 clauses and 64 variables remain. An all-facts query is
`(df_query_spec){NULL, 0, true}`. Native queries use numeric attributes and a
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
df_match red_tags[] = {
    {df_var(0), TAGS, df_var(1), true},
    {df_var(1), COLOR, df_string_z("red"), false},
};

df_match all_tags_on_matching_documents[] = {
    {df_var(0), TAGS, df_var(1), false},
    {df_var(1), COLOR, df_string_z("red"), false},
    {df_var(0), TAGS, df_var(2), DF_PULL},
};
```

Suppose Personal and Work are red and Favorite is blue. The first query
projects Personal and Work. The second projects all three tags. Removing
Favorite changes only the second view. Removing the last red tag removes
the document from both views. Multiple successful paths to the same member
produce one result, which remains until the last path disappears.

Use `df_view_get` on the query result to read the matched subset and
`df_each` to iterate it. The aggregate returned by `df_store_view` needs a
complete projection before it can answer a whole-set read. With only
filtered member projections it can return `DF_UNKNOWN`. In that case
`df_store_get` falls through to the store even with preferred views enabled.

The native engine indexes the whole value and each distinct member for
reverse probes. Replacing a set updates only changed member postings.
The forward index and persistence retain one encoded value per pair.
Use a scalar field for numeric ordering.

Watches receive an initial result and subsequent changes from local edits
and network imports. A callback can edit the publishing store. A successful
edit commits immediately and calls affected watches directly, including the
same watch if its result changes again. Copy borrowed data before editing.
Callbacks may add or remove watches. Keep the context alive until removal.
Close the store and detach or destroy its network outside callbacks.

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
df_budget budget = {3000};
df_store_set_budget(db, &budget);
/* At the start of each frame */
budget.remaining_us = 3000;
bool more = df_propagate(db);
/* At shutdown */
df_store_set_budget(db, NULL);
```

`df_watch_entity` is shorthand for a fixed entity with required projected fields:
all requested fields must exist for it to match. `df_query_once` returns an owned,
detached result. It shares immutable values, but its map stays unchanged even if
an identical live query exists. Release it with `df_view_release`.

A watch owns its result. `df_view_retain` allows a result to outlive its watch or
store; after the last live subscription is removed it keeps its final contents.

`df_view_entities` fills a reusable `df_entities` buffer with distinct entity IDs,
optionally ordered by two int64 attributes and then ID. Missing sort fields sort
last. Keep the scratch object to reuse its capacity. Datafriend reuses its output and sort-key storage when capacity is sufficient;
sorting itself uses the platform `qsort`. Call `df_entities_free` at teardown.
The general change-summary compatibility API remains `df_result_changes`.

## Ordered range watches

Use `df_order` on a live query result that projects the ordering attribute.
The query shares one index per attribute across its watches. Only entities with
numeric keys participate. Equal values sort by entity ID.

```c
df_index *order = df_order(tasks->result, ORDER);
df_watch *prev = df_watch_relative(order, task_id, -1, -1,
                                   (df_closure){predecessor_changed, task});
df_index *positions = df_order(tasks->result, Y);
df_watch *visible = df_watch_range(positions, df_real(0), df_real(600),
                                   (df_closure){visible_changed, list});
```

Both endpoints are inclusive. Relative offsets count positions from the
anchor entity. An absent anchor or a missing predecessor gives an empty result.
A concrete range compares the key values directly. Read the projected facts
as usual. Use `df_range_ids(view, &ids, &count)` to borrow the IDs in index
order until the next mutation or release. Use `df_view_entities(view, 0, 0,
&scratch)` for a copy.

`df_range_set(visible, df_real(40), df_real(640))` moves both bounds of an
absolute range in place. The watch, result and callback stay the same. A move
updates facts only for entering and leaving entities. A move with unchanged
membership is silent, and the new bounds still apply to future edits. Source
edits to projected facts continue to notify normally. The callback can run
before the call returns and can remove the watch. Reversed, nonnumeric or
nonfinite bounds and attempts to move relative watches return `DF_ERROR`
and leave the range intact.

While at least one range watch is active, `df_index_at(index, position, &id)`
reads a single entity ID in constant time from the whole index. Zero selects
the first entry and -1 selects the last. An out-of-bounds position returns
`DF_ABSENT`. An index without a watch returns `DF_ERROR`.

The index is borrowed from the live query. Each range watch keeps the query
alive independently, even after the original watch is removed. Release each
watch with `df_watch_remove`. The last range on an index releases its sorted
array. A detached result or another range cannot serve as the source.

## Networking and lifetime

```c
df_network *connection = df_network_open("147.182.181.182", 7777, &error);
uint32_t owner_channel = df_network_push(connection, own_store, identity, &error);
uint32_t friend_channel = df_network_follow(connection, friend_store, &error);
/* From the application's serialized loop: */
df_network_pump(connection, 1500);
/* Outside pump/callbacks, when this friend is no longer needed: */
df_network_detach(connection, friend_channel, &error);
```

These three operations are functions, not callbacks:

- **Push** attaches the owner's authoritative store. Revisions schedule uploads.
- **Follow** subscribes to the namespace already recorded in a friend's store.
  Remote changes publish that store's query watches automatically.
- **Pump** progresses connection, reads, writes, reconciliation and notification
  on the calling thread. Its budget is soft between operations.

For event-driven integration, call `df_network_prepare(connection)` after pumping
or changing connection/store state. It returns a borrowed socket, read/write
interest, and a relative timeout in microseconds. Wait for either readiness or
the timeout, pump on the same owning thread, then refresh the watch. A zero
timeout means work remains (including complete messages buffered after the pump
budget expires); `UINT64_MAX` means no timer. Local writes, attach/detach, and
online changes must also wake that thread. Datafriend does not create a thread
or install platform callbacks. Polling `df_network_pump` remains supported.

The compatibility `df_network_subscribe` accepts an explicit public key and one
optional publication callback `(context, changed_view_ids, count)`. It runs after
remote commit and native watch dispatch. Ordinary native applications use follow
and watches instead of forwarding those IDs themselves. There are no separate
push/subscribe/pump callbacks. Connection state/errors remain polled getters.

Channel IDs are stable, monotonic and never reused during a connection object's
lifetime. The channel array is dense; removing an entry moves its last entry and
repairs ID lookup. Detach queues unsubscribe behind existing traffic, cancels the
local exchange, and releases the store immediately. Replies for retired IDs are
ignored. It preserves other channels and the socket; removing the last channel
closes the socket. Failed detach leaves the attachment intact. Detach must run
outside pump/callbacks. New attachments are allowed inside publication callbacks.

Only one network may attach a given store. Stores and signer identities must
outlive their attachment. Close the network or detach first, then close stores
and identities. `df_store_close` rejects an attached store or a close from its
callback; otherwise it flushes and consumes the store even on flush failure.

Authority and cache semantics are unchanged: owner data restores the server;
an absent server namespace preserves a friend's last state, while an existing
empty namespace reconciles to empty. This API adds no new network round trips.
