#ifndef LITTLEBEAR_NAMESPACES_H
#define LITTLEBEAR_NAMESPACES_H
#include "littlebear_index.h"
typedef XXH128_hash_t LittlebearNamespace;
/* Dense entries with 32-bit linear-probing indices. Deletion backshifts the
 * index and moves the last value. Headers must be looked up after mutation. */
typedef struct LittlebearNamespaceEntry {
  LittlebearNamespace key;
  LittlebearIndex value;
  uint64_t revision;
  bool writing;
} LittlebearNamespaceEntry;
typedef struct LittlebearDirectory {
  LittlebearNamespaceEntry *entries;
  uint32_t *slots;
  size_t count, capacity, buckets;
  ContainersAllocateFn allocate;
  bool initialized;
} LittlebearDirectory;
static inline bool littlebear_namespace_equal(LittlebearNamespace a, LittlebearNamespace b) {
  return a.low64 == b.low64 && a.high64 == b.high64;
}
static inline bool littlebear_directory_valid(size_t n) {
  return n < UINT32_MAX && n <= SIZE_MAX / sizeof(LittlebearNamespaceEntry);
}
static inline size_t littlebear_directory_slot(const LittlebearDirectory *t, LittlebearNamespace k) {
  size_t i;
  if (!t->buckets)
    return SIZE_MAX;
  i = (size_t)k.low64 & (t->buckets - 1);
  while (t->slots[i]) {
    if (littlebear_namespace_equal(t->entries[t->slots[i] - 1].key, k))
      return i;
    i = (i + 1) & (t->buckets - 1);
  }
  return i;
}
static inline LittlebearIndex *littlebear_directory_get(const LittlebearDirectory *t, LittlebearNamespace k) {
  size_t i = littlebear_directory_slot(t, k);
  return i == SIZE_MAX || !t->slots[i] ? NULL : &t->entries[t->slots[i] - 1].value;
}
static inline LittlebearNamespaceEntry *littlebear_directory_entry(const LittlebearDirectory *t, LittlebearNamespace k) {
  size_t i = littlebear_directory_slot(t, k);
  return i == SIZE_MAX || !t->slots[i] ? NULL : &t->entries[t->slots[i] - 1];
}
static inline bool littlebear_directory_reserve(LittlebearDirectory *t, size_t capacity) {
  size_t buckets = 8, i;
  LittlebearNamespaceEntry *entries = NULL;
  uint32_t *slots = NULL;
  if (!t->initialized || !littlebear_directory_valid(capacity))
    return false;
  if (capacity <= t->capacity)
    return true;
  while (capacity > buckets - buckets / 4) {
    if (buckets > SIZE_MAX / 2 / sizeof(uint32_t))
      return false;
    buckets *= 2;
  }
  entries = (LittlebearNamespaceEntry *)t->allocate(sizeof(void *), capacity * sizeof(*entries));
  if (!entries)
    return false;
  if (t->count)
    memcpy(entries, t->entries, t->count * sizeof(*entries));
  if (buckets != t->buckets) {
    slots = (uint32_t *)t->allocate(sizeof(void *), buckets * sizeof(*slots));
    if (!slots) {
      free(entries);
      return false;
    }
    memset(slots, 0, buckets * sizeof(*slots));
    for (i = 0; i < t->count; ++i) {
      size_t j = (size_t)entries[i].key.low64 & (buckets - 1);
      while (slots[j])
        j = (j + 1) & (buckets - 1);
      slots[j] = (uint32_t)(i + 1);
    }
    free(t->slots);
    t->slots = slots;
    t->buckets = buckets;
  }
  free(t->entries);
  t->entries = entries;
  t->capacity = capacity;
  return true;
}
static inline LittlebearDirectory littlebear_directory_create(size_t capacity, ContainersAllocateFn fn) {
  LittlebearDirectory t = CT_ZERO;
  if (!fn || !littlebear_directory_valid(capacity))
    return t;
  t.allocate = fn;
  t.initialized = true;
  if (capacity && !littlebear_directory_reserve(&t, capacity)) {
    free(t.entries);
    free(t.slots);
    memset(&t, 0, sizeof(t));
  }
  return t;
}
/* Callers destroy record trees before clearing or destroying the directory;
 * moving a header transfers its unique root. */
static inline void littlebear_directory_destroy(LittlebearDirectory *t) {
  free(t->entries);
  free(t->slots);
  memset(t, 0, sizeof(*t));
}
static inline void littlebear_directory_clear(LittlebearDirectory *t) {
  if (t->buckets)
    memset(t->slots, 0, t->buckets * sizeof(*t->slots));
  t->count = 0;
}
static inline bool littlebear_directory_insert(LittlebearDirectory *t, LittlebearNamespace k, LittlebearIndex v) {
  size_t i;
  if (!t->initialized || littlebear_directory_get(t, k))
    return false;
  if (t->count == t->capacity) {
    size_t next = t->capacity ? t->capacity + t->capacity / 2 + 1 : 8;
    if (!littlebear_directory_reserve(t, next))
      return false;
  }
  i = littlebear_directory_slot(t, k);
  memset(&t->entries[t->count], 0, sizeof(*t->entries));
  t->entries[t->count].key = k;
  t->entries[t->count].value = v;
  t->slots[i] = (uint32_t)(++t->count);
  return true;
}
static inline bool littlebear_directory_erase(LittlebearDirectory *t, LittlebearNamespace k) {
  size_t hole = littlebear_directory_slot(t, k), i, index, mask;
  if (hole == SIZE_MAX || !t->slots[hole])
    return false;
  index = t->slots[hole] - 1;
  mask = t->buckets - 1;
  i = (hole + 1) & mask;
  while (t->slots[i]) {
    size_t home = (size_t)t->entries[t->slots[i] - 1].key.low64 & mask;
    if (((i - home) & mask) >= ((i - hole) & mask)) {
      t->slots[hole] = t->slots[i];
      hole = i;
    }
    i = (i + 1) & mask;
  }
  t->slots[hole] = 0;
  --t->count;
  if (index != t->count) {
    LittlebearNamespaceEntry last = t->entries[t->count];
    i = littlebear_directory_slot(t, last.key);
    t->slots[i] = (uint32_t)(index + 1);
    t->entries[index] = last;
  }
  return true;
}
static inline LittlebearNamespace littlebear_name(const uint8_t name[16]) {
  LittlebearNamespace ns;
  memcpy(&ns, name, 16);
  return ns;
}
static inline uint64_t littlebear_namespace_revision(const LittlebearDirectory *namespaces, LittlebearNamespace ns) {
  const LittlebearNamespaceEntry *e = littlebear_directory_entry(namespaces, ns);
  return e ? e->revision : 0;
}
static inline bool littlebear_namespace_writing(const LittlebearDirectory *namespaces, LittlebearNamespace ns) {
  const LittlebearNamespaceEntry *e = littlebear_directory_entry(namespaces, ns);
  return e && e->writing;
}
static inline uint64_t littlebear_namespace_fingerprint(const LittlebearDirectory *namespaces, LittlebearNamespace ns) {
  const LittlebearNamespaceEntry *e = littlebear_directory_entry(namespaces, ns);
  return e ? containers_radix_hash(&e->value) : 0;
}
#endif
