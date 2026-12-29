#ifndef LB_INDEX_H
#define LB_INDEX_H
#include "../containers/radix.h"
#include "record_id.h"
#ifndef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#endif
#include "../third_party/xxhash/xxhash.h"
#define LB_OFFSET_MASK UINT64_C(0x0000FFFFFFFFFFFF)
/* The store owns one pool shared by all namespace indexes. Record values
 * are non-owning file locations. Store writes use a unique live root. */
typedef ct_radix lb_index;
static inline uint64_t lb_vpointer(uint64_t offset, uint16_t size) {
  return (offset & LB_OFFSET_MASK) | ((uint64_t)size << 48);
}
static inline uint64_t lb_voffset(uint64_t p) {
  return p & LB_OFFSET_MASK;
}
static inline uint16_t lb_vsize(uint64_t p) {
  return (uint16_t)(p >> 48);
}
static inline uint64_t lb_key_hash(uint64_t k) {
  uint8_t b[8];
  unsigned i;
  for (i = 0; i < 8; ++i)
    b[i] = (uint8_t)(k >> (56 - 8 * i));
  return XXH64(b, sizeof(b), 0);
}
static inline lb_index lb_index_create(ct_pool *pool) {
  return ct_radix_create(pool);
}
#ifdef LB_MEMBER_IDS
#include "member_index.h"
#else
static inline void lb_index_destroy(lb_index *h) {
  ct_radix_destroy(h);
}
static inline bool lb_index_find(const lb_index *h, uint64_t k, ct_record *out) {
  return ct_radix_get(h, k, out);
}
static inline uint64_t lb_index_get(const lb_index *h, uint64_t k) {
  ct_record r;
  return lb_index_find(h, k, &r) ? r.value : 0;
}
static inline bool lb_index_replace(lb_index *h, uint64_t k, uint64_t value, uint64_t hash) {
  return ct_radix_replace(h, (ct_record){k, value, hash});
}
static inline int lb_index_set(lb_index *h, uint64_t k, uint64_t value, uint64_t hash) {
  return ct_radix_set(h, (ct_record){k, value, hash});
}
static inline int lb_index_erase(lb_index *h, uint64_t k) {
  return ct_radix_erase(h, k);
}
static inline ct_summary lb_index_summary(const lb_index *h, ct_range r) {
  return ct_radix_summary(h, r);
}
static inline bool lb_index_select(const lb_index *h, uint64_t n, ct_record *out) {
  return ct_radix_select(h, n, out);
}
static inline bool lb_index_select_id(const lb_index *t, uint64_t rank, lb_record_id *id) {
  ct_record r;
  if (!lb_index_select(t, rank, &r)) return false;
  *id = r.key;
  return true;
}
#endif
#endif
