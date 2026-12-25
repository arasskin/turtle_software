#ifndef DATAFRIEND_DB_H
#define DATAFRIEND_DB_H
#include "core.h"
#include <stdbool.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Native C API. Serialize access on one application thread. */
typedef struct df_database df_database;
typedef struct df_store df_store;
typedef struct df_view df_view;
typedef struct df_watch df_watch;
typedef struct df_index df_index;
typedef enum df_status { DF_OK = 0, DF_ABSENT = 1, DF_ERROR = -1 } df_status;
typedef enum df_durability { DF_BUFFERED = 0, DF_SYNC = 1, DF_ASYNC = 2 } df_durability;
typedef struct df_options {
  const char *directory, *namespace_name;
  df_durability durability;
  size_t map_bytes; /* Zero selects 1 GiB of virtual address space. */
} df_options;
typedef enum {
  df_boolean = 1, df_text_value, df_integer_value, df_number, df_binary, df_reference
} df_field_type;
/* One opaque value for reads, query constants and edits. Treat the words as
 * private. Copying this handle does not extend the lifetime of borrowed data.
 * Constructors borrow caller bytes. Edits copy them on append. Store and view
 * reads borrow immutable values until mutation or release of their owner. */
typedef struct df_value {
  uint64_t _opaque0, _opaque1;
} df_value;
DF_API df_value df_int(int64_t n);
DF_API df_value df_bool(bool n);
DF_API df_value df_entity(uint32_t n);
DF_API df_value df_real(double n);
DF_API df_value df_string(const char *s, size_t n);
static inline df_value df_string_z(const char *s) { return df_string(s, strlen(s)); }
DF_API df_value df_bytes_value(const void *p, size_t n);
/* Preserve an existing wire encoding, including arbitrary application codecs. */
DF_API df_value df_encoded(const void *p, size_t n);
typedef struct df_match_term {
  int variable;
  df_value value;
} df_match_term;
static inline df_match_term df_var(int n) {
  df_match_term t = {n, {0, 0}};
  return t;
}
static inline df_match_term df_const(df_value v) {
  df_match_term t = {-1, v};
  return t;
}
static inline df_match_term df_id(uint32_t n) { return df_const(df_entity(n)); }
/* A pull projects a fact if present, without filtering matches. Its value
 * must be a fresh variable, usable as the subject of further pulls only. */
#define DF_PULL 2
typedef struct df_match {
  df_match_term entity;
  uint32_t attribute; /* Application-owned nonzero ID; no enum registration required. */
  df_match_term value;
  uint8_t project; /* false: match, true: match and return, DF_PULL: return if present */
} df_match;
typedef struct df_query_spec {
  const df_match *clauses;
  size_t count;
  bool all;
} df_query_spec;
/* A raw byte span for caller buffers and codecs, never a fact handle. */
typedef struct df_slice {
  const uint8_t *data;
  size_t size;
} df_slice;
/* Init to zero. Reusable storage: apply/clear retains capacity; free releases it.
 * Create reserves IDs within this batch; concurrent ID allocation invalidates
 * its apply. The counter and fields commit together. Failed apply clears the
 * batch but never commits a subset. */
typedef struct df_edit {
  void *items;
  size_t count, capacity;
  uint8_t *data;
  size_t size, bytes_capacity;
  df_store *store;
  uint64_t first_entity, next_entity;
  bool failed;
} df_edit;
typedef void (*df_watch_fn)(void *context, df_view *result);
typedef struct df_closure {
  df_watch_fn call;
  void *context;
} df_closure;
/* Callbacks may edit this store and add/remove watches. Live results and
 * borrowed values can change at the next edit, even within the callback.
 * Do not close the publishing store or recursively pump the network. */
struct df_watch {
  uint64_t id;
  df_view *result;
  df_closure callback;
};
/* Optional shared allowance for callbacks triggered by other callbacks.
 * The default is 3000 us per propagation pass. A running callback may overrun.
 * Refill once per frame, then call df_propagate to resume at the next ID.
 * The budget must outlive its attachment. Pass NULL to detach it. */
typedef struct df_budget {
  uint64_t remaining_us;
} df_budget;
DF_API void df_store_set_budget(df_store *store, df_budget *budget);
/* Returns true if any watches still need a turn. */
DF_API bool df_propagate(df_store *store);
DF_API df_store *df_store_open(const df_options *options, df_buffer *error);
/* Multi-namespace directories use a separate format. Each namespace is scoped.
 * Open returns a borrowed store, shared by repeated opens of the same name.
 * Serialize calls across the whole database. Close it after detaching networks
 * and finishing callbacks and batches. Zero map_bytes selects 1 GiB. */
DF_API df_database *df_database_open(const char *directory, df_durability durability,
                                     size_t map_bytes, df_buffer *error);
