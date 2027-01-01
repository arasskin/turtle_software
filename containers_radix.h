#ifndef CONTAINERS_RADIX_H
#define CONTAINERS_RADIX_H
#include "containers_pool.h"
#include "containers_record.h"

/* Ordered uint64 index. Branches test the highest differing nibble and
 * compress common prefixes. Sorted leaves contain up to 32 records.
 * An edge summarizes every child through that edge (inclusive).
 * A NULL pool uses malloc/free. Otherwise keep the pool alive across all
 * versions. References are single-threaded.
 * Values are opaque words. Pinning an index does not pin external payloads. */
enum { CT_RADIX_LEAF = 255, CT_RADIX_BLOCK = 32 };
typedef struct ContainersRadixBranch ContainersRadixBranch;
/* Weighted trees count logical items. Leaf masks store physical occupancy.
 * Use the same positive weight function throughout a tree (NULL means one).
 * A weight must stay stable until the corresponding slot is updated. */
typedef uint64_t (*ContainersRadixWeightFn)(uint64_t value);
static inline uint64_t containers_radix_weight(ContainersRadixWeightFn weight, uint64_t value) {
  return weight ? weight(value) : 1;
}
typedef struct {
  ContainersRadixBranch *child;
  uint64_t end, hash;
} ContainersRadixEdge;
struct ContainersRadixBranch {
  uint64_t count, hash;
  uint32_t refs;
  uint16_t mask;
  uint8_t shift, capacity;
};
typedef struct {
  uint64_t prefix;
  ContainersRadixEdge items[];
} ContainersRadixDirectory;
typedef struct ContainersRadix {
  ContainersRadixBranch *root;
  ContainersPool *pool;
} ContainersRadix;
static inline ContainersRadixDirectory *containers_radix_dir(ContainersRadixBranch *n) {
  return (ContainersRadixDirectory *)(n + 1);
}
static inline ContainersRecord *containers_radix_records(ContainersRadixBranch *n) { return (ContainersRecord *)(n + 1); }
static inline unsigned containers_radix_pop(unsigned mask) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned)__builtin_popcount(mask);
#else
  unsigned size = 0;
  while (mask) {
    mask &= mask - 1;
    ++size;
  }
  return size;
#endif
}
static inline unsigned containers_radix_used(ContainersRadixBranch *n) {
  return n->shift == CT_RADIX_LEAF ? (unsigned)n->mask : containers_radix_pop(n->mask);
}
static inline unsigned containers_radix_digit(uint64_t k, unsigned shift) {
  return 1u << ((k >> shift) & 15);
}
static inline unsigned containers_radix_index_of(ContainersRadixBranch *n, unsigned bit) {
  return containers_radix_pop(n->mask & (bit - 1));
}
static inline uint64_t containers_radix_prefix(uint64_t k, unsigned shift) {
  return k & ((UINT64_MAX << shift) << 4);
}
static inline unsigned containers_radix_divergence(uint64_t a, uint64_t b) {
  assert(a != b);
  uint64_t diff = a ^ b;
  unsigned leading =
      (diff >> 32) ? containers_clz32((uint32_t)(diff >> 32)) : 32 + containers_clz32((uint32_t)diff);
  return (63 - leading) & ~3u;
}
static inline size_t containers_radix_footprint(unsigned shift, unsigned cap) {
  return sizeof(ContainersRadixBranch) + (shift == CT_RADIX_LEAF
                                        ? cap * sizeof(ContainersRecord)
                                        : sizeof(ContainersRadixDirectory) + cap * sizeof(ContainersRadixEdge));
}
static inline unsigned containers_radix_capacity(unsigned required) {
  if (required < 8)
    return required;
  return (required + 3) & ~3u;
}
static inline ContainersRadixBranch *containers_radix_allocate_node(ContainersPool *pool, unsigned shift, unsigned cap) {
  size_t size = containers_radix_footprint(shift, cap);
  ContainersRadixBranch *n = pool ? containers_pool_allocate(pool, size) : CONTAINERS_MALLOC(size);
  if (n)
    *n = (ContainersRadixBranch){.refs = 1, .shift = shift, .capacity = cap};
  return n;
}
static inline void containers_radix_release_node(ContainersPool *pool, ContainersRadixBranch *n) {
  if (pool)
    containers_pool_deallocate(pool, n, containers_radix_footprint(n->shift, n->capacity));
  else
    free(n);
}
static inline ContainersRadixBranch *containers_radix_hold(ContainersRadixBranch *n) {
  if (n) {
    assert(n->refs < UINT32_MAX);
    ++n->refs;
  }
  return n;
}
static inline void containers_radix_drop(ContainersPool *pool, ContainersRadixBranch *n) {
  if (!n || --n->refs)
    return;
  if (n->shift != CT_RADIX_LEAF)
    for (unsigned i = 0; i < containers_radix_used(n); ++i)
      containers_radix_drop(pool, containers_radix_dir(n)->items[i].child);
  containers_radix_release_node(pool, n);
}
static inline ContainersRadix containers_radix_create(ContainersPool *pool) { return (ContainersRadix){NULL, pool}; }
static inline ContainersRadix containers_radix_snapshot(const ContainersRadix *t) {
  return (ContainersRadix){containers_radix_hold(t->root), t->pool};
}
static inline void containers_radix_destroy(ContainersRadix *t) {
  containers_radix_drop(t->pool, t->root);
  *t = (ContainersRadix){0};
}
static inline uint64_t containers_radix_count(const ContainersRadix *t) { return t->root ? t->root->count : 0; }
static inline uint64_t containers_radix_hash(const ContainersRadix *t) { return t->root ? t->root->hash : 0; }

