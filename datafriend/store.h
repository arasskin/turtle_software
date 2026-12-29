#ifndef DF_STORE_H
#define DF_STORE_H
#include "common.h"
#include "records.h"
#include "db.h"
#include "flush.h"
#include "lmdb.h"
typedef struct df_box {
#ifdef DATAFRIEND_IPC
  uint32_t refs, size;
  uint64_t hash;
  uint8_t *data;
#else
  size_t refs;
  uint64_t hash;
  size_t size;
  uint8_t data[];
#endif
} df_box;
#ifdef DATAFRIEND_IPC
void df_shared_release(df_box *);
#endif
/* References stay local to this runtime. Only the codec crosses IPC. */
df_value df_box_ref(const df_box *box);
#ifdef DATAFRIEND_EXTERNAL_VALUES
const df_box *df_borrow_box(df_value);
/* A replica can own a reference to immutable encoded text or binary data
 * outside its address space. NULL data distinguishes it from a mapped box.
 * Only interfaces requiring a contiguous pointer populate the cache. */
typedef struct df_external_box {
  df_box box;
  uint32_t handle;
  uint8_t type;
  uint8_t *cache;
} df_external_box;
bool df_external_read(uint32_t handle, size_t offset, void *out, size_t count);
void df_external_drop(uint32_t handle);
bool df_external_equal(const df_box *a, const df_box *b);
uint8_t *df_external_data(const df_box *v);
#endif
static inline uint8_t *df_box_data(const df_box *v) {
#ifdef DATAFRIEND_EXTERNAL_VALUES
  if (!v->data) return df_external_data(v);
#endif
  return (uint8_t *)v->data;
}
static inline df_bytes df_box_bytes(const df_box *v) { return df_span(df_box_data(v), v->size); }
static inline df_box *df_box_new(df_bytes bytes) {
  /* The sentinel is private to the in-memory box. Keep the encoded size and hash intact. */
  bool text = bytes.size && bytes.data[0] == 2;
  if (bytes.size > UINT32_MAX || bytes.size > SIZE_MAX - sizeof(df_box) - text)
    return NULL;
  df_box *v = malloc(sizeof(*v) + bytes.size + text);
  if (!v)
    return NULL;
#ifdef DATAFRIEND_IPC
  v->data = (uint8_t *)(v + 1);
#endif
  v->refs = 1;
  v->hash = df_hash(bytes);
  v->size = bytes.size;
  if (bytes.size)
    memcpy(v->data, bytes.data, bytes.size);
  if (text)
    v->data[bytes.size] = 0;
  return v;
}
static inline df_box *df_retain(df_box *v) {
  if (v)
    ++v->refs;
  return v;
}
static inline void df_release(df_box *v) {
  if (!v || --v->refs)
    return;
#ifdef DATAFRIEND_IPC
#ifdef DATAFRIEND_EXTERNAL_VALUES
  if (!v->data) {
    df_external_box *external = (df_external_box *)v;
    df_external_drop(external->handle);
    free(external->cache);
    free(external);
    return;
  }
#endif
  if (v->data != (uint8_t *)(v + 1)) {
    df_shared_release(v);
    return;
  }
#endif
  free(v);
}
static inline bool df_box_equal(const df_box *a, const df_box *b) {
  if (a == b) return true;
  if (!a || !b || a->hash != b->hash || a->size != b->size) return false;
#ifdef DATAFRIEND_EXTERNAL_VALUES
  if (!a->data || !b->data) return df_external_equal(a, b);
#endif
  return df_equal(df_box_bytes(a), df_box_bytes(b));
}
static inline void df_boxes_clear(ct_map *m) {
  for (size_t i = 0; i < m->size; ++i)
    df_release((df_box *)m->items[i].value);
  ct_map_clear(m);
}
static inline void df_boxes_free(ct_map *m) {
  df_boxes_clear(m);
  ct_map_free(m);
}
typedef struct df_namespace_info {
  size_t refs;
  bool poisoned;
  size_t name_size;
  char name[];
} df_namespace_info;
struct df_view {
  size_t refs;
  df_namespace_info *scope;
  struct df_query *source; /* Weak, cleared when the last subscription goes away. */
  df_entities *ordered; /* Only range results own an ordered list of IDs. */
  ct_map facts, entities, attributes;
  df_store *aggregate; /* Weak, set only for the namespace view. */
  unsigned watching; /* Active public watches sharing this result. */
  bool incomplete;
  bool membership, reset;
};
#include "radix.h"
typedef struct df_values {
  uint32_t refs, offset;
  df_box *value;
  /* An empty map means exactly one entity. Every uint32_t is a valid ID. */
  uint32_t single;
  df_tree ids; /* Two or more entities, including the first. */
  struct df_values *next;
} df_values;
typedef struct df_column {
  uint32_t refs, offset;
  df_tree entities, values;
} df_column;
typedef struct df_term {
  int variable;
  df_bytes constant;
} df_term;
typedef struct df_clause {
  df_term entity, value;
  uint32_t attribute;
  bool bind_value;
  uint8_t projected;
} df_clause;
typedef struct df_entity_group {
  df_term entity;
  uint8_t checks[32], count;
} df_entity_group;
typedef struct df_route df_route;
typedef struct df_query {
  struct df_query *next;
  df_store *store;
  df_index *indexes;
  df_writer key;
  df_clause *clauses;
  df_entity_group *entities;
  uint32_t count, entity_count, projected, partial;
  int predicate;
  bool all, local;
  df_view *result;
  size_t owners;
  uint64_t view_id;
  ct_map extra_views; /* shared subscriptions only; range owners have their own IDs */
  df_route *routes[32]; /* one slot per clause; aliases share the same route */
  uint64_t resolved;    /* entity variables reachable from constant subjects */
  uint8_t steps[32], step_count; /* reference clauses in dependency order */
  uint8_t pulls[32], pull_count; /* optional projections, parent before child */
  ct_map affected;
  bool scheduled, updated;
#ifdef DATAFRIEND_IPC
  struct df_subscription *subscribers;
  uint64_t remote_id;
#endif
} df_query;
struct df_route {
  bool general;
  df_route *next;
  uint64_t key;
  uint32_t attribute, predicate;
  df_box *value;
  ct_map groups;
};
typedef struct df_snapshot df_snapshot;
struct df_database {
  df_store *owner; /* Owns the environment, directory lock and flush worker. */
  df_store *batch;
  ct_map stores; /* Local namespace ID -> borrowed store. */
  struct df_host *host;
};
typedef struct df_trace_context {
  df_edit edit; /* shallow snapshot, consumed before the caller reuses the edit */
  df_edit_trace *out;
  const ct_map *changes;
} df_trace_context;

