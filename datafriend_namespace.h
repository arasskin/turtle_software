#ifndef DATAFRIEND_NAMESPACE_H
#define DATAFRIEND_NAMESPACE_H
#include "datafriend_common.h"
#include "datafriend_records.h"
#include "datafriend_db.h"
#include "datafriend_flush.h"
#include "lmdb.h"
typedef struct DatafriendBox {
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
} DatafriendBox;
#ifdef DATAFRIEND_IPC
void datafriend_shared_release(DatafriendBox *);
#endif
/* References stay local to this runtime. Only the codec crosses IPC. */
DatafriendValue datafriend_box_ref(const DatafriendBox *box);
#ifdef DATAFRIEND_EXTERNAL_VALUES
const DatafriendBox *datafriend_borrow_box(DatafriendValue);
/* A replica can own a reference to immutable encoded text or binary data
 * outside its address space. NULL data distinguishes it from a mapped box.
 * Only interfaces requiring a contiguous pointer populate the cache. */
typedef struct DatafriendExternalBox {
  DatafriendBox box;
  uint32_t handle;
  uint8_t type;
  uint8_t *cache;
} DatafriendExternalBox;
bool datafriend_external_read(uint32_t handle, size_t offset, void *out, size_t count);
void datafriend_external_drop(uint32_t handle);
bool datafriend_external_equal(const DatafriendBox *a, const DatafriendBox *b);
uint8_t *datafriend_external_data(const DatafriendBox *v);
#endif
static inline uint8_t *datafriend_box_data(const DatafriendBox *v) {
#ifdef DATAFRIEND_EXTERNAL_VALUES
  if (!v->data) return datafriend_external_data(v);
#endif
  return (uint8_t *)v->data;
}
static inline DatafriendBytes datafriend_box_bytes(const DatafriendBox *v) { return datafriend_span(datafriend_box_data(v), v->size); }
static inline DatafriendBox *datafriend_box_new(DatafriendBytes bytes) {
  /* The sentinel is private to the in-memory box. Keep the encoded size and hash intact. */
  bool text = bytes.size && bytes.data[0] == 2;
  if (bytes.size > UINT32_MAX || bytes.size > SIZE_MAX - sizeof(DatafriendBox) - text)
    return NULL;
  DatafriendBox *v = DATAFRIEND_MALLOC(sizeof(*v) + bytes.size + text);
  if (!v)
    return NULL;
#ifdef DATAFRIEND_IPC
  v->data = (uint8_t *)(v + 1);
#endif
  v->refs = 1;
  v->hash = datafriend_hash(bytes);
  v->size = bytes.size;
  if (bytes.size)
    memcpy(v->data, bytes.data, bytes.size);
  if (text)
    v->data[bytes.size] = 0;
  return v;
}
static inline DatafriendBox *datafriend_retain(DatafriendBox *v) {
  if (v)
    ++v->refs;
  return v;
}
static inline void datafriend_release(DatafriendBox *v) {
  if (!v || --v->refs)
    return;
#ifdef DATAFRIEND_IPC
#ifdef DATAFRIEND_EXTERNAL_VALUES
  if (!v->data) {
    DatafriendExternalBox *external = (DatafriendExternalBox *)v;
    datafriend_external_drop(external->handle);
    free(external->cache);
    free(external);
    return;
  }
#endif
  if (v->data != (uint8_t *)(v + 1)) {
    datafriend_shared_release(v);
    return;
  }
#endif
  free(v);
}
static inline bool datafriend_box_equal(const DatafriendBox *a, const DatafriendBox *b) {
  if (a == b) return true;
  if (!a || !b || a->hash != b->hash || a->size != b->size) return false;
#ifdef DATAFRIEND_EXTERNAL_VALUES
  if (!a->data || !b->data) return datafriend_external_equal(a, b);
#endif
  return datafriend_equal(datafriend_box_bytes(a), datafriend_box_bytes(b));
}
static inline void datafriend_boxes_clear(ContainersMap *m) {
  for (size_t i = 0; i < m->size; ++i)
    datafriend_release((DatafriendBox *)m->items[i].value);
  containers_map_clear(m);
}
static inline void datafriend_boxes_free(ContainersMap *m) {
  datafriend_boxes_clear(m);
  containers_map_free(m);
}
typedef struct DatafriendDatabaseInfo {
  size_t refs;
  bool poisoned;
  size_t name_size;
  char name[];
} DatafriendDatabaseInfo;
struct DatafriendView {
  size_t refs;
  DatafriendDatabaseInfo *scope;
  struct DatafriendQuery *source; /* Weak, cleared when the last subscription goes away. */
  DatafriendEntities *ordered; /* Only range results own an ordered list of IDs. */
  ContainersMap facts, entities, attributes;
  DatafriendDatabase *aggregate; /* Weak, set only for the database view. */
  unsigned watching; /* Active public watches sharing this result. */
  bool incomplete;
  bool membership, reset;
};
#include "datafriend_radix.h"
typedef struct DatafriendValues {
  uint32_t refs, offset;
  DatafriendBox *value;
  /* An empty map means exactly one entity. Every uint32_t is a valid ID. */
  uint32_t single;
  DatafriendTree ids; /* Two or more entities, including the first. */
  struct DatafriendValues *next;
} DatafriendValues;
typedef struct DatafriendColumn {
  uint32_t refs, offset;
  DatafriendTree entities, values;
} DatafriendColumn;
typedef struct DatafriendTerm {
  int variable;
  DatafriendBytes constant;
} DatafriendTerm;
typedef struct DatafriendClause {
  DatafriendTerm entity, value;
  uint32_t attribute;
  bool bind_value;
  uint8_t projected;
} DatafriendClause;
typedef struct DatafriendEntityGroup {
  DatafriendTerm entity;
  uint8_t checks[32], count;
} DatafriendEntityGroup;
typedef struct DatafriendRoute DatafriendRoute;
typedef struct DatafriendQuery {
  struct DatafriendQuery *next;
  DatafriendDatabase *ns;
  DatafriendIndex *indexes;
  DatafriendWriter key;
  DatafriendClause *clauses;
  DatafriendEntityGroup *entities;
  uint32_t count, entity_count, projected, partial;
  int predicate;
  bool all, local;
  DatafriendView *result;
  size_t owners;
  uint64_t view_id;
  ContainersMap extra_views; /* shared subscriptions only; range owners have their own IDs */
  DatafriendRoute *routes[32]; /* one slot per clause; aliases share the same route */
  uint64_t resolved;    /* entity variables reachable from constant subjects */
  uint8_t steps[32], step_count; /* reference clauses in dependency order */
  uint8_t pulls[32], pull_count; /* optional projections, parent before child */
  ContainersMap affected;
  bool scheduled, updated;
#ifdef DATAFRIEND_IPC
  struct DatafriendSubscription *subscribers;
  uint64_t remote_id;
#endif
} DatafriendQuery;
struct DatafriendRoute {
  bool general;
  DatafriendRoute *next;
  uint64_t key;
  uint32_t attribute, predicate;
  DatafriendBox *value;
  ContainersMap groups;
};
typedef struct DatafriendSnapshot DatafriendSnapshot;
struct DatafriendStorage {
  DatafriendDatabase *owner; /* Owns the environment, directory lock and flush worker. */
  DatafriendDatabase *batch;
  ContainersMap namespaces; /* Local namespace ID -> borrowed ns. */
  struct DatafriendHost *host;
};
typedef struct DatafriendTraceContext {
  DatafriendEdit edit; /* shallow snapshot, consumed before the caller reuses the edit */
  DatafriendEditTrace *out;
  const ContainersMap *changes;
} DatafriendTraceContext;