DF_API df_store *df_namespace_open(df_database *database, const char *name, df_buffer *error);
/* Resolve a pre-existing namespace without creating it. Borrowed as above. */
DF_API df_store *df_namespace_find(df_database *database, const char *name, df_buffer *error);
DF_API df_status df_database_close(df_database *database, df_buffer *error);
/* Opt in once per database. Plain opens preserve the full 32-bit ID space
 * until conversion. Scoped stores retain this setting on subsequent opens.
 * 00 shared, 01 local (durable), 10 transient (memory only), 11 presence (multi-namespace databases only). */
#define DF_SHARED UINT32_C(0)
#define DF_LOCAL UINT32_C(0x40000000)
#define DF_TRANSIENT UINT32_C(0x80000000)
#define DF_PRESENCE UINT32_C(0xc0000000)
#define DF_SCOPE_MASK UINT32_C(0xc0000000)
/* Limits on encoded values. Text and binary payloads use five bytes for framing.
 * Unscoped stores always use the published limit, regardless of attribute bits. */
#define DF_PUBLISHED_VALUE_MAX 65527u
#define DF_LOCAL_VALUE_MAX ((1u << 24) - 1u) /* one trailing byte in a 16 MiB arena slot */
DF_API df_store *df_store_open_scoped(const df_options *options, df_buffer *error);
DF_API bool df_store_is_scoped(const df_store *store);
/* Standalone stores only. Consumes unless still attached to a network or called from a callback. */
DF_API df_status df_store_close(df_store *store, df_buffer *error);
DF_API df_status df_store_flush(df_store *store);
/* Group local storage writes on a scoped store. Queries and callbacks still
 * see each edit immediately. Shared edits, ID allocation and flushes commit
 * pending writes first. One batch per database. Editing another namespace
 * commits pending writes first. Always end the batch, even on an early return.
 * A storage failure restores the last committed local facts and resets views. */
DF_API df_status df_local_batch_begin(df_store *store);
DF_API df_status df_local_batch_end(df_store *store);
DF_API size_t df_store_watch_count(const df_store *store);
DF_API const char *df_store_error(const df_store *store);
DF_API df_status df_store_get(df_store *store, uint32_t entity, uint32_t attribute, df_value *out);
DF_API bool df_edit_set(df_edit *edit, uint32_t entity, uint32_t attribute, df_value value);
DF_API bool df_edit_unset(df_edit *edit, uint32_t entity, uint32_t attribute);
DF_API bool df_edit_retract(df_edit *edit, uint32_t entity, uint32_t attribute, df_value expected);
DF_API bool df_edit_delete(df_edit *edit, uint32_t entity);
DF_API uint32_t df_edit_create(df_edit *edit, df_store *store);
DF_API df_status df_edit_apply(df_store *store, df_edit *edit);

/* Optional, bounded observation of ONE local commit. Supply the live views to
 * observe before applying. Read output only on DF_OK. No values are retained.
 * A routed key is a candidate, a projected key is a real result change.
 * A key can disappear from a view without being deleted from the store. */
#define DF_TRACE_WRITES 1024
#define DF_TRACE_VIEWS 64
#define DF_TRACE_RESULTS 64
typedef struct df_trace_write {
  uint64_t key;
  size_t item; /* last applicable edit operation, zero-based */
  bool removed;
} df_trace_write;
typedef struct df_trace_view {
  df_view *view;
  uint64_t routed[DF_TRACE_WRITES / 64];
  uint64_t results[DF_TRACE_RESULTS];
  unsigned count;
  bool local, truncated;
} df_trace_view;
typedef struct df_edit_trace {
  df_trace_view views[DF_TRACE_VIEWS];
  unsigned view_count;
  df_trace_write writes[DF_TRACE_WRITES];
  unsigned count;
  bool truncated, unavailable;
} df_edit_trace;
DF_API df_status df_edit_apply_traced(df_store *, df_edit *, df_edit_trace *);
/* Refresh every result, but omit the specified watch IDs from this edit's
 * notification only. For small batches whose consumer already ran. */
DF_API df_status df_edit_apply_except(df_store *store, df_edit *edit,
                                      const uint64_t *handled, size_t count);
DF_API void df_edit_clear(df_edit *edit);
DF_API void df_edit_free(df_edit *edit);
DF_API df_watch *df_watch_query(df_store *store, df_query_spec query, df_closure callback);
/* Required-field projection: matches when all requested fields exist. */
DF_API df_watch *df_watch_entity(df_store *store, uint32_t entity, const uint32_t *attributes,
                                 size_t count, df_closure callback);
/* Borrowed from a live query view. The ordered attribute must be projected.
 * Numeric keys sort by value, then entity ID. Non-numeric and absent keys are
 * excluded. Watches keep the query alive independently of its original watch.
 * Both ends are inclusive. Enumerate a range in index order with (0, 0). */