// A failed allocation may leave private copies of ancestors. Contents,
// counts and summaries only change after all required allocations succeed.
static inline bool containers_radix_writable(ContainersPool *pool, ContainersRadixBranch **owner, unsigned required) {
  ContainersRadixBranch *n = *owner;
  if (n->refs == 1 && n->capacity >= required)
    return true;
  unsigned count = containers_radix_used(n), cap = containers_radix_capacity(required > count ? required : count);
  ContainersRadixBranch *copy = containers_radix_allocate_node(pool, n->shift, cap);
  if (!copy)
    return false;
  memcpy(copy, n, containers_radix_footprint(n->shift, count));
  copy->refs = 1;
  copy->capacity = cap;
  if (!--n->refs)
    containers_radix_release_node(pool, n);
  else if (copy->shift != CT_RADIX_LEAF)
    for (unsigned i = 0; i < count; ++i)
      containers_radix_hold(containers_radix_dir(copy)->items[i].child);
  *owner = copy;
  return true;
}
static inline ContainersRadixBranch *containers_radix_block(ContainersPool *pool, const ContainersRecord *r, unsigned count,
                                               ContainersRadixWeightFn weight) {
  ContainersRadixBranch *n = containers_radix_allocate_node(pool, CT_RADIX_LEAF, containers_radix_capacity(count));
  if (!n)
    return NULL;
  n->mask = count;
  memcpy(containers_radix_records(n), r, count * sizeof *r);
  for (unsigned i = 0; i < count; ++i) {
    n->count += containers_radix_weight(weight, r[i].value);
    n->hash ^= r[i].hash;
  }
  return n;
}
static inline void containers_radix_append_child(ContainersRadixBranch *n, unsigned bit, ContainersRadixBranch *child) {
  unsigned i = containers_radix_used(n);
  n->mask |= bit;
  n->count += child->count;
  n->hash ^= child->hash;
  containers_radix_dir(n)->items[i] = (ContainersRadixEdge){child, n->count, n->hash};
}
static inline ContainersRadixBranch *containers_radix_split_block(ContainersPool *pool, ContainersRecord *r,
                                                      ContainersRadixWeightFn weight) {
  unsigned shift = containers_radix_divergence(r[0].key, r[CT_RADIX_BLOCK].key), mask = 0;
  for (unsigned i = 0; i <= CT_RADIX_BLOCK; ++i)
    mask |= containers_radix_digit(r[i].key, shift);
  ContainersRadixBranch *n = containers_radix_allocate_node(pool, shift, containers_radix_pop(mask));
  if (!n)
    return NULL;
  containers_radix_dir(n)->prefix = containers_radix_prefix(r[0].key, shift);
  for (unsigned i = 0, j; i <= CT_RADIX_BLOCK; i = j) {
    unsigned bit = containers_radix_digit(r[i].key, shift);
    for (j = i + 1; j <= CT_RADIX_BLOCK && containers_radix_digit(r[j].key, shift) == bit; ++j) {
    }
    ContainersRadixBranch *child = containers_radix_block(pool, r + i, j - i, weight);
    if (!child) {
      containers_radix_drop(pool, n);
      return NULL;
    }
    containers_radix_append_child(n, bit, child);
  }
  return n;
}
static inline unsigned containers_radix_lower(ContainersRadixBranch *n, uint64_t key) {
  ContainersRecord *r = containers_radix_records(n);
  unsigned len = containers_radix_used(n), i = 0;
  if (r[len - 1].key - r[0].key == len - 1)
    return key < r[0].key ? 0 : key > r[len - 1].key ? len : (unsigned)(key - r[0].key);
  while (len > 1) {
    unsigned half = len / 2;
    i += r[i + half - 1].key < key ? half : 0;
    len -= half;
  }
  return i + (r[i].key < key);
}
static inline const ContainersRecord *containers_radix_find_record(ContainersRadixBranch *n, uint64_t key) {
  while (n && n->shift != CT_RADIX_LEAF) {
    unsigned bit = containers_radix_digit(key, n->shift);
    if (!(n->mask & bit))
      return NULL;
    n = containers_radix_dir(n)->items[containers_radix_index_of(n, bit)].child;
  }
  if (!n)
    return NULL;
  unsigned i = containers_radix_lower(n, key);
  return i < containers_radix_used(n) && containers_radix_records(n)[i].key == key ? containers_radix_records(n) + i : NULL;
}
static inline void containers_radix_adjust(ContainersRadixBranch *n, unsigned first, uint64_t delta, uint64_t diff) {
  /* Addition modulo 2^64 also handles a decrease (new count - old count). */
  n->count += delta;
  n->hash ^= diff;
  unsigned count = containers_radix_used(n);
  for (unsigned i = first; i < count; ++i) {
    containers_radix_dir(n)->items[i].end += delta;
    containers_radix_dir(n)->items[i].hash ^= diff;
  }
}
static inline bool containers_radix_try_put(ContainersPool *pool, ContainersRadixBranch **owner, ContainersRecord item,
                                    bool replace_only, ContainersRadixWeightFn weight) {
  ContainersRadixBranch *n = *owner;
  if (!n)
    return !replace_only && (*owner = containers_radix_block(pool, &item, 1, weight)) != NULL;
  unsigned count = containers_radix_used(n);
  if (n->shift == CT_RADIX_LEAF) {
    unsigned i = containers_radix_lower(n, item.key);
    bool replace = i < count && containers_radix_records(n)[i].key == item.key;
    if (!replace && replace_only)
      return false;
    if (!replace && count == CT_RADIX_BLOCK) {
      ContainersRecord tmp[CT_RADIX_BLOCK + 1];
      memcpy(tmp, containers_radix_records(n), i * sizeof item);
      tmp[i] = item;
      memcpy(tmp + i + 1, containers_radix_records(n) + i, (CT_RADIX_BLOCK - i) * sizeof item);
      ContainersRadixBranch *next = containers_radix_split_block(pool, tmp, weight);
      if (!next)
        return false;
      *owner = next;
      containers_radix_drop(pool, n);
      return true;
    }
    if (!containers_radix_writable(pool, owner, count + !replace))
      return false;
    n = *owner;
    ContainersRecord *r = containers_radix_records(n) + i;
    if (replace) {
      n->count -= containers_radix_weight(weight, r->value);
      n->hash ^= r->hash;
    } else {
      memmove(r + 1, r, (count - i) * sizeof item);
      ++n->mask;
    }
    n->count += containers_radix_weight(weight, item.value);
    *r = item;
    n->hash ^= item.hash;
    return true;
  }
  uint64_t base = containers_radix_dir(n)->prefix;
  if (containers_radix_prefix(item.key, n->shift) != base) {
    if (replace_only)
      return false;
    unsigned shift = containers_radix_divergence(base, item.key);
    ContainersRadixBranch *parent = containers_radix_allocate_node(pool, shift, 2);
    if (!parent)
      return false;
    ContainersRadixBranch *child = containers_radix_block(pool, &item, 1, weight);
    if (!child) {
      containers_radix_release_node(pool, parent);
      return false;
    }
    containers_radix_dir(parent)->prefix = containers_radix_prefix(base, shift);
    unsigned a = containers_radix_digit(base, shift), b = containers_radix_digit(item.key, shift);
    if (a < b)
      containers_radix_append_child(parent, a, n);
    containers_radix_append_child(parent, b, child);
    if (a > b)
      containers_radix_append_child(parent, a, n);
    *owner = parent;
    return true;
  }
  unsigned bit = containers_radix_digit(item.key, n->shift), i = containers_radix_index_of(n, bit);
  bool vacant = !(n->mask & bit);
  if (vacant && replace_only)
    return false;
  if (!containers_radix_writable(pool, owner, count + vacant))
    return false;
  n = *owner;
  ContainersRadixEdge *e = containers_radix_dir(n)->items + i;
  if (vacant) {
    ContainersRadixBranch *child = containers_radix_block(pool, &item, 1, weight);
    if (!child)
      return false;
    memmove(e + 1, e, (count - i) * sizeof *e);
    *e = (ContainersRadixEdge){child, i ? e[-1].end : 0, i ? e[-1].hash : 0};
    n->mask |= bit;
    containers_radix_adjust(n, i, child->count, item.hash);
  } else {
    uint64_t old_count = e->child->count, old_hash = e->child->hash;
    if (!containers_radix_try_put(pool, &e->child, item, replace_only, weight))
      return false;
    containers_radix_adjust(n, i, e->child->count - old_count, e->child->hash ^ old_hash);
  }
  return true;
}
// Return -1 for allocation failure, 0 for no change, 1 for removal.
static inline int containers_radix_erase_key(ContainersPool *pool, ContainersRadixBranch **owner, uint64_t key,
                                      ContainersRadixWeightFn weight) {
  ContainersRadixBranch *n = *owner;
  if (!n)
    return 0;
  unsigned count = containers_radix_used(n);
  if (n->shift == CT_RADIX_LEAF) {
    unsigned i = containers_radix_lower(n, key);
    if (i == count || containers_radix_records(n)[i].key != key)
      return 0;
    if (count == 1) {
      containers_radix_drop(pool, n);
      *owner = NULL;
      return 1;
    }
    if (!containers_radix_writable(pool, owner, count))
      return -1;
    n = *owner;
    ContainersRecord *r = containers_radix_records(n) + i;
    n->hash ^= r->hash;
    n->count -= containers_radix_weight(weight, r->value);
    memmove(r, r + 1, (count - i - 1) * sizeof *r);
    --n->mask;
    return 1;
  }
  unsigned bit = containers_radix_digit(key, n->shift), i = containers_radix_index_of(n, bit);
  if (!(n->mask & bit) || containers_radix_dir(n)->prefix != containers_radix_prefix(key, n->shift))
    return 0;
  if (!containers_radix_writable(pool, owner, count))
    return -1;
  n = *owner;
  ContainersRadixEdge *e = containers_radix_dir(n)->items + i;
  uint64_t old = e->child->hash, old_count = e->child->count;
  int result = containers_radix_erase_key(pool, &e->child, key, weight);
  if (result != 1)
    return result;
  uint64_t new_count = 0;
  if (e->child) {
    new_count = e->child->count;
    old ^= e->child->hash;
  } else {
    if (count == 2) {
      *owner = containers_radix_dir(n)->items[1 - i].child;
      containers_radix_release_node(pool, n);
      return 1;
    }
    memmove(e, e + 1, (count - i - 1) * sizeof *e);
    n->mask ^= bit;
  }
  containers_radix_adjust(n, i, new_count - old_count, old);
  return 1;
}
static inline bool containers_radix_select_weighted(const ContainersRadix *t, uint64_t rank, ContainersRecord *out,
                                             ContainersRadixWeightFn weight, uint64_t *residual) {
  ContainersRadixBranch *n = t->root;
  if (!n || rank >= n->count)
    return false;
  while (n->shift != CT_RADIX_LEAF) {
    ContainersRadixEdge *edges = containers_radix_dir(n)->items;
    unsigned i = 0, len = containers_radix_used(n);
    while (len > 1) {
      unsigned half = len / 2;
      i += edges[i + half - 1].end <= rank ? half : 0;
      len -= half;
    }
    if (i)
      rank -= edges[i - 1].end;
    n = edges[i].child;
  }
  if (weight) {
    ContainersRecord *records = containers_radix_records(n);
    for (unsigned i = 0; i < containers_radix_used(n); ++i) {
      uint64_t size = weight(records[i].value);
      if (rank < size) {
        *out = records[i];
        *residual = rank;
        return true;
      }
      rank -= size;
    }
    return false;
  }
  if (residual) *residual = 0;
  *out = containers_radix_records(n)[rank];
  return true;
}
static inline bool containers_radix_select(const ContainersRadix *t, uint64_t rank, ContainersRecord *out) {
  return containers_radix_select_weighted(t, rank, out, NULL, NULL);
}
static inline ContainersSummary containers_radix_below_weighted(ContainersRadixBranch *n, uint64_t key,
                                                  ContainersRadixWeightFn weight) {
  ContainersSummary out = {0};
  while (n) {
    if (n->shift == CT_RADIX_LEAF) {
      unsigned i = containers_radix_lower(n, key);
      for (unsigned j = 0; j < i; ++j) {
        out.count += containers_radix_weight(weight, containers_radix_records(n)[j].value);
        out.hash ^= containers_radix_records(n)[j].hash;
      }
      break;
    }
    if (key <= containers_radix_dir(n)->prefix)
      break;
    if (containers_radix_prefix(key, n->shift) > containers_radix_dir(n)->prefix) {
      out.count += n->count;
      out.hash ^= n->hash;
      break;
    }
    unsigned bit = containers_radix_digit(key, n->shift), i = containers_radix_index_of(n, bit);
    ContainersRadixEdge *e = containers_radix_dir(n)->items + i;
    if (i) {
      out.count += e[-1].end;
      out.hash ^= e[-1].hash;
    }
    if (!(n->mask & bit))
      break;
    n = e->child;
  }
  return out;
}
static inline ContainersSummary containers_radix_below(ContainersRadixBranch *n, uint64_t key) {
  return containers_radix_below_weighted(n, key, NULL);
}
static inline ContainersSummary containers_radix_summary(const ContainersRadix *t, ContainersRange r) {
  if (r.bounded && r.low >= r.high)
    return (ContainersSummary){0};
  ContainersRadixBranch *n = t->root;
  ContainersSummary a = containers_radix_below(n, r.low), b = {0};
  if (r.bounded)
    b = containers_radix_below(n, r.high);
  else if (n)
    b = (ContainersSummary){n->count, n->hash};
  return (ContainersSummary){b.count - a.count, b.hash ^ a.hash};
}
static inline size_t containers_radix_list_items(ContainersRadixBranch *n, ContainersRange r, ContainersRecord *out,
                                         size_t cap) {
  if (!n || !cap)
    return 0;
  size_t count = 0;
  if (n->shift == CT_RADIX_LEAF) {
    for (unsigned i = containers_radix_lower(n, r.low); i < containers_radix_used(n) && count < cap; ++i) {
      ContainersRecord item = containers_radix_records(n)[i];
      if (r.bounded && item.key >= r.high)
        break;
      out[count++] = item;
    }
    return count;
  }
  uint64_t base = containers_radix_dir(n)->prefix;
  if ((r.bounded && base >= r.high) || containers_radix_prefix(r.low, n->shift) > base)
    return 0;
  unsigned i = r.low > base ? containers_radix_index_of(n, containers_radix_digit(r.low, n->shift)) : 0;
  unsigned end = r.bounded && containers_radix_prefix(r.high, n->shift) == base
                     ? containers_radix_index_of(n, containers_radix_digit(r.high, n->shift) << 1)
                     : containers_radix_used(n);
  for (; i < end && count < cap; ++i)
    count += containers_radix_list_items(containers_radix_dir(n)->items[i].child, r, out + count, cap - count);
  return count;
}

