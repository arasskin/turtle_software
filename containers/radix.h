#ifndef CT_RADIX_H
#define CT_RADIX_H
#include "pool.h"
#include "record.h"

/* Ordered uint64 index. Branches test the highest differing nibble and
 * compress common prefixes. Sorted leaves contain up to 32 records.
 * An edge summarizes every child through that edge (inclusive).
 * A NULL pool uses malloc/free. Otherwise keep the pool alive across all
 * versions. References are single-threaded.
 * Values are opaque words. Pinning an index does not pin external payloads. */
enum { CT_RADIX_LEAF = 255, CT_RADIX_BLOCK = 32 };
typedef struct ct_radix_branch ct_radix_branch;
/* Weighted trees count logical items. Leaf masks store physical occupancy.
 * Use the same positive weight function throughout a tree (NULL means one).
 * A weight must stay stable until the corresponding slot is updated. */
typedef uint64_t (*ct_radix_weight_fn)(uint64_t value);
static inline uint64_t ct_radix_weight(ct_radix_weight_fn weight, uint64_t value) {
  return weight ? weight(value) : 1;
}
typedef struct {
  ct_radix_branch *child;
  uint64_t end, hash;
} ct_radix_edge;
struct ct_radix_branch {
  uint64_t count, hash;
  uint32_t refs;
  uint16_t mask;
  uint8_t shift, capacity;
};
typedef struct {
  uint64_t prefix;
  ct_radix_edge items[];
} ct_radix_directory;
typedef struct ct_radix {
  ct_radix_branch *root;
  ct_pool *pool;
} ct_radix;
static inline ct_radix_directory *ct_radix_dir(ct_radix_branch *n) {
  return (ct_radix_directory *)(n + 1);
}
static inline ct_record *ct_radix_records(ct_radix_branch *n) { return (ct_record *)(n + 1); }
static inline unsigned ct_radix_pop(unsigned mask) {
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
static inline unsigned ct_radix_used(ct_radix_branch *n) {
  return n->shift == CT_RADIX_LEAF ? (unsigned)n->mask : ct_radix_pop(n->mask);
}
static inline unsigned ct_radix_digit(uint64_t k, unsigned shift) {
  return 1u << ((k >> shift) & 15);
}
static inline unsigned ct_radix_index_of(ct_radix_branch *n, unsigned bit) {
  return ct_radix_pop(n->mask & (bit - 1));
}
static inline uint64_t ct_radix_prefix(uint64_t k, unsigned shift) {
  return k & ((UINT64_MAX << shift) << 4);
}
static inline unsigned ct_radix_divergence(uint64_t a, uint64_t b) {
  assert(a != b);
  uint64_t diff = a ^ b;
  unsigned leading =
      (diff >> 32) ? ct_clz32((uint32_t)(diff >> 32)) : 32 + ct_clz32((uint32_t)diff);
  return (63 - leading) & ~3u;
}
static inline size_t ct_radix_footprint(unsigned shift, unsigned cap) {
  return sizeof(ct_radix_branch) + (shift == CT_RADIX_LEAF
                                        ? cap * sizeof(ct_record)
                                        : sizeof(ct_radix_directory) + cap * sizeof(ct_radix_edge));
}
static inline unsigned ct_radix_capacity(unsigned required) {
  if (required < 8)
    return required;
  return (required + 3) & ~3u;
}
static inline ct_radix_branch *ct_radix_allocate_node(ct_pool *pool, unsigned shift, unsigned cap) {
  size_t size = ct_radix_footprint(shift, cap);
  ct_radix_branch *n = pool ? ct_pool_allocate(pool, size) : malloc(size);
  if (n)
    *n = (ct_radix_branch){.refs = 1, .shift = shift, .capacity = cap};
  return n;
}
static inline void ct_radix_release_node(ct_pool *pool, ct_radix_branch *n) {
  if (pool)
    ct_pool_deallocate(pool, n, ct_radix_footprint(n->shift, n->capacity));
  else
    free(n);
}
static inline ct_radix_branch *ct_radix_hold(ct_radix_branch *n) {
  if (n) {
    assert(n->refs < UINT32_MAX);
    ++n->refs;
  }
  return n;
}
static inline void ct_radix_drop(ct_pool *pool, ct_radix_branch *n) {
  if (!n || --n->refs)
    return;
  if (n->shift != CT_RADIX_LEAF)
    for (unsigned i = 0; i < ct_radix_used(n); ++i)
      ct_radix_drop(pool, ct_radix_dir(n)->items[i].child);
  ct_radix_release_node(pool, n);
}
static inline ct_radix ct_radix_create(ct_pool *pool) { return (ct_radix){NULL, pool}; }
static inline ct_radix ct_radix_snapshot(const ct_radix *t) {
  return (ct_radix){ct_radix_hold(t->root), t->pool};
}
static inline void ct_radix_destroy(ct_radix *t) {
  ct_radix_drop(t->pool, t->root);
  *t = (ct_radix){0};
}
static inline uint64_t ct_radix_count(const ct_radix *t) { return t->root ? t->root->count : 0; }
static inline uint64_t ct_radix_hash(const ct_radix *t) { return t->root ? t->root->hash : 0; }

// A failed allocation may leave private copies of ancestors. Contents,
// counts and summaries only change after all required allocations succeed.
static inline bool ct_radix_writable(ct_pool *pool, ct_radix_branch **owner, unsigned required) {
  ct_radix_branch *n = *owner;
  if (n->refs == 1 && n->capacity >= required)
    return true;
  unsigned count = ct_radix_used(n), cap = ct_radix_capacity(required > count ? required : count);
  ct_radix_branch *copy = ct_radix_allocate_node(pool, n->shift, cap);
  if (!copy)
    return false;
  memcpy(copy, n, ct_radix_footprint(n->shift, count));
  copy->refs = 1;
  copy->capacity = cap;
  if (!--n->refs)
    ct_radix_release_node(pool, n);
  else if (copy->shift != CT_RADIX_LEAF)
    for (unsigned i = 0; i < count; ++i)
      ct_radix_hold(ct_radix_dir(copy)->items[i].child);
  *owner = copy;
  return true;
}
static inline ct_radix_branch *ct_radix_block(ct_pool *pool, const ct_record *r, unsigned count,
                                               ct_radix_weight_fn weight) {
  ct_radix_branch *n = ct_radix_allocate_node(pool, CT_RADIX_LEAF, ct_radix_capacity(count));
  if (!n)
    return NULL;
  n->mask = count;
  memcpy(ct_radix_records(n), r, count * sizeof *r);
  for (unsigned i = 0; i < count; ++i) {
    n->count += ct_radix_weight(weight, r[i].value);
    n->hash ^= r[i].hash;
  }
  return n;
}
static inline void ct_radix_append_child(ct_radix_branch *n, unsigned bit, ct_radix_branch *child) {
  unsigned i = ct_radix_used(n);
  n->mask |= bit;
  n->count += child->count;
  n->hash ^= child->hash;
  ct_radix_dir(n)->items[i] = (ct_radix_edge){child, n->count, n->hash};
}
static inline ct_radix_branch *ct_radix_split_block(ct_pool *pool, ct_record *r,
                                                      ct_radix_weight_fn weight) {
  unsigned shift = ct_radix_divergence(r[0].key, r[CT_RADIX_BLOCK].key), mask = 0;
  for (unsigned i = 0; i <= CT_RADIX_BLOCK; ++i)
    mask |= ct_radix_digit(r[i].key, shift);
  ct_radix_branch *n = ct_radix_allocate_node(pool, shift, ct_radix_pop(mask));
  if (!n)
    return NULL;
  ct_radix_dir(n)->prefix = ct_radix_prefix(r[0].key, shift);
  for (unsigned i = 0, j; i <= CT_RADIX_BLOCK; i = j) {
    unsigned bit = ct_radix_digit(r[i].key, shift);
    for (j = i + 1; j <= CT_RADIX_BLOCK && ct_radix_digit(r[j].key, shift) == bit; ++j) {
    }
    ct_radix_branch *child = ct_radix_block(pool, r + i, j - i, weight);
    if (!child) {
      ct_radix_drop(pool, n);
      return NULL;
    }
    ct_radix_append_child(n, bit, child);
  }
  return n;
}
static inline unsigned ct_radix_lower(ct_radix_branch *n, uint64_t key) {
  ct_record *r = ct_radix_records(n);
  unsigned len = ct_radix_used(n), i = 0;
  if (r[len - 1].key - r[0].key == len - 1)
    return key < r[0].key ? 0 : key > r[len - 1].key ? len : (unsigned)(key - r[0].key);
  while (len > 1) {
    unsigned half = len / 2;
    i += r[i + half - 1].key < key ? half : 0;
    len -= half;
  }
  return i + (r[i].key < key);
}
static inline const ct_record *ct_radix_find_record(ct_radix_branch *n, uint64_t key) {
  while (n && n->shift != CT_RADIX_LEAF) {
    unsigned bit = ct_radix_digit(key, n->shift);
    if (!(n->mask & bit))
      return NULL;
    n = ct_radix_dir(n)->items[ct_radix_index_of(n, bit)].child;
  }
  if (!n)
    return NULL;
  unsigned i = ct_radix_lower(n, key);
  return i < ct_radix_used(n) && ct_radix_records(n)[i].key == key ? ct_radix_records(n) + i : NULL;
}
static inline void ct_radix_adjust(ct_radix_branch *n, unsigned first, uint64_t delta, uint64_t diff) {
  /* Addition modulo 2^64 also handles a decrease (new count - old count). */
  n->count += delta;
  n->hash ^= diff;
  unsigned count = ct_radix_used(n);
  for (unsigned i = first; i < count; ++i) {
    ct_radix_dir(n)->items[i].end += delta;
    ct_radix_dir(n)->items[i].hash ^= diff;
  }
}
static inline bool ct_radix_try_put(ct_pool *pool, ct_radix_branch **owner, ct_record item,
                                    bool replace_only, ct_radix_weight_fn weight) {
  ct_radix_branch *n = *owner;
  if (!n)
    return !replace_only && (*owner = ct_radix_block(pool, &item, 1, weight)) != NULL;
  unsigned count = ct_radix_used(n);
  if (n->shift == CT_RADIX_LEAF) {
    unsigned i = ct_radix_lower(n, item.key);
    bool replace = i < count && ct_radix_records(n)[i].key == item.key;
    if (!replace && replace_only)
      return false;
    if (!replace && count == CT_RADIX_BLOCK) {
      ct_record tmp[CT_RADIX_BLOCK + 1];
      memcpy(tmp, ct_radix_records(n), i * sizeof item);
      tmp[i] = item;
      memcpy(tmp + i + 1, ct_radix_records(n) + i, (CT_RADIX_BLOCK - i) * sizeof item);
      ct_radix_branch *next = ct_radix_split_block(pool, tmp, weight);
      if (!next)
        return false;
      *owner = next;
      ct_radix_drop(pool, n);
      return true;
    }
    if (!ct_radix_writable(pool, owner, count + !replace))
      return false;
    n = *owner;
    ct_record *r = ct_radix_records(n) + i;
    if (replace) {
      n->count -= ct_radix_weight(weight, r->value);
      n->hash ^= r->hash;
    } else {
      memmove(r + 1, r, (count - i) * sizeof item);
      ++n->mask;
    }
    n->count += ct_radix_weight(weight, item.value);
    *r = item;
    n->hash ^= item.hash;
    return true;
  }
  uint64_t base = ct_radix_dir(n)->prefix;
  if (ct_radix_prefix(item.key, n->shift) != base) {
    if (replace_only)
      return false;
    unsigned shift = ct_radix_divergence(base, item.key);
    ct_radix_branch *parent = ct_radix_allocate_node(pool, shift, 2);
    if (!parent)
      return false;
    ct_radix_branch *child = ct_radix_block(pool, &item, 1, weight);
    if (!child) {
      ct_radix_release_node(pool, parent);
      return false;
    }
    ct_radix_dir(parent)->prefix = ct_radix_prefix(base, shift);
    unsigned a = ct_radix_digit(base, shift), b = ct_radix_digit(item.key, shift);
    if (a < b)
      ct_radix_append_child(parent, a, n);
    ct_radix_append_child(parent, b, child);
    if (a > b)
      ct_radix_append_child(parent, a, n);
    *owner = parent;
    return true;
  }
  unsigned bit = ct_radix_digit(item.key, n->shift), i = ct_radix_index_of(n, bit);
  bool vacant = !(n->mask & bit);
  if (vacant && replace_only)
    return false;
  if (!ct_radix_writable(pool, owner, count + vacant))
    return false;
  n = *owner;
  ct_radix_edge *e = ct_radix_dir(n)->items + i;
  if (vacant) {
    ct_radix_branch *child = ct_radix_block(pool, &item, 1, weight);
    if (!child)
      return false;
    memmove(e + 1, e, (count - i) * sizeof *e);
    *e = (ct_radix_edge){child, i ? e[-1].end : 0, i ? e[-1].hash : 0};
    n->mask |= bit;
    ct_radix_adjust(n, i, child->count, item.hash);
  } else {
    uint64_t old_count = e->child->count, old_hash = e->child->hash;
    if (!ct_radix_try_put(pool, &e->child, item, replace_only, weight))
      return false;
    ct_radix_adjust(n, i, e->child->count - old_count, e->child->hash ^ old_hash);
  }
  return true;
}
// Return -1 for allocation failure, 0 for no change, 1 for removal.
static inline int ct_radix_erase_key(ct_pool *pool, ct_radix_branch **owner, uint64_t key,
                                      ct_radix_weight_fn weight) {
  ct_radix_branch *n = *owner;
  if (!n)
    return 0;
  unsigned count = ct_radix_used(n);
  if (n->shift == CT_RADIX_LEAF) {
    unsigned i = ct_radix_lower(n, key);
    if (i == count || ct_radix_records(n)[i].key != key)
      return 0;
    if (count == 1) {
      ct_radix_drop(pool, n);
      *owner = NULL;
      return 1;
    }
    if (!ct_radix_writable(pool, owner, count))
      return -1;
    n = *owner;
    ct_record *r = ct_radix_records(n) + i;
    n->hash ^= r->hash;
    n->count -= ct_radix_weight(weight, r->value);
    memmove(r, r + 1, (count - i - 1) * sizeof *r);
    --n->mask;
    return 1;
  }
  unsigned bit = ct_radix_digit(key, n->shift), i = ct_radix_index_of(n, bit);
  if (!(n->mask & bit) || ct_radix_dir(n)->prefix != ct_radix_prefix(key, n->shift))
    return 0;
  if (!ct_radix_writable(pool, owner, count))
    return -1;
  n = *owner;
  ct_radix_edge *e = ct_radix_dir(n)->items + i;
  uint64_t old = e->child->hash, old_count = e->child->count;
  int result = ct_radix_erase_key(pool, &e->child, key, weight);
  if (result != 1)
    return result;
  uint64_t new_count = 0;
  if (e->child) {
    new_count = e->child->count;
    old ^= e->child->hash;
  } else {
    if (count == 2) {
      *owner = ct_radix_dir(n)->items[1 - i].child;
      ct_radix_release_node(pool, n);
      return 1;
    }
    memmove(e, e + 1, (count - i - 1) * sizeof *e);
    n->mask ^= bit;
  }
  ct_radix_adjust(n, i, new_count - old_count, old);
  return 1;
}
static inline bool ct_radix_select_weighted(const ct_radix *t, uint64_t rank, ct_record *out,
                                             ct_radix_weight_fn weight, uint64_t *residual) {
  ct_radix_branch *n = t->root;
  if (!n || rank >= n->count)
    return false;
  while (n->shift != CT_RADIX_LEAF) {
    ct_radix_edge *edges = ct_radix_dir(n)->items;
    unsigned i = 0, len = ct_radix_used(n);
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
    ct_record *records = ct_radix_records(n);
    for (unsigned i = 0; i < ct_radix_used(n); ++i) {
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
  *out = ct_radix_records(n)[rank];
  return true;
}
static inline bool ct_radix_select(const ct_radix *t, uint64_t rank, ct_record *out) {
  return ct_radix_select_weighted(t, rank, out, NULL, NULL);
}
static inline ct_summary ct_radix_below_weighted(ct_radix_branch *n, uint64_t key,
                                                  ct_radix_weight_fn weight) {
  ct_summary out = {0};
  while (n) {
    if (n->shift == CT_RADIX_LEAF) {
      unsigned i = ct_radix_lower(n, key);
      for (unsigned j = 0; j < i; ++j) {
        out.count += ct_radix_weight(weight, ct_radix_records(n)[j].value);
        out.hash ^= ct_radix_records(n)[j].hash;
      }
      break;
    }
    if (key <= ct_radix_dir(n)->prefix)
      break;
    if (ct_radix_prefix(key, n->shift) > ct_radix_dir(n)->prefix) {
      out.count += n->count;
      out.hash ^= n->hash;
      break;
    }
    unsigned bit = ct_radix_digit(key, n->shift), i = ct_radix_index_of(n, bit);
    ct_radix_edge *e = ct_radix_dir(n)->items + i;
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
static inline ct_summary ct_radix_below(ct_radix_branch *n, uint64_t key) {
  return ct_radix_below_weighted(n, key, NULL);
}
static inline ct_summary ct_radix_summary(const ct_radix *t, ct_range r) {
  if (r.bounded && r.low >= r.high)
    return (ct_summary){0};
  ct_radix_branch *n = t->root;
  ct_summary a = ct_radix_below(n, r.low), b = {0};
  if (r.bounded)
    b = ct_radix_below(n, r.high);
  else if (n)
    b = (ct_summary){n->count, n->hash};
  return (ct_summary){b.count - a.count, b.hash ^ a.hash};
}
static inline size_t ct_radix_list_items(ct_radix_branch *n, ct_range r, ct_record *out,
                                         size_t cap) {
  if (!n || !cap)
    return 0;
  size_t count = 0;
  if (n->shift == CT_RADIX_LEAF) {
    for (unsigned i = ct_radix_lower(n, r.low); i < ct_radix_used(n) && count < cap; ++i) {
      ct_record item = ct_radix_records(n)[i];
      if (r.bounded && item.key >= r.high)
        break;
      out[count++] = item;
    }
    return count;
  }
  uint64_t base = ct_radix_dir(n)->prefix;
  if ((r.bounded && base >= r.high) || ct_radix_prefix(r.low, n->shift) > base)
    return 0;
  unsigned i = r.low > base ? ct_radix_index_of(n, ct_radix_digit(r.low, n->shift)) : 0;
  unsigned end = r.bounded && ct_radix_prefix(r.high, n->shift) == base
                     ? ct_radix_index_of(n, ct_radix_digit(r.high, n->shift) << 1)
                     : ct_radix_used(n);
  for (; i < end && count < cap; ++i)
    count += ct_radix_list_items(ct_radix_dir(n)->items[i].child, r, out + count, cap - count);
  return count;
}

/* Returns 1 for insertion, 0 for replacement, -1 on allocation failure.
 * Failed mutations preserve every record and summary. */
static inline int ct_radix_set(ct_radix *t, ct_record r) {
  uint64_t count = ct_radix_count(t);
  if (!ct_radix_try_put(t->pool, &t->root, r, false, NULL))
    return -1;
  return ct_radix_count(t) != count;
}
/* A unique root with no shared descendants needs no allocation to replace. */
static inline bool ct_radix_replace(ct_radix *t, ct_record r) {
  return ct_radix_try_put(t->pool, &t->root, r, true, NULL);
}
static inline int ct_radix_erase(ct_radix *t, uint64_t key) {
  return ct_radix_erase_key(t->pool, &t->root, key, NULL);
}
static inline bool ct_radix_get(const ct_radix *t, uint64_t key, ct_record *out) {
  const ct_record *r = ct_radix_find_record(t->root, key);
  if (!r)
    return false;
  *out = *r;
  return true;
}
static inline size_t ct_radix_list(const ct_radix *t, ct_range r, ct_record *out, size_t cap) {
  if (r.bounded && r.low >= r.high)
    return 0;
  return ct_radix_list_items(t->root, r, out, cap);
}

/* Recompute all summaries and verify ordering and compressed paths. */
static inline bool ct_radix_check_node(ct_radix_branch *n, uint64_t mask, uint64_t expected,
                                       unsigned shift, ct_radix_weight_fn weight) {
  if (!n || !n->refs || !n->count)
    return false;
  uint64_t hash = 0, count = 0;
  if (n->shift == CT_RADIX_LEAF) {
    if (!n->mask || n->mask > n->capacity || n->capacity > CT_RADIX_BLOCK)
      return false;
    ct_record *records = ct_radix_records(n);
    for (unsigned i = 0; i < ct_radix_used(n); ++i) {
      count += ct_radix_weight(weight, records[i].value);
      if ((records[i].key & mask) != expected ||
          (i && records[i - 1].key >= records[i].key))
        return false;
      hash ^= records[i].hash;
    }
  } else {
    if (n->shift >= shift || n->shift % 4 || ct_radix_used(n) < 2 ||
        ct_radix_used(n) > n->capacity || n->capacity > 16)
      return false;
    uint64_t base = ct_radix_dir(n)->prefix;
    if ((base & mask) != expected || ct_radix_prefix(base, n->shift) != base)
      return false;
    ct_radix_edge *e = ct_radix_dir(n)->items;
    for (unsigned i = 0; i < 16; ++i) {
      if (!(n->mask & (1u << i)))
        continue;
      if (!ct_radix_check_node(e->child, UINT64_MAX << n->shift, base | ((uint64_t)i << n->shift),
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
static inline bool ct_radix_validate(const ct_radix *t) {
  return !t->root || ct_radix_check_node(t->root, 0, 0, 64, NULL);
}
#endif
