#ifndef DATAFRIEND_DB_H
#define DATAFRIEND_DB_H
#include "datafriend_core.h"
#include <stdbool.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Native C API. Serialize access on one application thread. */
typedef struct DatafriendStorage DatafriendStorage;
typedef struct DatafriendDatabase DatafriendDatabase;
typedef struct DatafriendView DatafriendView;
typedef struct DatafriendWatch DatafriendWatch;
typedef struct DatafriendIndex DatafriendIndex;
typedef enum DatafriendStatus { DF_OK = 0, DF_ABSENT = 1, DF_UNKNOWN = 2, DF_ERROR = -1 } DatafriendStatus;
typedef enum DatafriendDurability { DF_BUFFERED = 0, DF_SYNC = 1, DF_ASYNC = 2 } DatafriendDurability;
typedef struct DatafriendOptions {
  const char *directory, *database_name;
  DatafriendDurability durability;
  size_t map_bytes; /* Zero selects 1 GiB of virtual address space. */
} DatafriendOptions;
typedef enum {
  df_boolean = 1, df_text_value, df_integer_value, df_number, df_binary, df_reference
} DatafriendAttributeType;
/* One opaque value for reads, query constants and edits. Treat the words as
 * private. Copying this handle does not extend the lifetime of borrowed data.
 * Constructors borrow caller bytes. Edits copy caller spans and retain
 * immutable sets on append. The caller can release an owner immediately.
 * Database and view reads expire at mutation or release of their owner. */
typedef struct DatafriendValue {
  uint64_t _opaque0, _opaque1;
} DatafriendValue;
typedef DatafriendValue DatafriendBorrowedValue;
/* A single owner. Copying the struct does not retain it. Borrow while it
 * lives, release once, and use datafriend_value_retain for an independent owner.
 * Zero-initialized, failed and released owners yield invalid borrows.
 * Invalid values propagate through set operations and fail the entire edit. */
typedef struct DatafriendOwnedValue {
  DatafriendBorrowedValue _value;
} DatafriendOwnedValue;
DF_API DatafriendOwnedValue datafriend_value_retain(DatafriendBorrowedValue value);
DF_API DatafriendBorrowedValue datafriend_borrow(const DatafriendOwnedValue *owner);
DF_API void datafriend_value_release(DatafriendOwnedValue *owner);
DF_API bool datafriend_value_valid(DatafriendBorrowedValue value);

/* DF_ABSENT yields the empty value. Setting it removes a fact. A scalar
 * is a singleton. Multiple members must be all integers or all references.
 * datafriend_value_type returns the member type. Scalar readers require one member.
 * The iterator borrows its input and visits members in ascending order. */
typedef struct DatafriendIterator {
  DatafriendBorrowedValue value;
  size_t position;
} DatafriendIterator;
DF_API DatafriendBorrowedValue datafriend_empty(void);
DF_API bool datafriend_is_empty(DatafriendBorrowedValue value);
DF_API size_t datafriend_value_count(DatafriendBorrowedValue value);
DF_API bool datafriend_contains(DatafriendBorrowedValue value, DatafriendBorrowedValue member);
DF_API bool datafriend_equal_values(DatafriendBorrowedValue a, DatafriendBorrowedValue b);
DF_API DatafriendIterator datafriend_each(DatafriendBorrowedValue value);
DF_API bool datafriend_next(DatafriendIterator *it, DatafriendBorrowedValue *member);
DF_API DatafriendOwnedValue datafriend_add(DatafriendBorrowedValue value, DatafriendBorrowedValue member);
DF_API DatafriendOwnedValue datafriend_remove(DatafriendBorrowedValue value, DatafriendBorrowedValue member);
/* Update one owner, preserving retained snapshots. Initialize with
 * datafriend_value_retain(datafriend_empty()) or another owned value. Inserting a member
 * already present or erasing an absent member succeeds. Invalid inputs or
 * allocation failures return false without changing the logical value.
 * Reborrow after either call, even on failure. */