struct df_store {
  df_trace_context *trace;
  struct df_host *host;
  struct df_client *client;
  unsigned namespace_users;
#ifdef DATAFRIEND_IPC
  bool remote_writable, namespace_owned;
  char remote_error[128];
#endif
  df_database *database; /* NULL for standalone stores. */
  uint32_t namespace_id;
  MDB_env *env;
  MDB_dbi db, meta, local;
  bool scoped, batching_local;
  ct_map policies;
  ct_map *prior_policies; /* Non-owning, only during a schema edit. */
  MDB_txn *local_tx; /* Held only during an explicit local batch. */
  ct_map transient; /* Committed boxes to recover if a transaction rolls back. */
  int lock, mode, fd;
  df_namespace_info *scope;
  df_directory columns; /* One attribute tree per scope for both index directions. */
  ct_map groups, views, general_routes, fixed_routes, predicate_routes;
  ct_map predicate_attributes; /* uint32 attribute -> ct_map* of route counts. */
  ct_map wildcard, affected;
  df_records journal;
  size_t presence_bytes;
  uint64_t presence_revision; /* RAM only, independent of the durable journal. */
  uint64_t next_view, next_entity, revision, recomputed, journal_floor;
  size_t producer_token;
  bool tracking, flushing;
  unsigned notifying;
  df_budget *budget;
  uint64_t propagation_start, publication;
  df_writer resume; /* Unvisited suffixes of published watch IDs. */
  size_t resume_at;
  ct_map watches;
  df_view *view;
  bool prefer_view;
  void *network_owner;
  df_flush flusher;
  df_snapshot *snapshot;
  const char *error;
#ifdef DATAFRIEND_TESTING
  bool fail_commit;
  pthread_mutex_t test_mutex;
  bool fail_flush;
#endif
};

