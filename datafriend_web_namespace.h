#ifndef DATAFRIEND_WEB_NAMESPACE_H
#define DATAFRIEND_WEB_NAMESPACE_H
#include "datafriend_web_common.h"
#include "datafriend_web_db.h"
#include "datafriend_web_flush.h"
#include "lmdb.h"
typedef struct DatafriendWebBox {
  size_t refs;
  uint64_t hash;
  size_t size;
  uint8_t data[];
} DatafriendWebBox;
static inline DatafriendWebBytes datafriend_web_box_bytes(const DatafriendWebBox *v) { return datafriend_web_span(v->data, v->size); }
static inline DatafriendWebBox *datafriend_web_box_new(DatafriendWebBytes bytes) {
  if (bytes.size > SIZE_MAX - sizeof(DatafriendWebBox))
    return NULL;
  DatafriendWebBox *v = DATAFRIEND_WEB_MALLOC(sizeof(*v) + bytes.size);
  if (!v)
    return NULL;
  v->refs = 1;
  v->hash = datafriend_web_hash(bytes);
  v->size = bytes.size;
  if (bytes.size)
    memcpy(v->data, bytes.data, bytes.size);
  return v;
}
static inline DatafriendWebBox *datafriend_web_retain(DatafriendWebBox *v) {
  if (v)
    ++v->refs;
  return v;
}
static inline void datafriend_web_release(DatafriendWebBox *v) {
  if (v && !--v->refs)
    free(v);
}
static inline bool datafriend_web_box_equal(const DatafriendWebBox *a, const DatafriendWebBox *b) {
  return a == b || (a && b && a->hash == b->hash && datafriend_web_equal(datafriend_web_box_bytes(a), datafriend_web_box_bytes(b)));
}
static inline void datafriend_web_boxes_clear(ContainersMap *m) {
  for (size_t i = 0; i < m->size; ++i)
    datafriend_web_release((DatafriendWebBox *)m->items[i].value);
  containers_map_clear(m);
}
static inline void datafriend_web_boxes_free(ContainersMap *m) {
  datafriend_web_boxes_clear(m);
  containers_map_free(m);
}
typedef struct DatafriendWebScope {
  size_t refs;
  bool poisoned;
  size_t name_size;
  char name[];
} DatafriendWebScope;
struct DatafriendWebView {
  size_t refs;
  DatafriendWebScope *scope;
  ContainersMap facts, entities, attributes;
  bool membership, reset;
};
typedef struct DatafriendWebValues {
  DatafriendWebBox *value;
  ContainersMap ids;
  struct DatafriendWebValues *next;
} DatafriendWebValues;
typedef struct DatafriendWebColumn {
  ContainersMap entities, values;
} DatafriendWebColumn;
typedef struct DatafriendWebTerm {
  int variable;
  DatafriendWebBytes constant;
} DatafriendWebTerm;
typedef struct DatafriendWebClause {
  DatafriendWebTerm entity, value;
  uint32_t attribute;
  bool bind_value, projected;
} DatafriendWebClause;
typedef struct DatafriendWebEntityGroup {
  DatafriendWebTerm entity;
  uint8_t checks[32], count;
} DatafriendWebEntityGroup;
typedef struct DatafriendWebRoute DatafriendWebRoute;
typedef struct DatafriendWebQuery {
  struct DatafriendWebQuery *next;
  DatafriendWebWriter key;
  DatafriendWebClause *clauses;
  DatafriendWebEntityGroup *entities;
  uint32_t count, entity_count, projected;
  int predicate;
  bool all, local;
  DatafriendWebView *result;
  size_t owners;
  DatafriendWebRoute *routes[32];
  uint32_t route_count;
  ContainersMap affected;
  bool scheduled, updated;
} DatafriendWebQuery;
struct DatafriendWebRoute {
  DatafriendWebRoute *next;
  uint64_t key;
  uint32_t attribute, predicate;
  DatafriendWebBox *value;
  ContainersMap groups;
};
typedef struct DatafriendWebSnapshot DatafriendWebSnapshot;
struct DatafriendWebDatabase {
  MDB_env *env;
  MDB_dbi db, meta;
  int lock, mode, fd;
  DatafriendWebScope *scope;
  DatafriendWebColumn columns[DF_ATTRIBUTE_COUNT];
  ContainersMap groups, views, general_routes, fixed_routes, predicate_routes;
  ContainersMap predicate_attributes[DF_ATTRIBUTE_COUNT];
  ContainersMap wildcard, journal, affected;
  uint64_t next_view, next_entity, revision, recomputed, journal_floor;
  bool tracking, flushing, notifying;
  ContainersMap watches;
  void *network_owner;
  DatafriendWebFlush flusher;
  DatafriendWebSnapshot *snapshot;
  const char *error;
#ifdef DATAFRIEND_TESTING
  bool fail_commit;
  pthread_mutex_t test_mutex;
  bool fail_flush;
#endif
};
static inline bool datafriend_web_fail(DatafriendWebDatabase *s, const char *message) {
  s->error = message;
  return false;
}
static inline bool datafriend_web_check(DatafriendWebDatabase *s, int rc) {
  return rc ? datafriend_web_fail(s, mdb_strerror(rc)) : true;
}
static inline bool datafriend_web_memory(DatafriendWebDatabase *s, bool ok) {
  return ok ? true : datafriend_web_fail(s, "out of memory");
}
static inline bool datafriend_web_healthy(DatafriendWebDatabase *s) {
  return !s->scope->poisoned || datafriend_web_fail(s, "Datafriend recovery failed; reopen ns");
}
static inline DatafriendWebBox *datafriend_web_current(DatafriendWebDatabase *s, uint64_t key) {
  size_t a = datafriend_web_attribute_index((uint32_t)key);
  if (a >= DF_ATTRIBUTE_COUNT)
    return NULL;
  ContainersPair *p = containers_map_get(&s->columns[a].entities, key >> 32);
  return p ? (DatafriendWebBox *)p->value : NULL;
}
static inline uint64_t datafriend_web_pair_key(uint32_t e, uint32_t a) { return (uint64_t)e << 32 | a; }
static inline void datafriend_web_changes_clear(DatafriendWebView *v) {
  containers_map_clear(&v->entities);
  containers_map_clear(&v->attributes);
  v->reset = v->membership = false;
}
static inline void datafriend_web_scope_release(DatafriendWebScope *s) {
  if (s && !--s->refs)
    free(s);
}
DatafriendWebView *datafriend_web_view_new(DatafriendWebScope *);
void datafriend_web_view_retain(DatafriendWebView *);
void datafriend_web_view_release(DatafriendWebView *);
bool datafriend_web_view_encode(DatafriendWebDatabase *, DatafriendWebView *, DatafriendWebWriter *);
bool datafriend_web_subscribe(DatafriendWebDatabase *, DatafriendWebBytes, uint64_t *);
bool datafriend_web_subscribe_direct(DatafriendWebDatabase *, DatafriendWebQuerySpec, uint64_t *);
bool datafriend_web_encode_value(DatafriendWebWriter *, DatafriendWebValue);
void datafriend_web_notify(DatafriendWebDatabase *, DatafriendWebBytes);
void datafriend_web_notify_reset(DatafriendWebDatabase *);
void datafriend_web_watches_free(DatafriendWebDatabase *);
void datafriend_web_unsubscribe(DatafriendWebDatabase *, uint64_t);
void datafriend_web_queries_free(DatafriendWebDatabase *);
bool datafriend_web_evaluate(DatafriendWebDatabase *, DatafriendWebQuery *, bool, uint32_t, bool);
bool datafriend_web_route_changes(DatafriendWebDatabase *, const ContainersMap *, bool);
void datafriend_web_routes_reset(DatafriendWebDatabase *);
DatafriendWebValues *datafriend_web_values_find(DatafriendWebColumn *, DatafriendWebBytes, uint64_t);
bool datafriend_web_index(DatafriendWebDatabase *, uint64_t, DatafriendWebBox *);
void datafriend_web_indexes_free(DatafriendWebDatabase *);
bool datafriend_web_rebuild(DatafriendWebDatabase *);
bool datafriend_web_commit(DatafriendWebDatabase *, ContainersMap *, const uint64_t *, DatafriendWebWriter *, bool *);
bool datafriend_web_fact_decode(DatafriendWebDatabase *, uint64_t, DatafriendWebBytes, DatafriendWebBytes *);
bool datafriend_web_fact_encode(DatafriendWebDatabase *, uint64_t, DatafriendWebBytes, DatafriendWebWriter *);
bool datafriend_web_fingerprint(DatafriendWebDatabase *, MDB_txn *, uint64_t *);
bool datafriend_web_sync(DatafriendWebDatabase *, unsigned, DatafriendWebBytes, DatafriendWebWriter *);
bool datafriend_web_sync_apply(DatafriendWebDatabase *, DatafriendWebBytes, DatafriendWebWriter *);
bool datafriend_web_sync_delta(DatafriendWebDatabase *, uint64_t, DatafriendWebWriter *, bool *);
bool datafriend_web_sync_apply_delta(DatafriendWebDatabase *, DatafriendWebBytes, DatafriendWebWriter *, bool *);
void datafriend_web_sync_cancel(DatafriendWebDatabase *);
#endif