/* Returns 1 for insertion, 0 for replacement, -1 on allocation failure.
 * Failed mutations preserve every record and summary. */
static inline int containers_radix_set(ContainersRadix *t, ContainersRecord r) {
  uint64_t count = containers_radix_count(t);
  if (!containers_radix_try_put(t->pool, &t->root, r, false, NULL))
    return -1;
  return containers_radix_count(t) != count;
}
/* A unique root with no shared descendants needs no allocation to replace. */
static inline bool containers_radix_replace(ContainersRadix *t, ContainersRecord r) {
  return containers_radix_try_put(t->pool, &t->root, r, true, NULL);
}
static inline int containers_radix_erase(ContainersRadix *t, uint64_t key) {
  return containers_radix_erase_key(t->pool, &t->root, key, NULL);
}
static inline bool containers_radix_get(const ContainersRadix *t, uint64_t key, ContainersRecord *out) {
  const ContainersRecord *r = containers_radix_find_record(t->root, key);
  if (!r)
    return false;
  *out = *r;
  return true;
}
static inline size_t containers_radix_list(const ContainersRadix *t, ContainersRange r, ContainersRecord *out, size_t cap) {
  if (r.bounded && r.low >= r.high)
    return 0;
  return containers_radix_list_items(t->root, r, out, cap);
}

