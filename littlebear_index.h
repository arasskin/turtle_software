#ifndef LITTLEBEAR_INDEX_H
#define LITTLEBEAR_INDEX_H
#include "containers_radix.h"
#include "littlebear_record_id.h"
#ifndef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#endif
#include "third_party/xxhash/xxhash.h"
#define LB_OFFSET_MASK UINT64_C(0x0000FFFFFFFFFFFF)
/* The store owns one pool shared by all namespace indexes. Record values
 * are non-owning file locations. Store writes use a unique live root. */
typedef ContainersRadix LittlebearIndex;
static inline uint64_t littlebear_vpointer(uint64_t offset, uint16_t size) {
  return (offset & LB_OFFSET_MASK) | ((uint64_t)size << 48);
}
static inline uint64_t littlebear_voffset(uint64_t p) {
  return p & LB_OFFSET_MASK;
}
static inline uint16_t littlebear_vsize(uint64_t p) {
  return (uint16_t)(p >> 48);
}
static inline uint64_t littlebear_key_hash(uint64_t k) {
  uint8_t b[8];
  unsigned i;
  for (i = 0; i < 8; ++i)
    b[i] = (uint8_t)(k >> (56 - 8 * i));
  return XXH64(b, sizeof(b), 0);
}
static inline LittlebearIndex littlebear_index_create(ContainersPool *pool) {
  return containers_radix_create(pool);
}
#ifdef LB_MEMBER_IDS
#include "littlebear_member_index.h"
#else
static inline void littlebear_index_destroy(LittlebearIndex *h) {
  containers_radix_destroy(h);
}
static inline bool littlebear_index_find(const LittlebearIndex *h, uint64_t k, ContainersRecord *out) {
  return containers_radix_get(h, k, out);
}
static inline uint64_t littlebear_index_get(const LittlebearIndex *h, uint64_t k) {
  ContainersRecord r;
  return littlebear_index_find(h, k, &r) ? r.value : 0;
}
static inline bool littlebear_index_replace(LittlebearIndex *h, uint64_t k, uint64_t value, uint64_t hash) {
  return containers_radix_replace(h, (ContainersRecord){k, value, hash});
}
static inline int littlebear_index_set(LittlebearIndex *h, uint64_t k, uint64_t value, uint64_t hash) {
  return containers_radix_set(h, (ContainersRecord){k, value, hash});
}
static inline int littlebear_index_erase(LittlebearIndex *h, uint64_t k) {
  return containers_radix_erase(h, k);
}
static inline ContainersSummary littlebear_index_summary(const LittlebearIndex *h, ContainersRange r) {
  return containers_radix_summary(h, r);
}
static inline bool littlebear_index_select(const LittlebearIndex *h, uint64_t n, ContainersRecord *out) {
  return containers_radix_select(h, n, out);
}
static inline bool littlebear_index_select_id(const LittlebearIndex *t, uint64_t rank, LittlebearRecordId *id) {
  ContainersRecord r;
  if (!littlebear_index_select(t, rank, &r)) return false;
  *id = r.key;
  return true;
}
#endif
#endif