static inline MDB_val df_disk_key(uint32_t ns, lb_record_id key, uint8_t bytes[DF_DISK_KEY_MAX]) {
  if (ns)
    df_store32(bytes, ns);
  df_store_id(bytes + (ns ? 4 : 0), key);
  return (MDB_val){sizeof(key) + (ns ? 4 : 0), bytes};
}
/* MDB_NOTFOUND also signals the end of this namespace in a forward scan. */
static inline int df_disk_read(uint32_t ns, MDB_val k, lb_record_id *key) {
  if (k.mv_size != (sizeof(*key) + (ns ? 4u : 0u)))
    return MDB_CORRUPTED;
  df_reader r = {df_span(k.mv_data, k.mv_size), false};
  if (ns && df_read32(&r) != ns)
    return MDB_NOTFOUND;
  *key = df_read_id(&r);
  return 0;
}
static inline int df_disk_next(MDB_cursor *cursor, uint32_t ns, MDB_cursor_op op,
                               lb_record_id *key, MDB_val *value) {
  uint8_t bytes[DF_DISK_KEY_MAX];
  MDB_val k = {0};
  if (op == MDB_SET_RANGE)
    k = df_disk_key(ns, *key, bytes);
  int rc = mdb_cursor_get(cursor, &k, value, op);
  return rc ? rc : df_disk_read(ns, k, key);
}
static inline int df_disk_range(MDB_txn *tx, MDB_dbi db, uint32_t ns,
                                lb_record_id low, lb_record_id high, MDB_agg *out) {
  if (!ns && !low && !high)
    return mdb_agg_totals(tx, db, out);
  uint8_t lo[DF_DISK_KEY_MAX], hi[DF_DISK_KEY_MAX];
  MDB_val first = df_disk_key(ns, low, lo);
  MDB_val last = df_disk_key(ns, high ? high : ~(lb_record_id)0, hi);
  return mdb_agg_range(tx, db, &first, NULL, &last, NULL,
                       MDB_RANGE_LOWER_INCL | (high ? 0 : MDB_RANGE_UPPER_INCL), out);
}
typedef struct edit_item {
  uint32_t entity, attribute;
  size_t offset, size;
  unsigned op;
  bool deferred, produced;
  df_owned_value retained;
} edit_item;
bool df_defer_value(df_value v);
enum { EDIT_SET, EDIT_UNSET, EDIT_RETRACT, EDIT_DELETE, EDIT_OUTPUTS, EDIT_PRODUCER_OPEN, EDIT_PRODUCED_SET };
/* Private multi-namespace database. The caller serializes access and owns
 * the backing callbacks for the lifetime of the database. NULL is fileless. */