/* Recompute all summaries and verify ordering and compressed paths. */
static inline bool containers_radix_check_node(ContainersRadixBranch *n, uint64_t mask, uint64_t expected,
                                       unsigned shift, ContainersRadixWeightFn weight) {
  if (!n || !n->refs || !n->count)
    return false;
  uint64_t hash = 0, count = 0;
  if (n->shift == CT_RADIX_LEAF) {
    if (!n->mask || n->mask > n->capacity || n->capacity > CT_RADIX_BLOCK)
      return false;
    ContainersRecord *records = containers_radix_records(n);
    for (unsigned i = 0; i < containers_radix_used(n); ++i) {
      count += containers_radix_weight(weight, records[i].value);
      if ((records[i].key & mask) != expected ||
          (i && records[i - 1].key >= records[i].key))
        return false;
      hash ^= records[i].hash;
    }
  } else {
    if (n->shift >= shift || n->shift % 4 || containers_radix_used(n) < 2 ||
        containers_radix_used(n) > n->capacity || n->capacity > 16)
      return false;
    uint64_t base = containers_radix_dir(n)->prefix;
    if ((base & mask) != expected || containers_radix_prefix(base, n->shift) != base)
      return false;
    ContainersRadixEdge *e = containers_radix_dir(n)->items;
    for (unsigned i = 0; i < 16; ++i) {
      if (!(n->mask & (1u << i)))
        continue;
      if (!containers_radix_check_node(e->child, UINT64_MAX << n->shift, base | ((uint64_t)i << n->shift),
                               n->shift, weight))
        return false;
      hash ^= e->child->hash;
      count += e->child->count;
      if (count != e->end || hash != e->hash)
        return false;
      ++e;
    }
  }
  return hash == n->hash && count == n->count;
}
static inline bool containers_radix_validate(const ContainersRadix *t) {
  return !t->root || containers_radix_check_node(t->root, 0, 0, 64, NULL);
}
#endif
