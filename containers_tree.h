/* Mutable adaptation of ClojureDart's HashRankedWideTreapMap algorithm.
 * Copyright (c) Baptiste Dupuch & Christophe Grand. All rights reserved.
 * Eclipse Public License 1.0; see datafriend/licenses/epl-v10.html and NOTICE.md.
 * C adaptation and count/fingerprint augmentation: DrawDo. */
#ifndef CONTAINERS_TREE_H
#define CONTAINERS_TREE_H
#include "containers_record.h"
typedef struct ContainersNode ContainersNode;
typedef union ContainersSlot {
  uint64_t word;
  ContainersNode *child;
} ContainersSlot;
struct ContainersNode {
  uint64_t count, hash;
  uint32_t size, capacity;
};
typedef struct ContainersTreeStats {
  size_t live_bytes, peak_bytes, live_nodes, allocations, copied_bytes;
} ContainersTreeStats;
/* The tree consumes four trailing zero bits per rank, including rank 8
 * for a zero low word. Allocators may share storage across ranks. */
enum { CT_TREE_RANK_BITS = 4, CT_TREE_RANK_COUNT = 32 / CT_TREE_RANK_BITS + 1 };
typedef struct ContainersNodeAllocator {
  void *context;
  void *(*allocate)(void *, unsigned rank, size_t);
  void (*deallocate)(void *, unsigned rank, void *, size_t);
} ContainersNodeAllocator;
/* A view owns no metadata allocation; namespace headers carry root and rank.
 * All fallible mutations return -1 and preserve logical contents on failure. */