df_database *df_open_pages(size_t capacity, unsigned page_size, const MDB_page_io *io, df_buffer *out);
df_store *df_new_store(const uint8_t *, size_t, int, df_buffer *);
#ifdef DATAFRIEND_IPC
void df_host_close(df_database *);
void df_client_close(df_store *);
df_box *df_host_box(df_store *, df_bytes);
void df_host_changed(df_query *, uint64_t);
void df_host_reset(df_query *);
void df_host_membership(df_query *);
bool df_client_subscribe(df_query *);
void df_client_unsubscribe(df_query *);
df_status df_client_edit(df_store *, df_edit *, const uint64_t *, size_t);
df_status df_client_get(df_store *, uint64_t, df_value *);
bool df_client_flush(df_store *);
bool df_client_counter(df_store *);
bool df_edit_outputs(df_edit *, uint32_t, uint32_t, df_value);
#endif
static inline df_box *df_fact_box(df_store *s, df_bytes b) {
#ifdef DATAFRIEND_IPC
  if (s->host)
    return df_host_box(s, b);
#else
  (void)s;
#endif
  return df_box_new(b);
}
static inline bool df_policy_field(uint32_t a) {
  return a >= DF_ATTRIBUTE_LIFETIME && a <= DF_ATTRIBUTE_CARDINALITY;
}
static inline bool df_output_field(uint32_t a) {
  return a >= DF_OUTPUTS && a <= DF_INSTANCE_OUTPUTS;
}
enum { POLICY_TYPE = 255, POLICY_MANY = 256, POLICY_INSTANCE = 512 };
static inline uint32_t df_policy_bits(const df_store *s, const ct_map *map, uint32_t a) {
  if (!s->scoped) return DF_SHARED;
  if (df_output_field(a))
    return POLICY_MANY | df_integer_value | (a == DF_OUTPUTS ? DF_LOCAL : DF_TRANSIENT) |
           (a == DF_INSTANCE_OUTPUTS ? POLICY_INSTANCE : 0);
  const ct_pair *p = ct_map_get(map, a);
  return p ? (uint32_t)p->value : a & DF_SCOPE_MASK;
}
static inline uint32_t df_storage(const df_store *s, uint64_t key) {
  return df_policy_bits(s, &s->policies, (uint32_t)key) & DF_SCOPE_MASK;
}
static inline uint32_t df_previous_storage(const df_store *s, uint64_t key) {
  return df_policy_bits(s, s->prior_policies ? s->prior_policies : &s->policies, (uint32_t)key) & DF_SCOPE_MASK;
}
static inline size_t df_value_limit(uint32_t storage) {
  return storage == DF_LOCAL || storage == DF_TRANSIENT ? DF_LOCAL_VALUE_MAX : DF_PUBLISHED_VALUE_MAX;
}
static inline unsigned df_member_type(df_store *s, const ct_map *policies, uint32_t a) {
#ifdef LB_MEMBER_IDS
  uint32_t bits = df_policy_bits(s, policies, a);
  if (bits & POLICY_MANY) return bits & POLICY_TYPE;
#else
  (void)s;
  (void)policies;
  (void)a;
#endif
  return 0;
}
static inline size_t df_attribute_limit(df_store *s, uint32_t a) {
  uint32_t storage = df_storage(s, a);
  if (storage == DF_SHARED && df_member_type(s, &s->policies, a)) return DF_LOCAL_VALUE_MAX;
  return df_value_limit(storage);
}
typedef struct df_member_diff {
  df_value before, after;
  size_t i, j, n, m;
} df_member_diff;
df_member_diff df_diff_members(df_value, df_value);
bool df_next_member_change(df_member_diff *, uint64_t *, bool *);
void df_scalar_bytes(uint8_t bytes[9], unsigned type, uint64_t key);
bool df_append_member(df_store *, df_writer *, unsigned, uint64_t);
bool df_merge_members(df_store *, df_box *, unsigned, const df_record *, size_t, df_writer *);
df_box *df_members_box(df_store *, df_writer *);
bool df_record_decode(df_store *, lb_record_id, df_bytes, df_bytes *);
static inline bool df_fail(df_store *s, const char *message) {
  s->error = message;
  return false;
}
static inline bool df_check(df_store *s, int rc) {
  return rc ? df_fail(s, mdb_strerror(rc)) : true;
}
static inline bool df_memory(df_store *s, bool ok) {
  return ok ? true : df_fail(s, "out of memory");
}
static inline bool df_healthy(df_store *s) {
  return !s->scope->poisoned || df_fail(s, "Datafriend recovery failed; reopen store");
}
/* In plain stores these two bits partition the full key space without
 * assigning storage semantics. Every wire and disk key remains intact. */
