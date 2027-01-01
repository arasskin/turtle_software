#ifndef DATAFRIEND_RECORDS_H
#define DATAFRIEND_RECORDS_H
#include "littlebear_record_id.h"

/* Physical keys are ordered exactly as Littlebear's ranges. The namespace
 * prefix is local to LMDB and never participates in a fingerprint. */
enum { DF_DISK_KEY_MAX = 4 + sizeof(LittlebearRecordId) };
static inline uint64_t datafriend_primary(LittlebearRecordId id) {
#ifdef LB_MEMBER_IDS
  return id >> 64;
#else
  return id;
#endif
}
static inline uint64_t datafriend_member(LittlebearRecordId id) {
#ifdef LB_MEMBER_IDS
  return (uint64_t)id;
#else
  (void)id;
  return 0;
#endif
}
static inline LittlebearRecordId datafriend_record_key(uint64_t primary, uint64_t member) {
#ifdef LB_MEMBER_IDS
  return littlebear_pair(primary, member);
#else
  (void)member;
  return primary;
#endif
}
static inline void datafriend_database_id(uint8_t *p, LittlebearRecordId id) {
  datafriend_store64(p, datafriend_primary(id));
#ifdef LB_MEMBER_IDS
  datafriend_store64(p + 8, datafriend_member(id));
#endif
}
static inline void datafriend_write_id(DatafriendWriter *w, LittlebearRecordId id) {
  uint8_t bytes[sizeof(id)];
  datafriend_database_id(bytes, id);
  datafriend_append(w, bytes, sizeof(bytes));
}
static inline LittlebearRecordId datafriend_read_id(DatafriendReader *r) {
  uint64_t primary = datafriend_read64(r);
#ifdef LB_MEMBER_IDS
  return littlebear_pair(primary, datafriend_read64(r));
#else
  return primary;
#endif
}

/* A dense list for sorting and transfer, indexed by full record identity.
 * ContainersMap holds one-based chain heads. A hash collision never aliases IDs. */
typedef struct DatafriendRecord {
  LittlebearRecordId key;
  uintptr_t value;
  size_t next;
} DatafriendRecord;
typedef struct DatafriendRecords {
  DatafriendRecord *items;
  size_t size, capacity;
  ContainersMap heads;
} DatafriendRecords;
static inline uint64_t datafriend_bucket(LittlebearRecordId id) {
  return datafriend_primary(id) ^ containers_mix(datafriend_member(id));
}
static inline DatafriendRecord *datafriend_records_get(const DatafriendRecords *m, LittlebearRecordId id) {
  ContainersPair *head = containers_map_get(&m->heads, datafriend_bucket(id));
  for (size_t i = head ? head->value : 0; i; i = m->items[i - 1].next)
    if (m->items[i - 1].key == id) return &m->items[i - 1];
  return NULL;
}
static inline bool datafriend_records_reserve(DatafriendRecords *m, size_t count) {
  return containers_array_reserve(&m->items, &m->capacity, count, sizeof(*m->items)) &&
         containers_map_reserve(&m->heads, count);
}
static inline bool datafriend_records_put(DatafriendRecords *m, LittlebearRecordId id, uintptr_t value) {
  DatafriendRecord *old = datafriend_records_get(m, id);
  if (old) {
    old->value = value;
    return true;
  }
  if (!datafriend_records_reserve(m, m->size + 1)) return false;
  uint64_t k = datafriend_bucket(id);
  ContainersPair *head = containers_map_get(&m->heads, k);
  m->items[m->size] = (DatafriendRecord){id, value, head ? head->value : 0};
  return containers_map_put(&m->heads, k, ++m->size);
}
static inline void datafriend_records_clear(DatafriendRecords *m) {
  containers_map_clear(&m->heads);
  m->size = 0;
}
static inline void datafriend_records_free(DatafriendRecords *m) {
  free(m->items);
  containers_map_free(&m->heads);
  *m = (DatafriendRecords){0};
}
static inline int datafriend_record_compare(const void *a, const void *b) {
  LittlebearRecordId x = ((const DatafriendRecord *)a)->key, y = ((const DatafriendRecord *)b)->key;
  return (x > y) - (x < y);
}
#endif