DF_API bool datafriend_insert(DatafriendOwnedValue *set, DatafriendBorrowedValue member);
DF_API bool datafriend_erase(DatafriendOwnedValue *set, DatafriendBorrowedValue member);
DF_API DatafriendOwnedValue datafriend_union(DatafriendBorrowedValue a, DatafriendBorrowedValue b);
DF_API DatafriendOwnedValue datafriend_intersection(DatafriendBorrowedValue a, DatafriendBorrowedValue b);
DF_API DatafriendOwnedValue datafriend_difference(DatafriendBorrowedValue a, DatafriendBorrowedValue b);
DF_API DatafriendValue datafriend_int(int64_t n);
DF_API DatafriendValue datafriend_bool(bool n);
DF_API DatafriendValue datafriend_entity(uint32_t n);
DF_API DatafriendValue datafriend_real(double n);
DF_API DatafriendValue datafriend_string(const char *s, size_t n);
static inline DatafriendValue datafriend_string_z(const char *s) { return datafriend_string(s, strlen(s)); }
DF_API DatafriendValue datafriend_bytes_value(const void *p, size_t n);
/* Preserve an existing wire encoding, including arbitrary application codecs. */
DF_API DatafriendValue datafriend_encoded(const void *p, size_t n);
/* Query positions accept ordinary values as constants. Only datafriend_var
 * introduces a binding. Its private in-memory tag has no wire encoding. */
static inline DatafriendValue datafriend_var(int n) {
  DatafriendValue v = {63, (uint64_t)n};
  return v;
}
/* 0..63 for a variable, -1 for a constant, -2 for an invalid variable. */
static inline int datafriend_var_index(DatafriendValue term) {
  if (term._opaque0 != datafriend_var(0)._opaque0) return -1;
  return term._opaque1 < 64 ? (int)term._opaque1 : -2;
}
/* Required clauses match individual members. A scalar constant tests
 * membership, a multi-member constant tests exact set equality. A projected
 * clause returns the union of members from successful bindings per pair.
 * A pull returns the complete value if present, without filtering matches.
 * Its fresh output variable can be the subject of further pulls, which follow
 * every reference in that value. */
#define DF_PULL 2
typedef struct DatafriendMatch {
  DatafriendValue entity;
  uint32_t attribute; /* Application-owned nonzero ID; no enum registration required. */
  DatafriendValue value;
  uint8_t project; /* false: match, true: match and return, DF_PULL: return if present */
} DatafriendMatch;
typedef struct DatafriendQuerySpec {
  const DatafriendMatch *clauses;
  size_t count;
  bool all;
} DatafriendQuerySpec;
/* A raw byte span for caller buffers and codecs, never a fact handle. */
typedef struct DatafriendSlice {
  const uint8_t *data;
  size_t size;
} DatafriendSlice;
/* Init to zero. Reusable storage: apply/clear retains capacity; free releases it.
 * Create reserves IDs within this batch; concurrent ID allocation invalidates
 * its apply. The counter and fields commit together. Failed apply clears the
 * batch but never commits a subset. */
typedef struct DatafriendEdit {
  void *items;
  size_t count, capacity;
  uint8_t *data;
  size_t size, bytes_capacity;
  DatafriendDatabase *ns;
  uint64_t first_entity, next_entity;
  bool failed;
} DatafriendEdit;
/* A reservation alone advances the counter even with no fact operations. */
static inline bool datafriend_edit_pending(const DatafriendEdit *edit) {
  return edit->count != 0 || edit->first_entity != 0;
}
typedef void (*DatafriendWatchFn)(void *context, DatafriendView *result);
typedef struct DatafriendClosure {
  DatafriendWatchFn call;
  void *context;
} DatafriendClosure;
/* Callbacks may edit this database and add/remove watches. Live results and
 * borrowed values can change at the next edit, even within the callback.
 * Do not close the publishing database or recursively pump the network. */