static inline df_column *df_column_get(const df_store *s, uint32_t a) {
  return df_tree_get(&s->columns.scope[a >> 30], a & ~DF_SCOPE_MASK);
}
static inline df_box *df_current(df_store *s, uint64_t key) {
  df_column *column = df_column_get(s, (uint32_t)key);
  return column ? df_tree_get(&column->entities, key >> 32) : NULL;
}
bool df_column_share(df_store *, uint32_t, df_column *);
bool df_column_ensure(df_store *, uint32_t);
df_directory df_directory_retain(df_directory);
void df_directory_release(df_directory *);
static inline uint64_t df_pair_key(uint32_t e, uint32_t a) { return (uint64_t)e << 32 | a; }
static inline void df_changes_clear(df_view *v) {
  ct_map_clear(&v->entities);
  ct_map_clear(&v->attributes);
  v->reset = v->membership = false;
}
static inline void df_namespace_info_release(df_namespace_info *s) {
  if (s && !--s->refs)
    free(s);
}
df_view *df_view_new(df_namespace_info *);
void df_union_rebuild(df_store *);
void df_union_project(df_store *, df_view *, uint64_t);
void df_union_membership(df_store *, df_view *);
static inline void df_union_changed(df_store *s, df_view *v, uint64_t key) {
  if (s->view && v->watching)
    df_union_project(s, v, key);
}
void df_view_retain(df_view *);
void df_view_release(df_view *);
bool df_view_encode(df_store *, df_view *, df_writer *);
bool df_wire_subscribe(df_store *, df_bytes, uint64_t *);
bool df_subscribe_direct(df_store *, df_query_spec, uint64_t *);
bool df_query_template(df_store *, df_query_spec, df_writer *);
bool df_encode_value(df_writer *, df_value, size_t limit);
void df_notify(df_store *, df_bytes);
df_watch *df_watch_register(df_store *, df_watch *, df_closure);
void df_query_release(df_store *, df_query *);
void df_ranges_free(df_query *);
df_query *df_range_source(df_watch *);
void df_range_remove(df_watch *);
bool df_ranges_record(df_query *, uint64_t, df_box *);
bool df_ranges_update(df_query *, df_writer *);
void df_notify_reset(df_store *);
void df_watches_free(df_store *);
void df_wire_unsubscribe(df_store *, uint64_t);
void df_queries_free(df_store *);
bool df_evaluate(df_store *, df_query *, bool, uint32_t, bool);
bool df_route_changes(df_store *, const ct_map *, bool);
void df_routes_reset(df_store *);
df_values *df_values_find(df_column *, df_bytes, uint64_t);
bool df_index_fact(df_store *, uint64_t, df_box *);
void df_indexes_free(df_store *);
bool df_rebuild(df_store *);
bool df_commit(df_store *, ct_map *, const uint64_t *, df_writer *, bool *);
bool df_fact_decode(df_store *, uint64_t, df_bytes, df_bytes *);
bool df_fact_encode(df_store *, uint64_t, df_bytes, df_writer *);
bool df_fingerprint(df_store *, MDB_txn *, uint64_t *);
bool df_sync(df_store *, unsigned, df_bytes, df_writer *);
bool df_sync_apply(df_store *, df_bytes, df_writer *);
bool df_sync_delta(df_store *, uint64_t, df_writer *, bool *);
bool df_sync_apply_delta(df_store *, df_bytes, df_writer *, bool *);
void df_sync_cancel(df_store *);
#endif