struct DatafriendDatabase {
  DatafriendTraceContext *trace;
  struct DatafriendHost *host;
  struct DatafriendClient *client;
  unsigned namespace_users;
  struct DatafriendSubmission *first, *last;
  unsigned queued;
  bool draining;
#ifdef DATAFRIEND_IPC
  bool remote_writable, namespace_owned;
  char remote_error[128];
#endif
  DatafriendStorage *storage; /* NULL for independent and connected databases. */
  uint32_t namespace_id;
  MDB_env *env;
  MDB_dbi db, meta, local;
  bool scoped, batching_local, wire_keys;
  ContainersMap policies;
  ContainersMap *prior_policies; /* Non-owning, only during a schema edit. */
  MDB_txn *local_tx; /* Held only during an explicit local batch. */
  ContainersMap transient; /* Committed boxes to recover if a transaction rolls back. */
  int lock, mode, fd;
  DatafriendDatabaseInfo *scope;
  DatafriendDirectory columns; /* One attribute tree per scope for both index directions. */
  ContainersMap groups, views, general_routes, fixed_routes, predicate_routes;
  ContainersMap predicate_attributes; /* uint32 attribute -> ContainersMap* of route counts. */
  ContainersMap wildcard, affected;
  DatafriendRecords journal;
  size_t presence_bytes;
  uint64_t presence_revision; /* RAM only, independent of the durable journal. */
  uint64_t next_view, next_entity, revision, recomputed, journal_floor;
  uint64_t entity_end; /* Exclusive allocation limit. Higher explicit subjects stay addressable. */
  size_t producer_token;
  bool tracking, flushing;
  unsigned notifying;
  DatafriendBudget *budget;
  uint64_t propagation_start, publication;
  DatafriendWriter resume; /* Unvisited suffixes of published watch IDs. */
  size_t resume_at;
  ContainersMap watches;
  DatafriendView *view;
  bool prefer_view;
  void *network_owner;
  DatafriendFlush flusher;
  DatafriendSnapshot *snapshot;
  const char *error;
#ifdef DATAFRIEND_TESTING
  bool fail_commit;
  pthread_mutex_t test_mutex;
  bool fail_flush;
#endif
};