struct DatafriendWatch {
  uint64_t id;
  DatafriendView *result;
  DatafriendClosure callback;
};
/* Optional shared allowance for callbacks triggered by other callbacks.
 * The default is 3000 us per propagation pass. A running callback may overrun.
 * Refill once per frame, then call datafriend_propagate to resume at the next ID.
 * The budget must outlive its attachment. Pass NULL to detach it. */
typedef struct DatafriendBudget {
  uint64_t remaining_us;
} DatafriendBudget;
DF_API void datafriend_database_set_budget(DatafriendDatabase *ns, DatafriendBudget *budget);
/* Returns true if any watches still need a turn. */
DF_API bool datafriend_propagate(DatafriendDatabase *ns);
/* Storage owns the directory, shared indexes and all databases opened on it.
 * Serialize calls across one storage environment. Zero map_bytes selects 1 GiB. */
DF_API DatafriendStorage *datafriend_storage_open(const char *directory, DatafriendDurability durability,
                                   size_t map_bytes, DatafriendBuffer *error);
/* Create if absent. Repeated opens return the same borrowed database. */
DF_API DatafriendDatabase *datafriend_database_open(DatafriendStorage *storage, const char *name, DatafriendBuffer *error);
/* Resolve a pre-existing database without creating it. Borrowed as above. */
DF_API DatafriendDatabase *datafriend_database_find(DatafriendStorage *storage, const char *name, DatafriendBuffer *error);
/* Releases all borrowed databases. Detach networks and finish callbacks and batches first. */
DF_API DatafriendStatus datafriend_storage_close(DatafriendStorage *storage, DatafriendBuffer *error);
/* Attribute zero is reserved. Entity zero is addressable, but datafriend_edit_create_entity
 * starts at one in a fresh database. These are independent lower bounds. */
#define DF_FIRST_ATTRIBUTE UINT32_C(1)
#define DF_FIRST_ALLOCATED_ENTITY UINT32_C(1)

/* Opt in once per database. Plain opens preserve the full 32-bit ID space
 * until conversion. Scoped databases retain this setting on subsequent opens.
 * 00 shared, 01 local (durable), 10 transient (memory only), 11 presence (multi-database storage only). */
/* Persistent local metadata. Look up the descriptor entity by its
 * DF_ATTRIBUTE_ID integer, never by using the attribute as a subject. */
#define DF_ATTRIBUTE_ID UINT32_C(0x7fffeff8)
#define DF_SCHEMA_VERSION UINT32_C(0x7fffeff9)
#define DF_SCHEMA_ENTITY_START UINT32_C(65536)
DF_API uint32_t datafriend_attribute_entity(DatafriendDatabase *ns, uint32_t attribute);
#define DF_ATTRIBUTE_LIFETIME UINT32_C(0x7fffeff1)
#define DF_ATTRIBUTE_DISTRIBUTION UINT32_C(0x7fffeff2)
#define DF_ATTRIBUTE_TYPE UINT32_C(0x7fffeff3)
#define DF_ATTRIBUTE_CARDINALITY UINT32_C(0x7fffeff4)
/* Read-only in scoped databases. Each integer packs an output entity in the
 * upper 32 bits and an attribute in the lower 32 bits. */
#define DF_OUTPUTS UINT32_C(0x7fffeff5)
#define DF_SESSION_OUTPUTS UINT32_C(0x7fffeff6)
#define DF_INSTANCE_OUTPUTS UINT32_C(0x7fffeff7)
static inline DatafriendValue datafriend_output_key(uint32_t entity, uint32_t attribute) {
  return datafriend_int((int64_t)(((uint64_t)entity << 32) | attribute));
}
typedef enum { df_one = 1, df_many } DatafriendCardinality;
typedef enum { df_persistent = 1, df_session = 2, df_instance = 3 } DatafriendLifetime;
typedef enum { df_local = 1, df_published } DatafriendDistribution;
#define DF_SHARED UINT32_C(0)
#define DF_LOCAL UINT32_C(0x40000000)
#define DF_TRANSIENT UINT32_C(0x80000000)
#define DF_PRESENCE UINT32_C(0xc0000000)
#define DF_SCOPE_MASK UINT32_C(0xc0000000)
/* Limits on encoded values. Text and binary payloads use five bytes for framing.
 * Unscoped databases always use the published limit, regardless of attribute bits.
 * In member mode persistent df_many sets use the local limit for the logical
 * value. Each individual published record remains within the published limit. */
