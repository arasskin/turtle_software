#ifndef CONTAINERS_MAP_H
#define CONTAINERS_MAP_H
#include "containers_array.h"
/* Dense entries plus 32-bit bucket positions. Zero means empty, so all 64-bit
 * keys are valid. Erase backward-shifts buckets and swaps the last dense entry.
 * No tombstones, per-entry allocations, or sparse-array iteration. */
typedef struct ContainersPair {
  uint64_t key;
  uintptr_t value;
} ContainersPair;
typedef struct ContainersMap {
  ContainersPair *items;
  uint32_t *slots;
  size_t size, capacity, buckets;
} ContainersMap;
static inline uint64_t containers_mix(uint64_t x) {
  x ^= x >> 30;
  x *= UINT64_C(0xbf58476d1ce4e5b9);
  x ^= x >> 27;
  x *= UINT64_C(0x94d049bb133111eb);
  return x ^ (x >> 31);
}
static inline size_t containers_map_slot(const ContainersMap *m, uint64_t key) {
  size_t s = (size_t)containers_mix(key) & (m->buckets - 1);
  while (m->slots[s] && m->items[m->slots[s] - 1].key != key)
    s = (s + 1) & (m->buckets - 1);
  return s;
}
static inline ContainersPair *containers_map_get(const ContainersMap *m, uint64_t key) {
  if (!m->size)
    return NULL;
  uint32_t i = m->slots[containers_map_slot(m, key)];
  return i ? m->items + i - 1 : NULL;
}
static inline bool containers_map_reserve(ContainersMap *m, size_t n) {
  if (n <= m->capacity)
    return true;
  if (n >= UINT32_MAX)
    return false;
  size_t cap = m->capacity ? m->capacity : 8;
  while (cap < n) {
    if (cap > UINT32_MAX / 2) {
      cap = n;
      break;
    }
    cap *= 2;
  }
  size_t buckets = 16;
  while (buckets - buckets / 4 < cap) {
    if (buckets > SIZE_MAX / 2 / sizeof(uint32_t))
      return false;
    buckets *= 2;
  }
  if (cap > SIZE_MAX / sizeof(ContainersPair) || buckets > SIZE_MAX / sizeof(uint32_t))
    return false;
  ContainersPair *items = (ContainersPair *)CONTAINERS_MALLOC(cap * sizeof(*items));
  uint32_t *slots = (uint32_t *)CONTAINERS_CALLOC(buckets, sizeof(*slots));
  if (!items || !slots) {
    free(items);
    free(slots);
    return false;
  }
  if (m->size)
    memcpy(items, m->items, m->size * sizeof(*items));
  ContainersMap next = {items, slots, m->size, cap, buckets};
  for (size_t i = 0; i < next.size; ++i)
    next.slots[containers_map_slot(&next, items[i].key)] = (uint32_t)i + 1;
  free(m->items);
  free(m->slots);
  *m = next;
  return true;
}
static inline bool containers_map_put(ContainersMap *m, uint64_t key, uintptr_t value) {
  ContainersPair *p = containers_map_get(m, key);
  if (p) {
    p->value = value;
    return true;
  }
  if (!containers_map_reserve(m, m->size + 1))
    return false;
  size_t s = containers_map_slot(m, key);
  m->items[m->size] = (ContainersPair){key, value};
  m->slots[s] = (uint32_t)++m->size;
  return true;
}
static inline bool containers_map_erase(ContainersMap *m, uint64_t key) {
  if (!m->size)
    return false;
  size_t hole = containers_map_slot(m, key);
  uint32_t at = m->slots[hole];
  if (!at)
    return false;
  size_t mask = m->buckets - 1, scan = (hole + 1) & mask;
  while (m->slots[scan]) {
    size_t home = (size_t)containers_mix(m->items[m->slots[scan] - 1].key) & mask;
    if (((scan - home) & mask) >= ((scan - hole) & mask)) {
      m->slots[hole] = m->slots[scan];
      hole = scan;
    }
    scan = (scan + 1) & mask;
  }
  m->slots[hole] = 0;
  --m->size;
  if (at - 1 != m->size) {
    ContainersPair moved = m->items[m->size];
    size_t s = containers_map_slot(m, moved.key);
    m->items[at - 1] = moved;
    m->slots[s] = at;
  }
  return true;
}
static inline void containers_map_clear(ContainersMap *m) {
  m->size = 0;
  if (m->slots)
    memset(m->slots, 0, m->buckets * sizeof(*m->slots));
}
static inline void containers_map_free(ContainersMap *m) {
  free(m->items);
  free(m->slots);
  memset(m, 0, sizeof(*m));
}
static inline int containers_key_compare(const void *a, const void *b) {
  uint64_t x = ((const ContainersPair *)a)->key, y = ((const ContainersPair *)b)->key;
  return (x > y) - (x < y);
}
#endif
