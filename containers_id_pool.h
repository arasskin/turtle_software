#ifndef CONTAINERS_ID_POOL_H
#define CONTAINERS_ID_POOL_H
#include "containers_array.h"
#include <assert.h>

/* Single owner of [first, end). Zero signals exhaustion. The exclusive
 * end and cursor can reach 2^32 so UINT32_MAX is a usable ID. */
typedef struct ContainersIdPool {
  uint64_t first, next, end;
  uint32_t *available;
  size_t count, capacity;
} ContainersIdPool;

static inline ContainersIdPool containers_id_pool_create(uint32_t first, uint64_t end) {
  ContainersIdPool p = {0};
  if (first && first < end && end <= (uint64_t)UINT32_MAX + 1) {
    p.first = p.next = first;
    p.end = end;
  }
  return p;
}

static inline uint32_t containers_id_pool_allocate(ContainersIdPool *p) {
  if (p->count)
    return p->available[--p->count];
  if (p->next == p->end)
    return 0;
  return (uint32_t)p->next++;
}

/* Release a live ID exactly once. If free-list growth fails, the caller
 * still owns the ID. Releasing in reverse allocation order needs no list. */
static inline bool containers_id_pool_release(ContainersIdPool *p, uint32_t id) {
  if (id < p->first || id >= p->next)
    return false;
#ifndef NDEBUG
  for (size_t i = 0; i < p->count; ++i)
    assert(p->available[i] != id);
#endif
  if (id == p->next - 1) {
    --p->next;
    return true;
  }
  if (!containers_array_reserve(&p->available, &p->capacity, p->count + 1, sizeof(*p->available)))
    return false;
  p->available[p->count++] = id;
  return true;
}

/* All outstanding IDs become invalid. Keep storage for the next batch. */
static inline void containers_id_pool_reset(ContainersIdPool *p) {
  p->next = p->first;
  p->count = 0;
}

static inline void containers_id_pool_destroy(ContainersIdPool *p) {
  free(p->available);
  memset(p, 0, sizeof(*p));
}
#endif