#define DF_PUBLISHED_VALUE_MAX 65527u
#define DF_LOCAL_VALUE_MAX ((1u << 24) - 1u) /* one trailing byte in a 16 MiB arena slot */
/* Separate single-database directory format. The caller owns the returned handle. */
DF_API DatafriendDatabase *datafriend_database_open_standalone(const DatafriendOptions *options, DatafriendBuffer *error);
DF_API DatafriendDatabase *datafriend_database_open_scoped(const DatafriendOptions *options, DatafriendBuffer *error);
/* Infrastructure using the legacy wire vocabulary may open explicitly in
 * wire mode. A committed schema always takes precedence, even on reopen. */
DF_API DatafriendDatabase *datafriend_database_open_wire(const DatafriendOptions *options, DatafriendBuffer *error);
DF_API DatafriendStorage *datafriend_storage_open_wire(const char *directory, DatafriendDurability durability,
                                          size_t map_bytes, DatafriendBuffer *error);
DF_API bool datafriend_database_is_scoped(const DatafriendDatabase *ns);
/* Close a single-database or IPC handle. Borrowed handles require datafriend_storage_close. */
DF_API DatafriendStatus datafriend_database_close(DatafriendDatabase *ns, DatafriendBuffer *error);
DF_API DatafriendStatus datafriend_database_flush(DatafriendDatabase *ns);
/* Group local storage writes on a scoped database. Queries and callbacks still
 * see each edit immediately. Shared edits, ID allocation and flushes commit
 * pending writes first. One batch per storage environment. Editing another database
 * commits pending writes first. Always end the batch, even on an early return.
 * A storage failure restores the last committed local facts and resets views. */
DF_API DatafriendStatus datafriend_local_batch_begin(DatafriendDatabase *ns);
DF_API DatafriendStatus datafriend_local_batch_end(DatafriendDatabase *ns);
DF_API size_t datafriend_database_watch_count(const DatafriendDatabase *ns);
DF_API const char *datafriend_database_error(const DatafriendDatabase *ns);
/* The borrowed, live view of all active watch projections in this database.
 * datafriend_view_get returns DF_UNKNOWN when coverage is insufficient or conflicting.
 * A filtered member projection alone cannot establish whole-set coverage.
 * A retained view becomes empty on database close. Individual query results keep
 * their original membership and DF_ABSENT semantics. */
DF_API DatafriendView *datafriend_database_view(DatafriendDatabase *ns);
/* Opt in to local reads of covered keys through datafriend_get and text helpers.
 * Unknown keys fall through. An explicit fresh read always bypasses the view.
 * A poll or edit may advance watched values. Removing a watch can invalidate a
 * borrowed value, just like mutating its result. */
DF_API DatafriendStatus datafriend_database_prefer_view(DatafriendDatabase *ns, bool enable);
DF_API DatafriendStatus datafriend_get_fresh(DatafriendDatabase *ns, uint32_t entity, uint32_t attribute, DatafriendValue *out);
DF_API DatafriendStatus datafriend_get(DatafriendDatabase *ns, uint32_t entity, uint32_t attribute, DatafriendValue *out);
DF_API bool datafriend_set(DatafriendEdit *edit, uint32_t entity, uint32_t attribute, DatafriendValue value);
DF_API bool datafriend_unset(DatafriendEdit *edit, uint32_t entity, uint32_t attribute);
DF_API bool datafriend_edit_retract(DatafriendEdit *edit, uint32_t entity, uint32_t attribute, DatafriendValue expected);
DF_API bool datafriend_edit_delete(DatafriendEdit *edit, uint32_t entity);
/* Reserve count consecutive IDs and return the first, provisional until
 * apply succeeds. Zero count or exhaustion fails the edit and returns 0.
 * datafriend_edit_create_entity reserves one ID. Neither operation adds any facts. */
