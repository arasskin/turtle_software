#ifndef CONTAINERS_POOL_H
#define CONTAINERS_POOL_H
#include "containers_base.h"
enum { CT_CHUNK_BYTES = 65536, CT_MAX_SLAB_BYTES = 4096 };
/* Each size class owns chunks of equal-sized slabs. Only the tree interprets
 * a live slab as a node. A free slab stores the next free pointer. */
typedef struct ContainersChunk {
  struct ContainersChunk *prev, *next, *all_prev, *all_next;
  void *free_slabs;
  size_t slab_bytes, issued, live, capacity;
} ContainersChunk;
typedef struct ContainersSizeClass {
  ContainersChunk *available, *all, *spare;
} ContainersSizeClass;
typedef struct ContainersPoolStats {
  size_t reserved_bytes, peak_reserved_bytes, live_bytes, allocations, chunk_allocations, chunk_frees,
      fallback_allocations, fallback_live_bytes;
} ContainersPoolStats;
typedef struct ContainersPool {
  ContainersSizeClass classes[64];
  ContainersPoolStats stats;
  ContainersAllocateFn allocate;
} ContainersPool;
static inline void *containers_system_allocate(size_t alignment, size_t bytes) {
  void *p = NULL;
  if (!alignment)
    return CONTAINERS_MALLOC(bytes);
  return posix_memalign(&p, alignment, bytes) == 0 ? p : NULL;
}
static inline size_t containers_class_id(size_t bytes) {
  /* Sizes follow the wide tree's 24-byte header and 25% slot capacity growth. */
  static const uint8_t table[513] = {
      0,  0,  0,  0,  0, 0, 0, 1, 2, 3,  4, 5, 0,  6, 0, 7, 0,  0,  8,  0,  0, 9, 0,  0, 0, 10, 0,
      0,  0,  0,  11, 0, 0, 0, 0, 0, 12, 0, 0, 0,  0, 0, 0, 0,  13, 0,  0,  0, 0, 0,  0, 0, 0,  0,
      14, 0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 15, 0, 0, 0, 0,  0,  0,  0,  0, 0, 0,  0, 0, 0,  0,
      16, 0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  17, 0, 0, 0,  0, 0, 0,  0,
      0,  0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 18, 0,  0,  0,  0, 0, 0,  0, 0, 0,  0,
      0,  0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  19, 0, 0, 0,  0, 0, 0,  0,
      0,  0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  0,  0, 0, 0,  0, 0, 0,  0,
      0,  0,  20, 0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  0,  0, 0, 0,  0, 0, 0,  0,
      0,  0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  0,  0, 0, 21, 0, 0, 0,  0,
      0,  0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  0,  0, 0, 0,  0, 0, 0,  0,
      0,  0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  0,  0, 0, 0,  0, 0, 0,  22,
      0,  0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  0,  0, 0, 0,  0, 0, 0,  0,
      0,  0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  0,  0, 0, 0,  0, 0, 0,  0,
      0,  0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  23, 0,  0, 0, 0,  0, 0, 0,  0,
      0,  0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  0,  0, 0, 0,  0, 0, 0,  0,
      0,  0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  0,  0, 0, 0,  0, 0, 0,  0,
      0,  0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  0,  0, 0, 0,  0, 0, 0,  0,
      0,  24, 0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  0,  0, 0, 0,  0, 0, 0,  0,
      0,  0,  0,  0,  0, 0, 0, 0, 0, 0,  0, 0, 0,  0, 0, 0, 0,  0,  0,  0,  0, 0, 0,  0, 0, 0,  0};
  return bytes <= CT_MAX_SLAB_BYTES && bytes % 8 == 0 ? table[bytes / 8] : 0;
}
static inline size_t containers_chunk_offset(void) { return (sizeof(ContainersChunk) + 7) & ~(size_t)7; }
static inline void containers_pool_init(ContainersPool *p, ContainersAllocateFn fn) {
  memset(p, 0, sizeof(*p));
  p->allocate = fn ? fn : containers_system_allocate;
}
static inline void containers_available_add(ContainersSizeClass *cls, ContainersChunk *chunk) {
  chunk->prev = NULL;
  chunk->next = cls->available;
  if (chunk->next)
    chunk->next->prev = chunk;
  cls->available = chunk;
}
static inline void containers_available_remove(ContainersSizeClass *cls, ContainersChunk *chunk) {
  if (chunk->prev)
    chunk->prev->next = chunk->next;
  else
    cls->available = chunk->next;
  if (chunk->next)
    chunk->next->prev = chunk->prev;
  chunk->prev = chunk->next = NULL;
}
static inline void containers_pool_peak(ContainersPool *p) {
  if (p->stats.reserved_bytes > p->stats.peak_reserved_bytes)
    p->stats.peak_reserved_bytes = p->stats.reserved_bytes;
}
static inline ContainersChunk *containers_chunk_make(ContainersPool *p, ContainersSizeClass *cls, size_t bytes) {
  ContainersChunk *chunk = (ContainersChunk *)p->allocate(CT_CHUNK_BYTES, CT_CHUNK_BYTES);
  if (!chunk)
    return NULL;
  memset(chunk, 0, sizeof(*chunk));
  chunk->slab_bytes = bytes;
  chunk->capacity = (CT_CHUNK_BYTES - containers_chunk_offset()) / bytes;
  chunk->all_next = cls->all;
  if (cls->all)
    cls->all->all_prev = chunk;
  cls->all = chunk;
  containers_available_add(cls, chunk);
  p->stats.reserved_bytes += CT_CHUNK_BYTES;
  ++p->stats.chunk_allocations;
  containers_pool_peak(p);
  return chunk;
}
static inline void containers_chunk_drop(ContainersPool *p, ContainersSizeClass *cls, ContainersChunk *chunk) {
  assert(!chunk->live);
  containers_available_remove(cls, chunk);
  if (chunk->all_prev)
    chunk->all_prev->all_next = chunk->all_next;
  else
    cls->all = chunk->all_next;
  if (chunk->all_next)
    chunk->all_next->all_prev = chunk->all_prev;
  if (cls->spare == chunk)
    cls->spare = NULL;
  free(chunk);
  p->stats.reserved_bytes -= CT_CHUNK_BYTES;
  ++p->stats.chunk_frees;
}
static inline void *containers_pool_allocate(ContainersPool *p, size_t bytes) {
  size_t id = containers_class_id(bytes);
  ContainersSizeClass *cls;
  ContainersChunk *chunk;
  void *out;
  if (!p->allocate)
    p->allocate = containers_system_allocate;
  if (!id) {
    out = p->allocate(0, bytes);
    if (!out)
      return NULL;
    ++p->stats.allocations;
    p->stats.live_bytes += bytes;
    ++p->stats.fallback_allocations;
    p->stats.fallback_live_bytes += bytes;
    p->stats.reserved_bytes += bytes;
    containers_pool_peak(p);
    return out;
  }
  cls = &p->classes[id];
  chunk = cls->available ? cls->available : containers_chunk_make(p, cls, bytes);
  if (!chunk)
    return NULL;
  ++p->stats.allocations;
  p->stats.live_bytes += bytes;
  assert(chunk->slab_bytes == bytes);
  if (cls->spare == chunk)
    cls->spare = NULL;
  if (chunk->free_slabs) {
    out = chunk->free_slabs;
    memcpy(&chunk->free_slabs, out, sizeof(void *));
  } else
    out = (char *)chunk + containers_chunk_offset() + (chunk->issued++) * bytes;
  if (++chunk->live == chunk->capacity)
    containers_available_remove(cls, chunk);
  return out;
}
static inline void containers_pool_deallocate(ContainersPool *p, void *memory, size_t bytes) {
  size_t id = containers_class_id(bytes);
  ContainersChunk *chunk;
  ContainersSizeClass *cls;
  assert(memory && p->stats.live_bytes >= bytes);
  p->stats.live_bytes -= bytes;
  if (!id) {
    free(memory);
    p->stats.reserved_bytes -= bytes;
    p->stats.fallback_live_bytes -= bytes;
    return;
  }
  chunk = (ContainersChunk *)((uintptr_t)memory & ~(uintptr_t)(CT_CHUNK_BYTES - 1));
  cls = &p->classes[id];
  assert(chunk->slab_bytes == bytes && chunk->live);
  if (chunk->live == chunk->capacity)
    containers_available_add(cls, chunk);
  memcpy(memory, &chunk->free_slabs, sizeof(void *));
  chunk->free_slabs = memory;
  if (--chunk->live == 0) {
    if (cls->spare)
      containers_chunk_drop(p, cls, chunk);
    else
      cls->spare = chunk;
  }
}
static inline void containers_pool_trim(ContainersPool *p) {
  size_t i;
  for (i = 0; i < 64; ++i)
    if (p->classes[i].spare)
      containers_chunk_drop(p, &p->classes[i], p->classes[i].spare);
}
static inline void containers_pool_destroy(ContainersPool *p) {
  assert(!p->stats.live_bytes);
  containers_pool_trim(p);
}
#endif
