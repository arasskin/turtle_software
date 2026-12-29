#ifndef DF_RECORDS_H
#define DF_RECORDS_H
#include "../littlebear/record_id.h"

/* Physical keys are ordered exactly as Littlebear's ranges. The namespace
 * prefix is local to LMDB and never participates in a fingerprint. */
enum { DF_DISK_KEY_MAX = 4 + sizeof(lb_record_id) };
static inline uint64_t df_primary(lb_record_id id) {
#ifdef LB_MEMBER_IDS
  return id >> 64;
#else
  return id;
#endif
}
static inline uint64_t df_member(lb_record_id id) {
#ifdef LB_MEMBER_IDS
  return (uint64_t)id;
#else
  (void)id;
  return 0;
#endif
}
static inline lb_record_id df_record_key(uint64_t primary, uint64_t member) {
#ifdef LB_MEMBER_IDS
  return lb_pair(primary, member);
#else
  (void)member;
  return primary;
#endif
}
static inline void df_store_id(uint8_t *p, lb_record_id id) {
  df_store64(p, df_primary(id));
#ifdef LB_MEMBER_IDS
  df_store64(p + 8, df_member(id));
#endif
}
static inline void df_write_id(df_writer *w, lb_record_id id) {
  uint8_t bytes[sizeof(id)];
  df_store_id(bytes, id);
  df_append(w, bytes, sizeof(bytes));
}
static inline lb_record_id df_read_id(df_reader *r) {
  uint64_t primary = df_read64(r);
#ifdef LB_MEMBER_IDS
  return lb_pair(primary, df_read64(r));
#else
  return primary;
#endif
}

/* A dense list for sorting and transfer, indexed by full record identity.
 * ct_map holds one-based chain heads. A hash collision never aliases IDs. */
typedef struct df_record {
  lb_record_id key;
  uintptr_t value;
  size_t next;
} df_record;
typedef struct df_records {
  df_record *items;
  size_t size, capacity;
  ct_map heads;
} df_records;
static inline uint64_t df_bucket(lb_record_id id) {
  return df_primary(id) ^ ct_mix(df_member(id));
}
static inline df_record *df_records_get(const df_records *m, lb_record_id id) {
  ct_pair *head = ct_map_get(&m->heads, df_bucket(id));
  for (size_t i = head ? head->value : 0; i; i = m->items[i - 1].next)
    if (m->items[i - 1].key == id) return &m->items[i - 1];
  return NULL;
}
static inline bool df_records_reserve(df_records *m, size_t count) {
  return ct_array_reserve(&m->items, &m->capacity, count, sizeof(*m->items)) &&
         ct_map_reserve(&m->heads, count);
}
static inline bool df_records_put(df_records *m, lb_record_id id, uintptr_t value) {
  df_record *old = df_records_get(m, id);
  if (old) {
    old->value = value;
    return true;
  }
  if (!df_records_reserve(m, m->size + 1)) return false;
  uint64_t k = df_bucket(id);
  ct_pair *head = ct_map_get(&m->heads, k);
  m->items[m->size] = (df_record){id, value, head ? head->value : 0};
  return ct_map_put(&m->heads, k, ++m->size);
}
static inline void df_records_clear(df_records *m) {
  ct_map_clear(&m->heads);
  m->size = 0;
}
static inline void df_records_free(df_records *m) {
  free(m->items);
  ct_map_free(&m->heads);
  *m = (df_records){0};
}
static inline int df_record_compare(const void *a, const void *b) {
  lb_record_id x = ((const df_record *)a)->key, y = ((const df_record *)b)->key;
  return (x > y) - (x < y);
}
#endif