DF_API uint32_t datafriend_edit_reserve_entities(DatafriendEdit *edit, DatafriendDatabase *ns, uint32_t count);
DF_API uint32_t datafriend_edit_create_entity(DatafriendEdit *edit, DatafriendDatabase *ns);
DF_API DatafriendStatus datafriend_edit_apply(DatafriendDatabase *ns, DatafriendEdit *edit);

typedef struct DatafriendFailure {
  void (*callback)(void *context, DatafriendStatus status);
  void *context;
} DatafriendFailure;
/* DF_OK moves the edit into the database FIFO and resets *edit. Immediate
 * failure leaves it intact and never calls the callback. On later failure
 * the draining thread calls callback once with DF_ERROR (rejected) or
 * DF_UNKNOWN (connection lost, outcome uncertain). Keep context alive until
 * drained. Success, including a no-op, has no callback. */
DF_API DatafriendStatus datafriend_edit_apply_async(DatafriendDatabase *db, DatafriendEdit *edit, DatafriendFailure failure);
/* Service the edits queued at entry on the database's owning thread.
 * Returns true if work remains, including submissions made by callbacks.
 * Ordinary synchronous operations do not service the queue. Drain before
 * closing, releasing callback contexts or unloading their code. */
DF_API bool datafriend_database_drain(DatafriendDatabase *db);

/* One execution of a producer entity in a scoped database. The edit owns all
 * temporary storage. Apply once per handle, then commit the edit as usual.
 * Omitted outputs are withdrawn. An empty execution releases all outputs.
 * Multiple producers can contribute disjoint attributes of the same entity.
 * A df_many output is the entire set, including when it has one member.
 * A producer cannot claim an existing ordinary set. Release the output before
 * editing it independently. To share members, use separate contribution rows. */
typedef struct DatafriendProducer {
  DatafriendDatabase *_ns;
  DatafriendEdit *_edit;
  size_t _slot, _token;
} DatafriendProducer;
DF_API DatafriendProducer datafriend_producer_begin(DatafriendDatabase *ns, DatafriendEdit *edit, uint32_t entity);
/* A worker-local identity may replace only instance outputs. Stable
 * identities use datafriend_producer_begin and may own outputs of all lifetimes. */
DF_API DatafriendProducer datafriend_producer_begin_instance(DatafriendDatabase *ns, DatafriendEdit *edit, uint32_t entity);
DF_API bool datafriend_producer_set(DatafriendProducer producer, uint32_t entity, uint32_t attribute,
                            DatafriendValue value);
/* Borrow this open execution's output keys (same packing as DF_OUTPUTS),
 * across all lifetimes. Valid until the next change to this producer or
 * the end of its edit. A missing key may be claimed elsewhere in the edit. */
DF_API DatafriendStatus datafriend_producer_pending_outputs(DatafriendProducer producer, DatafriendBorrowedValue *keys);
DF_API bool datafriend_producer_apply(DatafriendProducer producer);

/* Optional, bounded observation of ONE local commit. Supply the live views to
 * observe before applying. Read output only on DF_OK. No values are retained.
 * A routed key is a candidate, a projected key is a real result change.
 * A key can disappear from a view without being deleted from the database. */
#define DF_TRACE_WRITES 1024
#define DF_TRACE_VIEWS 64
#define DF_TRACE_RESULTS 64
typedef struct DatafriendTraceWrite {
  uint64_t key;
  size_t item; /* last applicable edit operation, zero-based */
  bool removed;
} DatafriendTraceWrite;
typedef struct DatafriendTraceView {
  DatafriendView *view;
  uint64_t routed[DF_TRACE_WRITES / 64];
  uint64_t results[DF_TRACE_RESULTS];
  unsigned count;
  bool local, truncated;
} DatafriendTraceView;
typedef struct DatafriendEditTrace {
  DatafriendTraceView views[DF_TRACE_VIEWS];
  unsigned view_count;
  DatafriendTraceWrite writes[DF_TRACE_WRITES];
  unsigned count;
  bool truncated, unavailable;
} DatafriendEditTrace;
DF_API DatafriendStatus datafriend_edit_apply_traced(DatafriendDatabase *, DatafriendEdit *, DatafriendEditTrace *);
/* Refresh every result, but omit the specified watch IDs from this edit's
 * notification only. For small batches whose consumer already ran. */