typedef struct ContainersTree {
  ContainersNode *root;
  unsigned rank;
  uint64_t (*key_hash)(uint64_t);
  ContainersNodeAllocator allocator;
  ContainersTreeStats *stats;
} ContainersTree;
static inline ContainersSlot *containers_data(ContainersNode *n) { return (ContainersSlot *)(n + 1); }
static inline const ContainersSlot *containers_cdata(const ContainersNode *n) { return (const ContainersSlot *)(n + 1); }
static inline uint64_t containers_node_count(const ContainersNode *n) { return n ? n->count : 0; }
static inline uint64_t containers_node_hash(const ContainersNode *n) { return n ? n->hash : 0; }
static inline unsigned containers_tree_rank(const ContainersTree *t, uint64_t k) {
  return containers_ctz32((uint32_t)t->key_hash(k)) / CT_TREE_RANK_BITS;
}
static inline ContainersRecord containers_entry(const ContainersNode *n, size_t i) {
  ContainersRecord r = {containers_cdata(n)[i].word, containers_cdata(n)[i + 1].word, containers_cdata(n)[i + 2].word};
  return r;
}
static inline void containers_copied(ContainersTree *t, size_t n) {
  if (t->stats)
    t->stats->copied_bytes += n * sizeof(ContainersSlot);
}
static inline ContainersNode *containers_node_make(ContainersTree *t, unsigned rank, size_t size) {
  size_t capacity = 4, bytes;
  ContainersNode *n;
  while (capacity < size) {
    if (capacity > UINT32_MAX)
      return NULL;
    capacity += CT_MAX((size_t)1, capacity / 4);
  }
  if (capacity > UINT32_MAX || capacity > (SIZE_MAX - sizeof(ContainersNode)) / sizeof(ContainersSlot))
    return NULL;
  bytes = sizeof(ContainersNode) + capacity * sizeof(ContainersSlot);
  n = (ContainersNode *)t->allocator.allocate(t->allocator.context, rank, bytes);
  if (!n)
    return NULL;
  n->count = n->hash = 0;
  n->size = (uint32_t)size;
  n->capacity = (uint32_t)capacity;
  if (t->stats) {
    t->stats->live_bytes += bytes;
    t->stats->peak_bytes = CT_MAX(t->stats->peak_bytes, t->stats->live_bytes);
    ++t->stats->live_nodes;
    ++t->stats->allocations;
  }
  return n;
}
static inline void containers_node_release(ContainersTree *t, unsigned rank, ContainersNode *n) {
  size_t bytes;
  if (!n)
    return;
  bytes = sizeof(ContainersNode) + n->capacity * sizeof(ContainersSlot);
  if (t->stats) {
    t->stats->live_bytes -= bytes;
    --t->stats->live_nodes;
  }
  t->allocator.deallocate(t->allocator.context, rank, n, bytes);
}
static inline void containers_node_destroy(ContainersTree *t, ContainersNode *n, unsigned rank) {
  size_t i;
  if (!n)
    return;
  if (rank)
    for (i = 0; i < n->size; i += 2)
      containers_node_destroy(t, containers_data(n)[i].child, rank - 1);
  containers_node_release(t, rank, n);
}
static inline void containers_tree_destroy(ContainersTree *t) {
  containers_node_destroy(t, t->root, t->rank);
  t->root = NULL;
  t->rank = 0;
}
static inline bool containers_node_reserve(ContainersTree *t, unsigned rank, ContainersNode **p, size_t size) {
  ContainersNode *n = *p, *next;
  if (n && n->capacity >= size)
    return true;
  next = containers_node_make(t, rank, size);
  if (!next)
    return false;
  next->size = n ? n->size : 0;
  if (n) {
    next->count = n->count;
    next->hash = n->hash;
    memcpy(containers_data(next), containers_data(n), n->size * sizeof(ContainersSlot));
    containers_copied(t, n->size);
    containers_node_release(t, rank, n);
  }
  *p = next;
  return true;
}
static inline void containers_node_trim(ContainersTree *t, unsigned rank, ContainersNode **p) {
  ContainersNode *n = *p, *next;
  if (!n)
    return;
  if (!n->count) {
    containers_node_destroy(t, n, rank);
    *p = NULL;
    return;
  }
  if (n->size >= n->capacity / 2 || n->capacity <= 8)
    return;
  next = containers_node_make(t, rank, n->size);
  if (!next)
    return;
  next->count = n->count;
  next->hash = n->hash;
  memcpy(containers_data(next), containers_data(n), n->size * sizeof(ContainersSlot));
  containers_copied(t, n->size);
  containers_node_release(t, rank, n);
  *p = next;
}
static inline size_t containers_leaf_lower(const ContainersNode *n, uint64_t k) {
  size_t lo = 0, hi = n->size / 3;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (containers_cdata(n)[3 * mid].word < k)
      lo = mid + 1;
    else
      hi = mid;
  }
  return 3 * lo;
}
static inline size_t containers_branch(const ContainersNode *n, uint64_t k) {
  size_t lo = 0, hi = n->size / 2;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (containers_cdata(n)[2 * mid + 1].word <= k)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo;
}
static inline void containers_refresh(ContainersNode *n, unsigned rank) {
  size_t i;
  n->count = n->hash = 0;
  if (rank)
    for (i = 0; i < n->size; i += 2) {
      n->count += containers_node_count(containers_data(n)[i].child);
      n->hash ^= containers_node_hash(containers_data(n)[i].child);
    }
  else {
    n->count = n->size / 3;
    for (i = 2; i < n->size; i += 3)
      n->hash ^= containers_data(n)[i].word;
  }
}
static inline bool containers_node_replace(ContainersNode *n, unsigned rank, ContainersRecord r) {
  size_t i;
  ContainersNode *child;
  uint64_t before;
  if (!n)
    return false;
  if (!rank) {
    i = containers_leaf_lower(n, r.key);
    if (i == n->size || containers_data(n)[i].word != r.key)
      return false;
    n->hash ^= containers_data(n)[i + 2].word ^ r.hash;
    containers_data(n)[i + 1].word = r.value;
    containers_data(n)[i + 2].word = r.hash;
    return true;
  }
  child = containers_data(n)[2 * containers_branch(n, r.key)].child;
  before = containers_node_hash(child);
  if (!containers_node_replace(child, rank - 1, r))
    return false;
  n->hash ^= before ^ containers_node_hash(child);
  return true;
}
static inline bool containers_leaf_insert(ContainersTree *t, ContainersNode **p, ContainersRecord r, size_t i) {
  size_t old = *p ? (*p)->size : 0;
  ContainersNode *n;
  if (!containers_node_reserve(t, 0, p, old + 3))
    return false;
  n = *p;
  memmove(containers_data(n) + i + 3, containers_data(n) + i, (old - i) * sizeof(ContainersSlot));
  containers_copied(t, old - i);
  containers_data(n)[i].word = r.key;
  containers_data(n)[i + 1].word = r.value;
  containers_data(n)[i + 2].word = r.hash;
  n->size += 3;
  ++n->count;
  n->hash ^= r.hash;
  return true;
}
static inline bool containers_split_insert(ContainersTree *t, ContainersNode *old, unsigned rank, ContainersRecord r,
                                   ContainersNode **left_out, ContainersNode **right_out) {
  size_t i;
  ContainersNode *right, *left_child, *right_child;
  if (!rank) {
    i = old ? containers_leaf_lower(old, r.key) : 0;
    if (!i) {
      if (!containers_leaf_insert(t, &old, r, 0))
        return false;
      *left_out = NULL;
      *right_out = old;
      return true;
    }
    right = containers_node_make(t, rank, old->size - i + 3);
    if (!right)
      return false;
    containers_data(right)[0].word = r.key;
    containers_data(right)[1].word = r.value;
    containers_data(right)[2].word = r.hash;
    memcpy(containers_data(right) + 3, containers_data(old) + i, (old->size - i) * sizeof(ContainersSlot));
    containers_copied(t, old->size - i);
    old->size = (uint32_t)i;
    containers_refresh(old, 0);
    containers_refresh(right, 0);
    containers_node_trim(t, rank, &old);
    *left_out = old;
    *right_out = right;
    return true;
  }
  i = old ? 2 * containers_branch(old, r.key) : 0;
  right = containers_node_make(t, rank, old ? old->size - i : 1);
  if (!right)
    return false;
  if (!containers_split_insert(t, old ? containers_data(old)[i].child : NULL, rank - 1, r, &left_child,
                       &right_child)) {
    containers_node_release(t, rank, right);
    return false;
  }
  if (old) {
    memcpy(containers_data(right), containers_data(old) + i, right->size * sizeof(ContainersSlot));
    containers_copied(t, right->size);
    containers_data(old)[i].child = left_child;
    old->size = (uint32_t)(i + 1);
    containers_refresh(old, rank);
    if (!old->count) {
      containers_node_destroy(t, old, rank);
      old = NULL;
    } else
      containers_node_trim(t, rank, &old);
  }
  containers_data(right)[0].child = right_child;
  containers_refresh(right, rank);
  *left_out = old;
  *right_out = right;
  return true;
}
static inline bool containers_node_insert(ContainersTree *t, ContainersNode **p, unsigned rank, unsigned kr,
                                  ContainersRecord r) {
  bool created;
  size_t i, old;
  ContainersNode *n, *left, *right;
  if (!rank)
    return containers_leaf_insert(t, p, r, *p ? containers_leaf_lower(*p, r.key) : 0);
  created = !*p;
  if (created) {
    *p = containers_node_make(t, rank, 1);
    if (!*p)
      return false;
    containers_data(*p)[0].child = NULL;
  }
  n = *p;
  i = 2 * containers_branch(n, r.key);
  if (rank == kr) {
    old = n->size;
    if (!containers_node_reserve(t, rank, p, old + 2))
      goto fail;
    n = *p;
    if (!containers_split_insert(t, containers_data(n)[i].child, rank - 1, r, &left, &right))
      goto fail;
    memmove(containers_data(n) + i + 3, containers_data(n) + i + 1, (old - i - 1) * sizeof(ContainersSlot));
    containers_copied(t, old - i - 1);
    containers_data(n)[i].child = left;
    containers_data(n)[i + 1].word = r.key;
    containers_data(n)[i + 2].child = right;
    n->size += 2;
  } else if (!containers_node_insert(t, &containers_data(n)[i].child, rank - 1, kr, r))
    goto fail;
  ++n->count;
  n->hash ^= r.hash;
  return true;
fail:
  if (created) {
    containers_node_release(t, rank, *p);
    *p = NULL;
  }
  return false;
}
static inline int containers_tree_set(ContainersTree *t, ContainersRecord r) {
  unsigned rank, old_top;
  if (containers_node_replace(t->root, t->rank, r))
    return 0;
  rank = containers_tree_rank(t, r.key);
  old_top = t->rank;
  while (t->rank < rank) {
    ContainersNode *parent = containers_node_make(t, t->rank + 1, 1);
    if (!parent)
      goto fail;
    containers_data(parent)[0].child = t->root;
    containers_refresh(parent, ++t->rank);
    t->root = parent;
  }
  if (containers_node_insert(t, &t->root, t->rank, rank, r))
    return 1;
fail:
  while (t->rank > old_top) {
    ContainersNode *child = containers_data(t->root)[0].child;
    containers_node_release(t, t->rank, t->root);
    t->root = child;
    --t->rank;
  }
  return -1;
}
static inline bool containers_prepare_join(ContainersTree *t, ContainersNode **left, const ContainersNode *right,
                                   unsigned rank) {
  if (!*left || !right || right->count == 1)
    return true;
  if (!rank)
    return containers_node_reserve(t, rank, left, (size_t)(*left)->size + right->size - 3);
  if (!containers_node_reserve(t, rank, left, (size_t)(*left)->size + right->size - 1))
    return false;
  return containers_prepare_join(t, &containers_data(*left)[(*left)->size - 1].child, containers_cdata(right)[0].child,
                         rank - 1);
}
static inline ContainersNode *containers_join(ContainersTree *t, ContainersNode *left, ContainersNode *right, unsigned rank) {
  size_t old;
  if (!left)
    return right;
  if (!right)
    return left;
  old = left->size;
  if (!rank) {
    assert(left->capacity >= old + right->size);
    memcpy(containers_data(left) + old, containers_data(right), right->size * sizeof(ContainersSlot));
    containers_copied(t, right->size);
    left->size += right->size;
  } else {
    ContainersNode *middle = containers_join(t, containers_data(left)[old - 1].child, containers_data(right)[0].child, rank - 1);
    assert(left->capacity >= old + right->size - 1);
    containers_data(left)[old - 1].child = middle;
    memcpy(containers_data(left) + old, containers_data(right) + 1, (right->size - 1) * sizeof(ContainersSlot));
    containers_copied(t, right->size - 1);
    left->size += right->size - 1;
  }
  containers_node_release(t, rank, right);
  containers_refresh(left, rank);
  return left;
}
static inline int containers_node_remove(ContainersTree *t, ContainersNode **p, unsigned rank, uint64_t k) {
  ContainersNode *n = *p;
  size_t i;
  int rc;
  if (!n)
    return 0;
  if (!rank) {
    i = containers_leaf_lower(n, k);
    if (i == n->size || containers_data(n)[i].word != k)
      return 0;
    n->hash ^= containers_data(n)[i + 2].word;
    --n->count;
    memmove(containers_data(n) + i, containers_data(n) + i + 3, (n->size - i - 3) * sizeof(ContainersSlot));
    containers_copied(t, n->size - i - 3);
    n->size -= 3;
    containers_node_trim(t, rank, p);
    return 1;
  }
  i = 2 * containers_branch(n, k);
  if (i && containers_data(n)[i - 1].word == k &&
      !containers_prepare_join(t, &containers_data(n)[i - 2].child, containers_data(n)[i].child, rank - 1))
    return -1;
  rc = containers_node_remove(t, &containers_data(n)[i].child, rank - 1, k);
  if (rc != 1)
    return rc;
  if (i && containers_data(n)[i - 1].word == k) {
    containers_data(n)[i - 2].child = containers_join(t, containers_data(n)[i - 2].child, containers_data(n)[i].child, rank - 1);
    memmove(containers_data(n) + i - 1, containers_data(n) + i + 1, (n->size - i - 1) * sizeof(ContainersSlot));
    containers_copied(t, n->size - i - 1);
    n->size -= 2;
  }
  containers_refresh(n, rank);
  if (!n->count) {
    containers_node_destroy(t, n, rank);
    *p = NULL;
  } else
    containers_node_trim(t, rank, p);
  return 1;
}
static inline int containers_tree_erase(ContainersTree *t, uint64_t k) {
  int rc = containers_node_remove(t, &t->root, t->rank, k);
  if (rc != 1)
    return rc;
  while (t->root && t->rank && t->root->size == 1) {
    ContainersNode *child = containers_data(t->root)[0].child;
    containers_node_release(t, t->rank, t->root);
    t->root = child;
    --t->rank;
  }
  if (!t->root)
    t->rank = 0;
  return 1;
}
static inline bool containers_tree_get(const ContainersTree *t, uint64_t k, ContainersRecord *out) {
  const ContainersNode *n = t->root;
  unsigned rank;
  size_t i;
  for (rank = t->rank; n && rank; --rank)
    n = containers_cdata(n)[2 * containers_branch(n, k)].child;
  if (!n)
    return false;
  i = containers_leaf_lower(n, k);
  if (i == n->size || containers_cdata(n)[i].word != k)
    return false;
  *out = containers_entry(n, i);
  return true;
}
static inline bool containers_tree_select(const ContainersTree *t, uint64_t index, ContainersRecord *out) {
  const ContainersNode *n = t->root;
  unsigned rank;
  if (index >= containers_node_count(n))
    return false;
  for (rank = t->rank; rank; --rank) {
    size_t i = 0;
    while (index >= containers_node_count(containers_cdata(n)[i].child)) {
      index -= containers_node_count(containers_cdata(n)[i].child);
      i += 2;
      assert(i < n->size);
    }
    n = containers_cdata(n)[i].child;
  }
  *out = containers_entry(n, (size_t)index * 3);
  return true;
}
static inline ContainersSummary containers_tree_prefix(const ContainersTree *t, uint64_t k) {
  ContainersSummary out = CT_ZERO;
  const ContainersNode *n = t->root;
  unsigned rank;
  size_t i, end;
  for (rank = t->rank; n && rank; --rank) {
    end = 2 * containers_branch(n, k);
    for (i = 0; i < end; i += 2) {
      out.count += containers_node_count(containers_cdata(n)[i].child);
      out.hash ^= containers_node_hash(containers_cdata(n)[i].child);
    }
    n = containers_cdata(n)[end].child;
  }
  if (n) {
    end = containers_leaf_lower(n, k);
    out.count += end / 3;
    for (i = 2; i < end; i += 3)
      out.hash ^= containers_cdata(n)[i].word;
  }
  return out;
}
static inline ContainersSummary containers_tree_summary(const ContainersTree *t, ContainersRange r) {
  ContainersSummary lo, hi, out = CT_ZERO;
  if (r.bounded && r.low >= r.high)
    return out;
  lo = containers_tree_prefix(t, r.low);
  if (r.bounded)
    hi = containers_tree_prefix(t, r.high);
  else {
    hi.count = containers_node_count(t->root);
    hi.hash = containers_node_hash(t->root);
  }
  out.count = hi.count - lo.count;
  out.hash = hi.hash ^ lo.hash;
  return out;
}
static inline void containers_collect(const ContainersNode *n, unsigned rank, ContainersRange r, ContainersRecord *out,
                              size_t capacity, size_t *used) {
  size_t i;
  if (!n)
    return;
  if (!rank) {
    for (i = containers_leaf_lower(n, r.low); i < n->size && *used < capacity; i += 3) {
      ContainersRecord e = containers_entry(n, i);
      if (r.bounded && e.key >= r.high)
        break;
      out[(*used)++] = e;
    }
    return;
  }
  for (i = 2 * containers_branch(n, r.low); i < n->size && *used < capacity; i += 2) {
    if (i && r.bounded && containers_cdata(n)[i - 1].word >= r.high)
      break;
    containers_collect(containers_cdata(n)[i].child, rank - 1, r, out, capacity, used);
  }
}
static inline size_t containers_tree_list(const ContainersTree *t, ContainersRange r, ContainersRecord *out, size_t capacity) {
  size_t used = 0;
  if (!r.bounded || r.low < r.high)
    containers_collect(t->root, t->rank, r, out, capacity, &used);
  return used;
}
static inline bool containers_inspect(const ContainersTree *t, const ContainersNode *n, unsigned rank, ContainersRange r,
                              ContainersSummary *out) {
  size_t i;
  out->count = out->hash = 0;
  if (!n)
    return true;
  if (!n->size || n->size > n->capacity)
    return false;
  if (!rank) {
    if (n->size % 3)
      return false;
    for (i = 0; i < n->size; i += 3) {
      ContainersRecord e = containers_entry(n, i);
      if (e.key < r.low || (r.bounded && e.key >= r.high) ||
          (i && containers_cdata(n)[i - 3].word >= e.key))
        return false;
      ++out->count;
      out->hash ^= e.hash;
    }
  } else {
    if (n->size % 2 != 1)
      return false;
    for (i = 1; i < n->size; i += 2) {
      uint64_t k = containers_cdata(n)[i].word;
      const ContainersNode *first = containers_cdata(n)[i + 1].child;
      unsigned d;
      if (containers_tree_rank(t, k) != rank || k < r.low || (r.bounded && k >= r.high) ||
          (i > 1 && containers_cdata(n)[i - 2].word >= k))
        return false;
      for (d = rank - 1; first && d; --d)
        first = containers_cdata(first)[0].child;
      if (!first || containers_cdata(first)[0].word != k)
        return false;
    }
    for (i = 0; i < n->size; i += 2) {
      ContainersRange child = r;
      ContainersSummary sum;
      if (i)
        child.low = containers_cdata(n)[i - 1].word;
      if (i + 1 < n->size) {
        child.high = containers_cdata(n)[i + 1].word;
        child.bounded = true;
      }
      if (!containers_inspect(t, containers_cdata(n)[i].child, rank - 1, child, &sum))
        return false;
      out->count += sum.count;
      out->hash ^= sum.hash;
    }
  }
  return out->count == n->count && out->hash == n->hash;
}
static inline bool containers_tree_validate(const ContainersTree *t) {
  ContainersSummary s;
  ContainersRange r = CT_ZERO;
  return containers_inspect(t, t->root, t->rank, r, &s);
}
static inline uint64_t containers_tree_shape(const ContainersNode *n, unsigned rank) {
  uint64_t h;
  size_t i;
  if (!n)
    return 0xCAFE;
  h = n->size + (uint64_t)rank * 131;
  for (i = 0; i < n->size; i += rank ? 1 : 3) {
    uint64_t x =
        rank && i % 2 == 0 ? containers_tree_shape(containers_cdata(n)[i].child, rank - 1) : containers_cdata(n)[i].word;
    h = ((h << 7) | (h >> 57)) ^ x;
  }
  return h;
}
typedef char ContainersTreeLayoutCheck
    [(sizeof(ContainersNode) == 24 && sizeof(ContainersSlot) == 8 && sizeof(ContainersRecord) == 24) ? 1 : -1];
#endif
