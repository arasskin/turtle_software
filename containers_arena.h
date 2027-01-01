#ifndef CONTAINERS_ARENA_H
#define CONTAINERS_ARENA_H
#include "containers_base.h"
typedef struct ContainersFreeSlot {
  int next_index;
} ContainersFreeSlot;
typedef struct ContainersArena {
  uint8_t *start;
  int high_watermark_index, size;
  size_t slab_size;
  ContainersFreeSlot free_slab_head;
} ContainersArena;
static inline bool containers_arena_bad(const ContainersArena *a) { return !a->start; }
static inline ContainersArena containers_arena_create(size_t slab_size, int bytes) {
  ContainersArena a = CT_ZERO;
  a.free_slab_head.next_index = -1;
  if (slab_size < sizeof(ContainersFreeSlot) || slab_size % sizeof(int) || bytes <= 0 ||
      slab_size > (size_t)bytes)
    return a;
  a.start = (uint8_t *)CONTAINERS_MALLOC((size_t)bytes);
  a.size = bytes / (int)slab_size;
  a.slab_size = slab_size;
  return a;
}
static inline void containers_arena_destroy(ContainersArena *a) {
  free(a->start);
  memset(a, 0, sizeof(*a));
  a->free_slab_head.next_index = -1;
}
static inline bool containers_arena_grow(ContainersArena *a) {
  int size;
  void *memory;
  if (!a->start || a->size <= 0 || a->size > INT_MAX / 2 ||
      a->slab_size > SIZE_MAX / ((size_t)a->size * 2))
    return false;
  size = a->size * 2;
  memory = CONTAINERS_REALLOC(a->start, (size_t)size * a->slab_size);
  if (!memory)
    return false;
  a->start = (uint8_t *)memory;
  a->size = size;
  return true;
}
static inline void *containers_arena_at(ContainersArena *a, int index) {
  return a->start + (size_t)index * a->slab_size;
}
static inline int containers_arena_reserve(ContainersArena *a) {
  int index;
  if (!a->start)
    return -1;
  index = a->free_slab_head.next_index;
  if (index != -1) {
    a->free_slab_head.next_index = ((ContainersFreeSlot *)containers_arena_at(a, index))->next_index;
    return index;
  }
  if (a->high_watermark_index < a->size || containers_arena_grow(a))
    return a->high_watermark_index++;
  return -1;
}
static inline void containers_arena_release(ContainersArena *a, int index) {
  ContainersFreeSlot *s = (ContainersFreeSlot *)containers_arena_at(a, index);
  s->next_index = a->free_slab_head.next_index;
  a->free_slab_head.next_index = index;
}
#endif