DF_API DatafriendStatus datafriend_edit_apply_except(DatafriendDatabase *ns, DatafriendEdit *edit,
                                      const uint64_t *handled, size_t count);
DF_API void datafriend_edit_clear(DatafriendEdit *edit);
DF_API void datafriend_edit_free(DatafriendEdit *edit);
DF_API DatafriendWatch *datafriend_watch_query(DatafriendDatabase *ns, DatafriendQuerySpec query, DatafriendClosure callback);
/* Required-field projection: matches when all requested fields exist. */
DF_API DatafriendWatch *datafriend_watch_entity(DatafriendDatabase *ns, uint32_t entity, const uint32_t *attributes,
                                 size_t count, DatafriendClosure callback);
/* Borrowed from a live query view. The ordered attribute must be projected.
 * Numeric keys sort by value, then entity ID. Non-numeric and absent keys are
 * excluded. Watches keep the query alive independently of its original watch.
 * Both ends are inclusive. Enumerate a range in index order with (0, 0). */
DF_API DatafriendIndex *datafriend_order(DatafriendView *source, uint32_t attribute);
/* Keep the index current for direct reads until the source query is released,
 * even when no range watches exist. Count and rank use zero-based positions. */
DF_API DatafriendStatus datafriend_index_enable(DatafriendIndex *index);
DF_API size_t datafriend_index_count(const DatafriendIndex *index);
DF_API DatafriendStatus datafriend_index_rank(const DatafriendIndex *index, uint32_t entity, size_t *position);
/* Read an entity from an enabled or watched index in key order. Zero is first, -1 is
 * last. Out-of-bounds positions return DF_ABSENT. */
DF_API DatafriendStatus datafriend_index_at(const DatafriendIndex *index, int64_t position, uint32_t *entity);
DF_API DatafriendWatch *datafriend_watch_range(DatafriendIndex *index, DatafriendValue low, DatafriendValue high, DatafriendClosure callback);
/* Move a live absolute range without replacing its view. Both bounds are
 * inclusive. Only a membership change publishes a notification. */
DF_API DatafriendStatus datafriend_range_set(DatafriendWatch *watch, DatafriendValue low, DatafriendValue high);
/* Borrow the ordered IDs from a range or relative view. Valid until the
 * next mutation or release. Empty ranges may return NULL with count zero. */
DF_API DatafriendStatus datafriend_range_ids(DatafriendView *view, const uint32_t **ids, size_t *count);
/* Signed offsets from the current position of anchor. An absent anchor yields
 * an empty result until it joins the index. (-1, -1) watches the predecessor. */
DF_API DatafriendWatch *datafriend_watch_relative(DatafriendIndex *index, uint32_t anchor, int32_t low, int32_t high,
                                   DatafriendClosure callback);
DF_API void datafriend_watch_remove(DatafriendDatabase *ns, DatafriendWatch **watch);
/* Evaluates once, with no live subscription. Caller releases the result. */
DF_API DatafriendView *datafriend_query_once(DatafriendDatabase *ns, DatafriendQuerySpec query);
/* A borrowed, read-only table. Row IDs are [0,count), including zero.
 * Keep the rows stable throughout the call. get returns DF_OK with a value
 * valid until the next read, DF_ABSENT for a missing field, or DF_ERROR.
 * Only .all needs an explicit list of nonzero attribute IDs.
 * The returned snapshot owns its projected values. Release like query_once.
 * No storage, subscriptions or joins outside this relation. NULL on error. */