static inline MDB_val datafriend_disk_key(uint32_t ns, LittlebearRecordId key, uint8_t bytes[DF_DISK_KEY_MAX]) {
  if (ns)
    datafriend_store32(bytes, ns);
  datafriend_database_id(bytes + (ns ? 4 : 0), key);
  return (MDB_val){sizeof(key) + (ns ? 4 : 0), bytes};
}
/* MDB_NOTFOUND also signals the end of this namespace in a forward scan. */
static inline int datafriend_disk_read(uint32_t ns, MDB_val k, LittlebearRecordId *key) {
  if (k.mv_size != (sizeof(*key) + (ns ? 4u : 0u)))
    return MDB_CORRUPTED;
  DatafriendReader r = {datafriend_span(k.mv_data, k.mv_size), false};
  if (ns && datafriend_read32(&r) != ns)
    return MDB_NOTFOUND;
  *key = datafriend_read_id(&r);
  return 0;
}
static inline int datafriend_disk_next(MDB_cursor *cursor, uint32_t ns, MDB_cursor_op op,
                               LittlebearRecordId *key, MDB_val *value) {
  uint8_t bytes[DF_DISK_KEY_MAX];
  MDB_val k = {0};
  if (op == MDB_SET_RANGE)
    k = datafriend_disk_key(ns, *key, bytes);
  int rc = mdb_cursor_get(cursor, &k, value, op);
  return rc ? rc : datafriend_disk_read(ns, k, key);
}
static inline int datafriend_disk_range(MDB_txn *tx, MDB_dbi db, uint32_t ns,
                                LittlebearRecordId low, LittlebearRecordId high, MDB_agg *out) {
  if (!ns && !low && !high)
    return mdb_agg_totals(tx, db, out);
  uint8_t lo[DF_DISK_KEY_MAX], hi[DF_DISK_KEY_MAX];
  MDB_val first = datafriend_disk_key(ns, low, lo);
  MDB_val last = datafriend_disk_key(ns, high ? high : ~(LittlebearRecordId)0, hi);
  return mdb_agg_range(tx, db, &first, NULL, &last, NULL,
                       MDB_RANGE_LOWER_INCL | (high ? 0 : MDB_RANGE_UPPER_INCL), out);
}
typedef struct DatafriendEditItem {
  uint32_t entity, attribute;
  size_t offset, size;
  unsigned op;
  bool deferred, produced, patch;
  DatafriendOwnedValue retained;
} DatafriendEditItem;
bool datafriend_defer_value(DatafriendValue v);
bool *datafriend_instance_diff(DatafriendDatabase *, const DatafriendEdit *, bool patches);
enum { EDIT_SET, EDIT_UNSET, EDIT_RETRACT, EDIT_DELETE, EDIT_OUTPUTS, EDIT_PRODUCER_OPEN, EDIT_PRODUCED_SET };
/* Private storage environment. The caller serializes access and owns
 * the backing callbacks for the lifetime of the database. NULL is fileless. */
