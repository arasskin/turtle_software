#ifndef LB_MEMBER_INDEX_H
#define LB_MEMBER_INDEX_H
#include "record_id.h"
#include "../containers/radix.h"

/* Unique ownership. Never snapshot a member index: the outer tree owns its
 * children, which are ordinary unweighted radix trees. The file allocator
 * issues multiples of four, so tag a child with bit zero. No pointer is
 * truncated and no file length is reserved. */
static inline ct_radix_branch *lb_members(uint64_t value) {
  return (value & 1) ? (ct_radix_branch *)(uintptr_t)(value ^ 1) : NULL;
}
static inline uint64_t lb_member_handle(ct_radix_branch *root) {
  assert(root && !((uintptr_t)root & 1));
  return (uint64_t)(uintptr_t)root | 1;
}
static inline uint64_t lb_weight(uint64_t value) {
  ct_radix_branch *child = lb_members(value);
  return child ? child->count : 1;
}
static inline void lb_release_members(ct_pool *pool, ct_radix_branch *n) {
  if (!n)
    return;
  for (unsigned i = 0; i < ct_radix_used(n); ++i) {
    if (n->shift == CT_RADIX_LEAF)
      ct_radix_drop(pool, lb_members(ct_radix_records(n)[i].value));
    else
      lb_release_members(pool, ct_radix_dir(n)->items[i].child);
  }
}
static inline void lb_index_destroy(ct_radix *t) {
  lb_release_members(t->pool, t->root);
  ct_radix_destroy(t);
}
static inline uint64_t lb_index_get(const ct_radix *t, lb_record_id id) {
  const ct_record *row = ct_radix_find_record(t->root, id >> 64);
  if (!row)
    return 0;
  ct_radix_branch *child = lb_members(row->value);
  if (!child)
    return (uint64_t)id ? 0 : row->value;
  const ct_record *item = ct_radix_find_record(child, (uint64_t)id);
  return item ? item->value : 0;
}
static inline bool lb_index_select_id(const ct_radix *t, uint64_t rank, lb_record_id *id) {
  ct_record row, member = {0};
  uint64_t residual;
  if (!ct_radix_select_weighted(t, rank, &row, lb_weight, &residual))
    return false;
  ct_radix child = {lb_members(row.value), t->pool};
  if (child.root && !ct_radix_select(&child, residual, &member))
    return false;
  *id = lb_pair(row.key, member.key);
  return true;
}

typedef enum { lb_put_member, lb_replace_member, lb_remove_member } lb_member_op;
/* Record the outer path once. After changing a live child we must be able
 * to publish its new root and summaries without another allocation. */
static inline int lb_edit_member(ct_radix *t, lb_record_id id, uint64_t value, uint64_t hash,
                                 lb_member_op op) {
  if (op != lb_remove_member && (!value || (value & 1)))
    return -1;
  uint64_t key = id >> 64;
  ct_record item = {(uint64_t)id, value, hash};
  ct_radix_branch *path[16], *leaf = t->root;
  unsigned pos[16], depth = 0;
  while (leaf && leaf->shift != CT_RADIX_LEAF) {
    unsigned bit = ct_radix_digit(key, leaf->shift);
    if (!(leaf->mask & bit) || ct_radix_prefix(key, leaf->shift) != ct_radix_dir(leaf)->prefix) {
      leaf = NULL;
      break;
    }
    path[depth] = leaf;
    pos[depth] = ct_radix_index_of(leaf, bit);
    leaf = ct_radix_dir(leaf)->items[pos[depth++]].child;
  }
  unsigned i = leaf ? ct_radix_lower(leaf, key) : 0;
  ct_radix child = ct_radix_create(t->pool);
  if (!leaf || i == ct_radix_used(leaf) || ct_radix_records(leaf)[i].key != key) {
    if (op != lb_put_member)
      return 0;
    if (item.key) {
      if (ct_radix_set(&child, item) < 0)
        return -1;
      value = lb_member_handle(child.root);
    }
    if (!ct_radix_try_put(t->pool, &t->root, (ct_record){key, value, hash}, false, lb_weight)) {
      ct_radix_destroy(&child);
      return -1;
    }
    return 1;
  }
  ct_record *row = ct_radix_records(leaf) + i;
  child.root = lb_members(row->value);
  uint64_t old_count = lb_weight(row->value), old_hash = row->hash;
  int result;
  if (op == lb_remove_member && old_count == 1) {
    if (child.root ? !ct_radix_find_record(child.root, item.key) : item.key != 0)
      return 0;
    result = ct_radix_erase_key(t->pool, &t->root, key, lb_weight);
    if (result == 1)
      ct_radix_destroy(&child);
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
      if (ct_radix_set(&child, (ct_record){0, row->value, row->hash}) < 0)
        return -1;
    }
    if (op == lb_remove_member) {
      result = ct_radix_erase(&child, item.key);
      if (result != 1)
        return result;
    } else if (op == lb_replace_member) {
      result = ct_radix_replace(&child, item);
      if (!result)
        return 0;
    } else {
      result = ct_radix_set(&child, item);
      if (result < 0) {
        if (promote) {
          ct_radix_destroy(&child);
        } else {
          /* A directory can grow before allocation of its new edge fails.
           * Records and summaries survive, but the root may have moved. */
          row->value = lb_member_handle(child.root);
        }
        return -1;
      }
    }
    row->hash = child.root->hash;
    if (child.root->count == 1 && !ct_radix_records(child.root)[0].key) {
      row->value = ct_radix_records(child.root)[0].value;
      ct_radix_destroy(&child);
    } else {
      row->value = lb_member_handle(child.root);
    }
  }
  uint64_t diff = old_hash ^ row->hash, delta = lb_weight(row->value) - old_count;
  leaf->hash ^= diff;
  leaf->count += delta;
  while (depth) {
    --depth;
    ct_radix_adjust(path[depth], pos[depth], delta, diff);
  }
  return result;
}
static inline int lb_index_set(ct_radix *t, lb_record_id id, uint64_t value, uint64_t hash) {
  return lb_edit_member(t, id, value, hash, lb_put_member);
}
static inline bool lb_index_replace(ct_radix *t, lb_record_id id, uint64_t value, uint64_t hash) {
  return lb_edit_member(t, id, value, hash, lb_replace_member) == 1;
}
static inline int lb_index_erase(ct_radix *t, lb_record_id id) {
  return lb_edit_member(t, id, 0, 0, lb_remove_member);
}
#endif