typedef struct DatafriendRelation {
  const void *context;
  uint32_t count;
  DatafriendStatus (*get)(const void *context, uint32_t row, uint32_t attribute, DatafriendValue *out);
  const uint32_t *attributes;
  size_t attribute_count;
} DatafriendRelation;
DF_API DatafriendView *datafriend_relation_query_once(DatafriendRelation relation, DatafriendQuerySpec query);
DF_API void datafriend_view_retain(DatafriendView *view);
DF_API void datafriend_view_release(DatafriendView *view);
DF_API DatafriendStatus datafriend_view_get(DatafriendView *view, uint32_t entity, uint32_t attribute, DatafriendValue *out);
/* Type is zero for unknown or malformed encodings. Size and read operate on
 * the text/binary payload, without the wire header or a trailing sentinel.
 * A read either copies the entire range or leaves the destination untouched. */
DF_API uint8_t datafriend_value_type(DatafriendValue value);
DF_API size_t datafriend_size(DatafriendValue value);
DF_API DatafriendStatus datafriend_read(DatafriendValue value, size_t offset, void *destination, size_t length);
/* Borrowed, NUL-terminated text, valid until mutation/release. NULL for missing
 * or invalid text. Use datafriend_size and datafriend_read for embedded NULs.
 * Only database/view values have a sentinel, never assume one on arbitrary slices. */
DF_API const char *datafriend_value_text_z(DatafriendValue value);
DF_API bool datafriend_text_without_nul(DatafriendValue value);
DF_API const char *datafriend_view_text_z(DatafriendView *view, uint32_t entity, uint32_t attribute);
DF_API const char *datafriend_text_z(DatafriendDatabase *ns, uint32_t entity, uint32_t attribute);
DF_API DatafriendStatus datafriend_value_int(DatafriendValue value, int64_t *out);
DF_API DatafriendStatus datafriend_value_bool(DatafriendValue value, bool *out);
DF_API DatafriendStatus datafriend_value_real(DatafriendValue value, double *out);
DF_API DatafriendStatus datafriend_value_entity(DatafriendValue value, uint32_t *out);
/* Borrowed reads expire at mutation/release. Keep scratch across enumerations;
 * returned ids are owned by this scratch, valid until its next use/free. */
typedef struct DatafriendEntities {
  uint32_t *data;
  size_t count, capacity;
  void *scratch;
  size_t scratch_capacity;
} DatafriendEntities;
/* Borrow the latest change summary inside a watch callback. Finish both
 * independent cursors before editing the database or returning. IDs are unique
 * within each set, unordered, and include removals. They are not pairs.
 * Enumerate the whole view on registration and whenever reset is true.
 * On reset, both cursors are empty. */
typedef struct DatafriendChanges {
  const DatafriendView *view;
  size_t entity_index, attribute_index;
  bool reset, membership;
} DatafriendChanges;
DF_API bool datafriend_view_changes(const DatafriendView *view, DatafriendChanges *out);
DF_API bool datafriend_changes_next_entity(DatafriendChanges *changes, uint32_t *entity);
DF_API bool datafriend_changes_next_attribute(DatafriendChanges *changes, uint32_t *attribute);

/* The native saved query API is available in datafriend_queries.h. */
#define DF_SAVED_QUERIES 1
/* True when the current notification is one replacement of this projected
 * attribute with unchanged result membership. Consume during the callback. */
DF_API bool datafriend_view_single_change(DatafriendView *view, uint32_t attribute, uint32_t *entity);
/* In a watch callback, would the latest change affect the ordered entity IDs?
 * Always enumerate once on registration, including when sharing an existing view. */
DF_API bool datafriend_view_order_changed(DatafriendView *view, uint32_t order, uint32_t secondary);
DF_API DatafriendStatus datafriend_view_entities(DatafriendView *view, uint32_t order, uint32_t secondary,
                                  DatafriendEntities *out);
DF_API void datafriend_entities_free(DatafriendEntities *entities);
#ifdef __cplusplus
}
#endif
#endif