DatafriendStorage *datafriend_open_pages(size_t capacity, unsigned page_size, const MDB_page_io *io, DatafriendBuffer *out);
DatafriendDatabase *datafriend_new_database(const uint8_t *, size_t, int, DatafriendBuffer *);
#ifdef DATAFRIEND_IPC
void datafriend_host_close(DatafriendStorage *);
void datafriend_client_close(DatafriendDatabase *);
DatafriendBox *datafriend_host_box(DatafriendDatabase *, DatafriendBytes);
void datafriend_host_changed(DatafriendQuery *, uint64_t);
void datafriend_host_reset(DatafriendQuery *);
void datafriend_host_membership(DatafriendQuery *);
bool datafriend_client_subscribe(DatafriendQuery *);
void datafriend_client_unsubscribe(DatafriendQuery *);
DatafriendStatus datafriend_client_edit(DatafriendDatabase *, DatafriendEdit *, const uint64_t *, size_t);
DatafriendStatus datafriend_client_get(DatafriendDatabase *, uint64_t, DatafriendValue *);
bool datafriend_client_flush(DatafriendDatabase *);
bool datafriend_client_counter(DatafriendDatabase *);
bool datafriend_edit_outputs(DatafriendEdit *, uint32_t, uint32_t, DatafriendValue);
#endif
static inline DatafriendBox *datafriend_fact_box(DatafriendDatabase *s, DatafriendBytes b) {
#ifdef DATAFRIEND_IPC
  if (s->host)
    return datafriend_host_box(s, b);
#else
  (void)s;
#endif
  return datafriend_box_new(b);
}
static inline bool datafriend_policy_field(uint32_t a) {
  return (a >= DF_ATTRIBUTE_LIFETIME && a <= DF_ATTRIBUTE_CARDINALITY) ||
         a == DF_ATTRIBUTE_ID || a == DF_SCHEMA_VERSION;
}
static inline bool datafriend_output_field(uint32_t a) {
  return a >= DF_OUTPUTS && a <= DF_INSTANCE_OUTPUTS;
}
enum { POLICY_TYPE = 255, POLICY_MANY = 256, POLICY_INSTANCE = 512, POLICY_DECLARED = 1024 };
static inline uint32_t datafriend_policy_bits(const DatafriendDatabase *s, const ContainersMap *map, uint32_t a) {
  if (!s->scoped) return DF_SHARED;
  if (datafriend_output_field(a))
    return POLICY_MANY | df_integer_value | (a == DF_OUTPUTS ? DF_LOCAL : DF_TRANSIENT) |
           (a == DF_INSTANCE_OUTPUTS ? POLICY_INSTANCE : 0);
  const ContainersPair *p = containers_map_get(map, a);
  return p ? (uint32_t)p->value : a & DF_SCOPE_MASK;
}
static inline uint32_t datafriend_fact_storage(const DatafriendDatabase *s, uint64_t key) {
  return datafriend_policy_bits(s, &s->policies, (uint32_t)key) & DF_SCOPE_MASK;
}
static inline uint32_t datafriend_previous_storage(const DatafriendDatabase *s, uint64_t key) {
  return datafriend_policy_bits(s, s->prior_policies ? s->prior_policies : &s->policies, (uint32_t)key) & DF_SCOPE_MASK;
}
static inline size_t datafriend_value_limit(uint32_t storage) {
  return storage == DF_LOCAL || storage == DF_TRANSIENT ? DF_LOCAL_VALUE_MAX : DF_PUBLISHED_VALUE_MAX;
}
static inline unsigned datafriend_member_type(DatafriendDatabase *s, const ContainersMap *policies, uint32_t a) {
#ifdef LB_MEMBER_IDS
  uint32_t bits = datafriend_policy_bits(s, policies, a);
  if (bits & POLICY_MANY) return bits & POLICY_TYPE;
#else
  (void)s;
  (void)policies;
  (void)a;
#endif
  return 0;
}
static inline size_t datafriend_attribute_limit(DatafriendDatabase *s, uint32_t a) {
  uint32_t storage = datafriend_fact_storage(s, a);
  if (storage == DF_SHARED && datafriend_member_type(s, &s->policies, a)) return DF_LOCAL_VALUE_MAX;
  return datafriend_value_limit(storage);
}
typedef struct DatafriendMemberDiff {
  DatafriendValue before, after;
  size_t i, j, n, m;
} DatafriendMemberDiff;
DatafriendMemberDiff datafriend_diff_members(DatafriendValue, DatafriendValue);
bool datafriend_next_member_change(DatafriendMemberDiff *, uint64_t *, bool *);
void datafriend_scalar_bytes(uint8_t bytes[9], unsigned type, uint64_t key);
bool datafriend_append_member(DatafriendDatabase *, DatafriendWriter *, unsigned, uint64_t);
bool datafriend_merge_members(DatafriendDatabase *, DatafriendBox *, unsigned, const DatafriendRecord *, size_t, DatafriendWriter *);
DatafriendBox *datafriend_members_box(DatafriendDatabase *, DatafriendWriter *);
bool datafriend_record_decode(DatafriendDatabase *, LittlebearRecordId, DatafriendBytes, DatafriendBytes *);
static inline bool datafriend_fail(DatafriendDatabase *s, const char *message) {
  s->error = message;
  return false;
}
static inline bool datafriend_check(DatafriendDatabase *s, int rc) {
  return rc ? datafriend_fail(s, mdb_strerror(rc)) : true;
}
static inline bool datafriend_memory(DatafriendDatabase *s, bool ok) {
  return ok ? true : datafriend_fail(s, "out of memory");
}
static inline bool datafriend_healthy(DatafriendDatabase *s) {
  return !s->scope->poisoned || datafriend_fail(s, "Datafriend recovery failed; reopen ns");
}
/* In plain namespaces these two bits partition the full key space without
 * assigning storage semantics. Every wire and disk key remains intact. */
