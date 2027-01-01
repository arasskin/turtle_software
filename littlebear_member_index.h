#ifndef LITTLEBEAR_MEMBER_INDEX_H
#define LITTLEBEAR_MEMBER_INDEX_H
#include "littlebear_record_id.h"
#include "containers_radix.h"

/* Unique ownership. Never snapshot a member index: the outer tree owns its
 * children, which are ordinary unweighted radix trees. The file allocator
 * issues multiples of four, so tag a child with bit zero. No pointer is
 * truncated and no file length is reserved. */
static inline ContainersRadixBranch *littlebear_members(uint64_t value) {
  return (value & 1) ? (ContainersRadixBranch *)(uintptr_t)(value ^ 1) : NULL;
}
static inline uint64_t littlebear_member_handle(ContainersRadixBranch *root) {
  assert(root && !((uintptr_t)root & 1));
  return (uint64_t)(uintptr_t)root | 1;
}
static inline uint64_t littlebear_weight(uint64_t value) {
  ContainersRadixBranch *child = littlebear_members(value);
  return child ? child->count : 1;
}
static inline void littlebear_release_members(ContainersPool *pool, ContainersRadixBranch *n) {
  if (!n)
    return;
  for (unsigned i = 0; i < containers_radix_used(n); ++i) {
    if (n->shift == CT_RADIX_LEAF)
      containers_radix_drop(pool, littlebear_members(containers_radix_records(n)[i].value));
    else
      littlebear_release_members(pool, containers_radix_dir(n)->items[i].child);
  }
}
static inline void littlebear_index_destroy(ContainersRadix *t) {
  littlebear_release_members(t->pool, t->root);
  containers_radix_destroy(t);
}
static inline uint64_t littlebear_index_get(const ContainersRadix *t, LittlebearRecordId id) {
  const ContainersRecord *row = containers_radix_find_record(t->root, id >> 64);
  if (!row)
    return 0;
  ContainersRadixBranch *child = littlebear_members(row->value);
  if (!child)
    return (uint64_t)id ? 0 : row->value;
  const ContainersRecord *item = containers_radix_find_record(child, (uint64_t)id);
  return item ? item->value : 0;
}
static inline bool littlebear_index_select_id(const ContainersRadix *t, uint64_t rank, LittlebearRecordId *id) {
  ContainersRecord row, member = {0};
  uint64_t residual;
  if (!containers_radix_select_weighted(t, rank, &row, littlebear_weight, &residual))
    return false;
  ContainersRadix child = {littlebear_members(row.value), t->pool};
  if (child.root && !containers_radix_select(&child, residual, &member))
    return false;
  *id = littlebear_pair(row.key, member.key);
  return true;
}

typedef enum { lb_put_member, lb_replace_member, lb_remove_member } LittlebearMemberOp;
/* Record the outer path once. After changing a live child we must be able
 * to publish its new root and summaries without another allocation. */
static inline int littlebear_edit_member(ContainersRadix *t, LittlebearRecordId id, uint64_t value, uint64_t hash,
                                 LittlebearMemberOp op) {
  if (op != lb_remove_member && (!value || (value & 1)))
    return -1;
  uint64_t key = id >> 64;
  ContainersRecord item = {(uint64_t)id, value, hash};
  ContainersRadixBranch *path[16], *leaf = t->root;
  unsigned pos[16], depth = 0;
  while (leaf && leaf->shift != CT_RADIX_LEAF) {
    unsigned bit = containers_radix_digit(key, leaf->shift);
    if (!(leaf->mask & bit) || containers_radix_prefix(key, leaf->shift) != containers_radix_dir(leaf)->prefix) {
      leaf = NULL;
      break;
    }
    path[depth] = leaf;
    pos[depth] = containers_radix_index_of(leaf, bit);
    leaf = containers_radix_dir(leaf)->items[pos[depth++]].child;
  }
  unsigned i = leaf ? containers_radix_lower(leaf, key) : 0;
  ContainersRadix child = containers_radix_create(t->pool);
  if (!leaf || i == containers_radix_used(leaf) || containers_radix_records(leaf)[i].key != key) {
    if (op != lb_put_member)
      return 0;
    if (item.key) {
      if (containers_radix_set(&child, item) < 0)
        return -1;
      value = littlebear_member_handle(child.root);
    }
    if (!containers_radix_try_put(t->pool, &t->root, (ContainersRecord){key, value, hash}, false, littlebear_weight)) {
      containers_radix_destroy(&child);
      return -1;
    }
    return 1;
  }
  ContainersRecord *row = containers_radix_records(leaf) + i;
  child.root = littlebear_members(row->value);
  uint64_t old_count = littlebear_weight(row->value), old_hash = row->hash;
  int result;
  if (op == lb_remove_member && old_count == 1) {
    if (child.root ? !containers_radix_find_record(child.root, item.key) : item.key != 0)
      return 0;
    result = containers_radix_erase_key(t->pool, &t->root, key, littlebear_weight);
    if (result == 1)
      containers_radix_destroy(&child);
    return result;
  }
  if (!child.root && !item.key) {
    row->value = value;
    row->hash = hash;
    result = op == lb_replace_member;
  } else {
    bool promote = !child.root;
    if (promote) {
      if (op != lb_put_member)
        return 0;
      if (containers_radix_set(&child, (ContainersRecord){0, row->value, row->hash}) < 0)
        return -1;
    }
    if (op == lb_remove_member) {
      result = containers_radix_erase(&child, item.key);
      if (result != 1)
        return result;
    } else if (op == lb_replace_member) {
      result = containers_radix_replace(&child, item);
      if (!result)
        return 0;
    } else {
      result = containers_radix_set(&child, item);
      if (result < 0) {
        if (promote) {
          containers_radix_destroy(&child);
        } else {
          /* A directory can grow before allocation of its new edge fails.
           * Records and summaries survive, but the root may have moved. */
          row->value = littlebear_member_handle(child.root);
        }
        return -1;
      }
    }
    row->hash = child.root->hash;
    if (child.root->count == 1 && !containers_radix_records(child.root)[0].key) {
      row->value = containers_radix_records(child.root)[0].value;
      containers_radix_destroy(&child);
    } else {
      row->value = littlebear_member_handle(child.root);
    }
  }
  uint64_t diff = old_hash ^ row->hash, delta = littlebear_weight(row->value) - old_count;
  leaf->hash ^= diff;
  leaf->count += delta;
  while (depth) {
    --depth;
    containers_radix_adjust(path[depth], pos[depth], delta, diff);
  }
  return result;
}
static inline int littlebear_index_set(ContainersRadix *t, LittlebearRecordId id, uint64_t value, uint64_t hash) {
  return littlebear_edit_member(t, id, value, hash, lb_put_member);
}
static inline bool littlebear_index_replace(ContainersRadix *t, LittlebearRecordId id, uint64_t value, uint64_t hash) {
  return littlebear_edit_member(t, id, value, hash, lb_replace_member) == 1;
}
static inline int littlebear_index_erase(ContainersRadix *t, LittlebearRecordId id) {
  return littlebear_edit_member(t, id, 0, 0, lb_remove_member);
}
#endif