DF_API df_index *df_order(df_view *source, uint32_t attribute);
/* Keep the index current for direct reads until the source query is released,
 * even when no range watches exist. Count and rank use zero-based positions. */
DF_API df_status df_index_enable(df_index *index);
DF_API size_t df_index_count(const df_index *index);
DF_API df_status df_index_rank(const df_index *index, uint32_t entity, size_t *position);
/* Read an entity from an enabled or watched index in key order. Zero is first, -1 is
 * last. Out-of-bounds positions return DF_ABSENT. */
DF_API df_status df_index_at(const df_index *index, int64_t position, uint32_t *entity);
DF_API df_watch *df_watch_range(df_index *index, df_value low, df_value high, df_closure callback);
/* Move a live absolute range without replacing its view. Both bounds are
 * inclusive. Only a membership change publishes a notification. */
DF_API df_status df_range_set(df_watch *watch, df_value low, df_value high);
/* Borrow the ordered IDs from a range or relative view. Valid until the
 * next mutation or release. Empty ranges may return NULL with count zero. */
DF_API df_status df_range_ids(df_view *view, const uint32_t **ids, size_t *count);
/* Signed offsets from the current position of anchor. An absent anchor yields
 * an empty result until it joins the index. (-1, -1) watches the predecessor. */
DF_API df_watch *df_watch_relative(df_index *index, uint32_t anchor, int32_t low, int32_t high,
                                   df_closure callback);
DF_API void df_watch_remove(df_store *store, df_watch **watch);
/* Evaluates once, with no live subscription. Caller releases the result. */
DF_API df_view *df_query_once(df_store *store, df_query_spec query);
DF_API void df_view_retain(df_view *view);
DF_API void df_view_release(df_view *view);
DF_API df_status df_view_get(df_view *view, uint32_t entity, uint32_t attribute, df_value *out);
/* Type is zero for unknown or malformed encodings. Size and read operate on
 * the text/binary payload, without the wire header or a trailing sentinel.
 * A read either copies the entire range or leaves the destination untouched. */
DF_API uint8_t df_value_type(df_value value);
DF_API size_t df_size(df_value value);
DF_API df_status df_read(df_value value, size_t offset, void *destination, size_t length);
/* Borrowed, NUL-terminated text, valid until mutation/release. NULL for missing
 * or invalid text. Use df_size and df_read for embedded NULs.
 * Only store/view values have a sentinel, never assume one on arbitrary slices. */
DF_API const char *df_value_text_z(df_value value);
DF_API bool df_text_without_nul(df_value value);
DF_API const char *df_view_text_z(df_view *view, uint32_t entity, uint32_t attribute);
DF_API const char *df_store_text_z(df_store *store, uint32_t entity, uint32_t attribute);
DF_API df_status df_value_int(df_value value, int64_t *out);
DF_API df_status df_value_bool(df_value value, bool *out);
DF_API df_status df_value_real(df_value value, double *out);
DF_API df_status df_value_entity(df_value value, uint32_t *out);
/* Borrowed reads expire at mutation/release. Keep scratch across enumerations;
 * returned ids are owned by this scratch, valid until its next use/free. */
typedef struct df_entities {
  uint32_t *data;
  size_t count, capacity;
  void *scratch;
  size_t scratch_capacity;
} df_entities;
/* Borrow the latest change summary inside a watch callback. Finish both
 * independent cursors before editing the store or returning. IDs are unique
 * within each set, unordered, and include removals. They are not pairs.
 * Enumerate the whole view on registration and whenever reset is true.
 * On reset, both cursors are empty. */
typedef struct df_changes {
  const df_view *view;
  size_t entity_index, attribute_index;
  bool reset, membership;
} df_changes;
DF_API bool df_view_changes(const df_view *view, df_changes *out);
DF_API bool df_changes_next_entity(df_changes *changes, uint32_t *entity);
DF_API bool df_changes_next_attribute(df_changes *changes, uint32_t *attribute);

/* The native saved query API is available in datafriend/queries.h. */
#define DF_SAVED_QUERIES 1
/* True when the current notification is one replacement of this projected
 * attribute with unchanged result membership. Consume during the callback. */
DF_API bool df_view_single_change(df_view *view, uint32_t attribute, uint32_t *entity);
/* In a watch callback, would the latest change affect the ordered entity IDs?
 * Always enumerate once on registration, including when sharing an existing view. */
DF_API bool df_view_order_changed(df_view *view, uint32_t order, uint32_t secondary);
DF_API df_status df_view_entities(df_view *view, uint32_t order, uint32_t secondary,
                                  df_entities *out);
DF_API void df_entities_free(df_entities *entities);
#ifdef __cplusplus
}
#endif
#ifdef DATAFRIEND_LEGACY_SLICES
#include "legacy.h"
#endif
#endif