static inline DatafriendColumn *datafriend_column_get(const DatafriendDatabase *s, uint32_t a) {
  return datafriend_tree_get(&s->columns.scope[a >> 30], a & ~DF_SCOPE_MASK);
}
static inline DatafriendBox *datafriend_current(DatafriendDatabase *s, uint64_t key) {
  DatafriendColumn *column = datafriend_column_get(s, (uint32_t)key);
  return column ? datafriend_tree_get(&column->entities, key >> 32) : NULL;
}
bool datafriend_column_share(DatafriendDatabase *, uint32_t, DatafriendColumn *);
bool datafriend_column_ensure(DatafriendDatabase *, uint32_t);
DatafriendDirectory datafriend_directory_retain(DatafriendDirectory);
void datafriend_directory_release(DatafriendDirectory *);
static inline uint64_t datafriend_pair_key(uint32_t e, uint32_t a) { return (uint64_t)e << 32 | a; }
static inline void datafriend_changes_clear(DatafriendView *v) {
  containers_map_clear(&v->entities);
  containers_map_clear(&v->attributes);
  v->reset = v->membership = false;
}
static inline void datafriend_database_info_release(DatafriendDatabaseInfo *s) {
  if (s && !--s->refs)
    free(s);
}
DatafriendView *datafriend_view_new(DatafriendDatabaseInfo *);
void datafriend_union_rebuild(DatafriendDatabase *);
void datafriend_union_project(DatafriendDatabase *, DatafriendView *, uint64_t);
void datafriend_union_membership(DatafriendDatabase *, DatafriendView *);
static inline void datafriend_union_changed(DatafriendDatabase *s, DatafriendView *v, uint64_t key) {
  if (s->view && v->watching)
    datafriend_union_project(s, v, key);
}
void datafriend_view_retain(DatafriendView *);
void datafriend_view_release(DatafriendView *);
bool datafriend_view_encode(DatafriendDatabase *, DatafriendView *, DatafriendWriter *);
bool datafriend_wire_subscribe(DatafriendDatabase *, DatafriendBytes, uint64_t *);
bool datafriend_subscribe_direct(DatafriendDatabase *, DatafriendQuerySpec, uint64_t *);
bool datafriend_query_template(DatafriendDatabase *, DatafriendQuerySpec, DatafriendWriter *);
bool datafriend_encode_value(DatafriendWriter *, DatafriendValue, size_t limit);
void datafriend_notify(DatafriendDatabase *, DatafriendBytes);
DatafriendWatch *datafriend_watch_register(DatafriendDatabase *, DatafriendWatch *, DatafriendClosure);
void datafriend_query_release(DatafriendDatabase *, DatafriendQuery *);
void datafriend_ranges_free(DatafriendQuery *);
DatafriendQuery *datafriend_range_source(DatafriendWatch *);
void datafriend_range_remove(DatafriendWatch *);
bool datafriend_ranges_record(DatafriendQuery *, uint64_t, DatafriendBox *);
bool datafriend_ranges_update(DatafriendQuery *, DatafriendWriter *);
void datafriend_notify_reset(DatafriendDatabase *);
void datafriend_watches_free(DatafriendDatabase *);
void datafriend_wire_unsubscribe(DatafriendDatabase *, uint64_t);
void datafriend_queries_free(DatafriendDatabase *);
bool datafriend_evaluate(DatafriendDatabase *, DatafriendQuery *, bool, uint32_t, bool);
bool datafriend_route_changes(DatafriendDatabase *, const ContainersMap *, bool);
void datafriend_routes_reset(DatafriendDatabase *);
DatafriendValues *datafriend_values_find(DatafriendColumn *, DatafriendBytes, uint64_t);
bool datafriend_index_fact(DatafriendDatabase *, uint64_t, DatafriendBox *);
void datafriend_indexes_free(DatafriendDatabase *);
bool datafriend_rebuild(DatafriendDatabase *);
bool datafriend_commit(DatafriendDatabase *, ContainersMap *, const uint64_t *, DatafriendWriter *, bool *);
bool datafriend_fact_decode(DatafriendDatabase *, uint64_t, DatafriendBytes, DatafriendBytes *);
bool datafriend_fact_encode(DatafriendDatabase *, uint64_t, DatafriendBytes, DatafriendWriter *);
bool datafriend_fingerprint(DatafriendDatabase *, MDB_txn *, uint64_t *);
bool datafriend_sync(DatafriendDatabase *, unsigned, DatafriendBytes, DatafriendWriter *);
bool datafriend_sync_apply(DatafriendDatabase *, DatafriendBytes, DatafriendWriter *);
bool datafriend_sync_delta(DatafriendDatabase *, uint64_t, DatafriendWriter *, bool *);
bool datafriend_sync_apply_delta(DatafriendDatabase *, DatafriendBytes, DatafriendWriter *, bool *);
void datafriend_sync_cancel(DatafriendDatabase *);
#endif
