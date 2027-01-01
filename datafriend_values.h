/* Included by datafriend_db.c. The low byte of a value is its backing kind. Bits 8..39
 * hold a span length, bits 40..47 the element type of a non-singleton.
 * Only immutable roots escape. A NULL pool lets each node outlive any namespace. */
#include "containers_radix.h"

static const uint8_t set_header[] = {0xf7, 'D', 'F', 1};
enum { SET_HEADER_SIZE = sizeof(set_header) + 1 };
static bool datafriend_key_type(unsigned type) { return type == df_integer_value || type == df_reference; }
static uint64_t datafriend_sign_bit(unsigned type) {
  return type == df_integer_value ? UINT64_C(1) << 63 : 0;
}
static uint64_t datafriend_packed_key(const uint8_t *keys, size_t i) {
  const uint8_t *p = keys + i * 8;
  uint64_t key = 0;
  for (unsigned j = 0; j < 8; ++j) key = (key << 8) | p[j];
  return key;
}
/* A set has at least two strictly increasing big-endian keys. Unrecognized
 * wire data stays opaque and can still round-trip through datafriend_encoded. */
static DatafriendValue datafriend_inspect_wire(DatafriendValue v, const uint8_t *data, size_t size) {
  if (!data || size < SET_HEADER_SIZE + 16 || (size - SET_HEADER_SIZE) % 8 ||
      memcmp(data, set_header, sizeof set_header)) return v;
  unsigned type = data[sizeof set_header];
  if (!datafriend_key_type(type)) return v;
  const uint8_t *keys = data + SET_HEADER_SIZE;
  size_t count = (size - SET_HEADER_SIZE) / 8;
  for (size_t i = 1; i < count; ++i)
    if (datafriend_packed_key(keys, i - 1) >= datafriend_packed_key(keys, i)) return v;
  if (type == df_reference && datafriend_packed_key(keys, count - 1) > UINT32_MAX) return v;
  v._opaque0 |= (uint64_t)type << 40;
  return v;
}
static ContainersRadix datafriend_value_tree(DatafriendValue v) {
  return (ContainersRadix){(ContainersRadixBranch *)(uintptr_t)v._opaque1, NULL};
}
static bool datafriend_many(DatafriendValue v) { return (v._opaque0 >> 40) != 0; }
/* Caller-owned encoded spans still need copying at append. */
bool datafriend_defer_value(DatafriendValue v) {
  return datafriend_many(v) && (datafriend_kind_of(v) == TREE_VALUE || datafriend_kind_of(v) == BOX_VALUE);
}
/* Visit leaves in order, skipping subtrees shared with another snapshot.
 * Two roots can have different heights after a split. Descend the higher
 * one by prefix. Only pointer identity permits skipping a subtree. */
typedef bool (*DatafriendBlockFn)(void *, const ContainersRecord *, unsigned);
static bool datafriend_visit_blocks(ContainersRadixBranch *n, ContainersRadixBranch *other, DatafriendBlockFn visit, void *ctx) {
  bool leaf = n->shift == CT_RADIX_LEAF;
  while (other && other->shift != CT_RADIX_LEAF && (leaf || other->shift > n->shift)) {
    uint64_t prefix = leaf ? containers_radix_records(n)[0].key : containers_radix_dir(n)->prefix;
    unsigned bit = containers_radix_digit(prefix, other->shift);
    other = (other->mask & bit) ? containers_radix_dir(other)->items[containers_radix_index_of(other, bit)].child
                                : NULL;
  }
  if (n == other) return true;
  unsigned count = containers_radix_used(n);
  if (leaf) return visit(ctx, containers_radix_records(n), count);
  for (unsigned i = 0; i < count; ++i)
    if (!datafriend_visit_blocks(containers_radix_dir(n)->items[i].child, other, visit, ctx)) return false;
  return true;
}
static bool datafriend_encode_block(void *ctx, const ContainersRecord *records, unsigned n) {
  DatafriendWriter *w = ctx;
  for (unsigned i = 0; i < n; ++i) datafriend_u64(w, records[i].key);
  return !w->failed;
}
static bool datafriend_encode_tree(DatafriendWriter *w, DatafriendValue v, size_t limit) {
  ContainersRadix tree = datafriend_value_tree(v);
  size_t n = containers_radix_count(&tree);
  if (limit < SET_HEADER_SIZE || n > (limit - SET_HEADER_SIZE) / 8) return false;
  size_t bytes = SET_HEADER_SIZE + n * 8;
  if (bytes > SIZE_MAX - w->size || !datafriend_reserve(w, w->size + bytes)) return false;
  datafriend_append(w, set_header, sizeof set_header);
  datafriend_u8(w, datafriend_value_type(v));
  return datafriend_visit_blocks(tree.root, NULL, datafriend_encode_block, w);
}

DatafriendValue datafriend_empty(void) { return datafriend_scalar(EMPTY_VALUE, 0); }
bool datafriend_is_empty(DatafriendValue v) { return datafriend_kind_of(v) == EMPTY_VALUE; }
bool datafriend_value_valid(DatafriendValue v) {
  return datafriend_var_index(v) == -1 && datafriend_kind_of(v) != INVALID_VALUE &&
         (datafriend_kind_of(v) != df_number || datafriend_value_type(v) == df_number);
}
DatafriendValue datafriend_borrow(const DatafriendOwnedValue *owner) {
  return owner && owner->_value._opaque0 ? owner->_value : datafriend_scalar(INVALID_VALUE, 0);
}
DatafriendOwnedValue datafriend_value_retain(DatafriendValue v) {
  if (!datafriend_value_valid(v)) return (DatafriendOwnedValue){0};
  switch (datafriend_kind_of(v)) {
  case TREE_VALUE:
    containers_radix_hold(datafriend_value_tree(v).root);
    break;
  case BOX_VALUE:
    datafriend_retain((DatafriendBox *)(uintptr_t)v._opaque1);
    break;
  case ENCODED:
  case df_text_value:
  case df_binary: {
    /* Caller storage may disappear immediately. Own its encoded bytes. */
    DatafriendWriter w = {0};
    DatafriendBox *b = NULL;
    if (datafriend_kind_of(v) == ENCODED) b = datafriend_box_new(datafriend_span_of(v));
    else if (datafriend_encode_value(&w, v, UINT32_MAX)) b = datafriend_box_new(datafriend_written(&w));
    datafriend_writer_free(&w);
    if (!b) return (DatafriendOwnedValue){0};
    v = datafriend_box_ref(b);
    break;
  }
  }
  return (DatafriendOwnedValue){v};
}
void datafriend_value_release(DatafriendOwnedValue *owner) {
  if (!owner) return;
  DatafriendValue v = owner->_value;
  if (datafriend_kind_of(v) == TREE_VALUE) containers_radix_drop(NULL, datafriend_value_tree(v).root);
  if (datafriend_kind_of(v) == BOX_VALUE) datafriend_release((DatafriendBox *)(uintptr_t)v._opaque1);
  *owner = (DatafriendOwnedValue){0};
}
size_t datafriend_value_count(DatafriendValue v) {
  if (!datafriend_many(v)) return datafriend_value_valid(v) && !datafriend_is_empty(v);
  if (datafriend_kind_of(v) == TREE_VALUE) return datafriend_value_tree(v).root->count;
  return (datafriend_span_of(v).size - SET_HEADER_SIZE) / 8;
}
static uint64_t datafriend_key_at(DatafriendValue v, size_t i) {
  if (!datafriend_many(v)) return datafriend_describe_value(v).bits ^ datafriend_sign_bit(datafriend_value_type(v));
  if (datafriend_kind_of(v) != TREE_VALUE) return datafriend_packed_key(datafriend_span_of(v).data + SET_HEADER_SIZE, i);
  ContainersRadix tree = datafriend_value_tree(v);
  ContainersRecord record;
  bool ok = containers_radix_select(&tree, i, &record);
  assert(ok);
  (void)ok;
  return record.key;
}
/* Both the reverse index and the physical namespace need the same ordered
 * symmetric difference. Skip identical blocks at the ends of packed values
 * so a point change does not perform a membership probe for every sibling. */
DatafriendMemberDiff datafriend_diff_members(DatafriendValue before, DatafriendValue after) {
  DatafriendMemberDiff d = {before, after, 0, 0, datafriend_value_count(before), datafriend_value_count(after)};
  if (!datafriend_many(before) || !datafriend_many(after) || datafriend_value_type(before) != datafriend_value_type(after) ||
      datafriend_kind_of(before) == TREE_VALUE || datafriend_kind_of(after) == TREE_VALUE) return d;
  const uint8_t *a = datafriend_span_of(before).data + SET_HEADER_SIZE;
  const uint8_t *b = datafriend_span_of(after).data + SET_HEADER_SIZE;
  enum { block = 64 };
  while (d.n - d.i >= block && d.m - d.j >= block &&
         !memcmp(a + d.i * 8, b + d.j * 8, block * 8)) {
    d.i += block;
    d.j += block;
  }
  while (d.n - d.i >= block && d.m - d.j >= block &&
         !memcmp(a + (d.n - block) * 8, b + (d.m - block) * 8, block * 8)) {
    d.n -= block;
    d.m -= block;
  }
  return d;
}
bool datafriend_next_member_change(DatafriendMemberDiff *d, uint64_t *key, bool *added) {
  bool distinct = datafriend_value_type(d->before) != datafriend_value_type(d->after);
  while (d->i < d->n || d->j < d->m) {
    uint64_t x = d->i < d->n ? datafriend_key_at(d->before, d->i) : 0;
    uint64_t y = d->j < d->m ? datafriend_key_at(d->after, d->j) : 0;
    if (!distinct && d->i < d->n && d->j < d->m && x == y) {
      ++d->i;
      ++d->j;
      continue;
    }
    *added = d->i == d->n || (!distinct && d->j < d->m && y < x);
    *key = *added ? y : x;
    if (*added) ++d->j;
    else ++d->i;
    return true;
  }
  return false;
}
void datafriend_scalar_bytes(uint8_t bytes[9], unsigned type, uint64_t key) {
  bytes[0] = type;
  datafriend_store64(bytes + 1, key ^ datafriend_sign_bit(type));
}
DatafriendIterator datafriend_each(DatafriendValue v) { return (DatafriendIterator){v, 0}; }
bool datafriend_next(DatafriendIterator *it, DatafriendValue *out) {
  if (!it || !out || it->position >= datafriend_value_count(it->value)) return false;
  DatafriendValue v = it->value;
  unsigned type = datafriend_value_type(v);
  *out = datafriend_many(v) ? datafriend_scalar(type, datafriend_key_at(v, it->position) ^ datafriend_sign_bit(type)) : v;
  ++it->position;
  return true;
}
static size_t datafriend_lower_key(DatafriendValue v, size_t low, uint64_t key) {
  size_t high = datafriend_value_count(v);
  while (low < high) {
    size_t mid = low + (high - low) / 2;
    uint64_t candidate = datafriend_key_at(v, mid);
    if (key <= candidate) high = mid;
    else low = mid + 1;
  }
  return low;
}
static bool datafriend_has_key(DatafriendValue v, uint64_t key) {
  if (datafriend_kind_of(v) == TREE_VALUE) return containers_radix_find_record(datafriend_value_tree(v).root, key) != NULL;
  size_t i = datafriend_lower_key(v, 0, key);
  return i < datafriend_value_count(v) && datafriend_key_at(v, i) == key;
}
static bool datafriend_same_handle(DatafriendValue a, DatafriendValue b) {
  return a._opaque0 == b._opaque0 && a._opaque1 == b._opaque1;
}
bool datafriend_equal_values(DatafriendValue a, DatafriendValue b) {
  if (!datafriend_value_valid(a) || !datafriend_value_valid(b)) return false;
  if (datafriend_same_handle(a, b)) return true;
  size_t count = datafriend_value_count(a);
  if (count != datafriend_value_count(b) || datafriend_value_type(a) != datafriend_value_type(b)) return false;
  if (datafriend_many(a)) {
    for (size_t i = 0; i < count; ++i)
      if (datafriend_key_at(a, i) != datafriend_key_at(b, i)) return false;
    return true;
  }
  DatafriendDecodedValue x = datafriend_decode_value(a), y = datafriend_decode_value(b);
  if (!x.tag) return datafriend_equal(datafriend_span_of(a), datafriend_span_of(b));
  if (x.tag == df_text_value || x.tag == df_binary) return datafriend_equal(x.payload, y.payload);
  return x.bits == y.bits;
}
bool datafriend_contains(DatafriendValue v, DatafriendValue member) {
  if (datafriend_value_count(member) != 1 || datafriend_value_type(v) != datafriend_value_type(member)) return false;
  return datafriend_many(v) ? datafriend_has_key(v, datafriend_key_at(member, 0)) : datafriend_equal_values(v, member);
}

/* Keep singletons inline. Only the changed path of a live radix snapshot
 * needs copying. A packed input can be searched directly until a write. */
static DatafriendOwnedValue datafriend_finish_tree(ContainersRadix tree, unsigned type) {
  if (containers_radix_count(&tree) > 1)
    return (DatafriendOwnedValue){datafriend_scalar(TREE_VALUE | ((uint64_t)type << 40), (uintptr_t)tree.root)};
  DatafriendValue v = datafriend_empty();
  ContainersRecord r;
  if (containers_radix_select(&tree, 0, &r)) v = datafriend_scalar(type, r.key ^ datafriend_sign_bit(type));
  containers_radix_destroy(&tree);
  return (DatafriendOwnedValue){v};
}
static bool datafriend_insert_key(ContainersRadix *tree, uint64_t key) {
  return containers_radix_set(tree, (ContainersRecord){.key = key}) >= 0;
}
static bool datafriend_start_tree(ContainersRadix *tree, DatafriendValue v) {
  if (datafriend_kind_of(v) == TREE_VALUE) {
    ContainersRadix source = datafriend_value_tree(v);
    *tree = containers_radix_snapshot(&source);
    return true;
  }
  size_t n = datafriend_value_count(v);
  for (size_t i = 0; i < n; ++i)
    if (!datafriend_insert_key(tree, datafriend_key_at(v, i))) return false;
  return true;
}

/* All three operations probe the smaller input. Keep the original snapshot
 * until the first change, including for packed values from a namespace. */
typedef struct {
  DatafriendValue base, probe;
  ContainersRadix result;
  bool erase, on_match, changed;
} DatafriendSetMerge;
static bool datafriend_merge_key(DatafriendSetMerge *m, uint64_t key) {
  if (datafriend_has_key(m->probe, key) != m->on_match) return true;
  if (!m->changed && !datafriend_start_tree(&m->result, m->base)) return false;
  m->changed = true;
  return m->erase ? containers_radix_erase(&m->result, key) == 1 : datafriend_insert_key(&m->result, key);
}
static bool datafriend_merge_block(void *ctx, const ContainersRecord *records, unsigned n) {
  for (unsigned i = 0; i < n; ++i)
    if (!datafriend_merge_key(ctx, records[i].key)) return false;
  return true;
}
static DatafriendOwnedValue datafriend_merge_keys(DatafriendValue source, DatafriendSetMerge m) {
  if (datafriend_kind_of(source) == TREE_VALUE) {
    ContainersRadixBranch *skip = !m.on_match && datafriend_kind_of(m.probe) == TREE_VALUE
                          ? datafriend_value_tree(m.probe).root : NULL;
    if (!datafriend_visit_blocks(datafriend_value_tree(source).root, skip, datafriend_merge_block, &m)) goto fail;
  } else {
    size_t n = datafriend_value_count(source);
    for (size_t i = 0; i < n; ++i)
      if (!datafriend_merge_key(&m, datafriend_key_at(source, i))) goto fail;
  }
  return m.changed ? datafriend_finish_tree(m.result, datafriend_value_type(source)) : datafriend_value_retain(m.base);
fail:
  containers_radix_destroy(&m.result);
  return (DatafriendOwnedValue){0};
}
enum DatafriendSetOp { SET_UNION, SET_INTERSECTION, SET_DIFFERENCE };
static DatafriendOwnedValue datafriend_combine(DatafriendValue a, DatafriendValue b, enum DatafriendSetOp op) {
  if (!datafriend_value_valid(a) || !datafriend_value_valid(b)) return (DatafriendOwnedValue){0};
  if (datafriend_is_empty(a)) return datafriend_value_retain(op == SET_UNION ? b : a);
  if (datafriend_is_empty(b)) return datafriend_value_retain(op == SET_INTERSECTION ? b : a);
  if (datafriend_same_handle(a, b))
    return datafriend_value_retain(op == SET_DIFFERENCE ? datafriend_empty() : a);
  unsigned type = datafriend_value_type(a);
  if (type != datafriend_value_type(b)) return (DatafriendOwnedValue){0};
  if (!datafriend_key_type(type)) {
    bool equal = datafriend_equal_values(a, b);
    if (op == SET_UNION && !equal) return (DatafriendOwnedValue){0};
    bool keep = op == SET_DIFFERENCE ? !equal : equal;
    return datafriend_value_retain(keep ? a : datafriend_empty());
  }

  bool smaller = datafriend_value_count(a) <= datafriend_value_count(b);
  DatafriendValue small = smaller ? a : b, large = smaller ? b : a;
  if (op == SET_UNION)
    return datafriend_merge_keys(small, (DatafriendSetMerge){.base = large, .probe = large});
  if (op == SET_INTERSECTION)
    return datafriend_merge_keys(small, (DatafriendSetMerge){.base = small, .probe = large, .erase = true});
  if (smaller)
    return datafriend_merge_keys(a, (DatafriendSetMerge){.base = datafriend_empty(), .probe = b});
  return datafriend_merge_keys(b, (DatafriendSetMerge){.base = a, .probe = a, .erase = true, .on_match = true});
}
DatafriendOwnedValue datafriend_union(DatafriendValue a, DatafriendValue b) { return datafriend_combine(a, b, SET_UNION); }
DatafriendOwnedValue datafriend_intersection(DatafriendValue a, DatafriendValue b) { return datafriend_combine(a, b, SET_INTERSECTION); }
DatafriendOwnedValue datafriend_difference(DatafriendValue a, DatafriendValue b) { return datafriend_combine(a, b, SET_DIFFERENCE); }
DatafriendOwnedValue datafriend_add(DatafriendValue v, DatafriendValue member) {
  return datafriend_value_count(member) == 1 ? datafriend_union(v, member) : (DatafriendOwnedValue){0};
}
DatafriendOwnedValue datafriend_remove(DatafriendValue v, DatafriendValue member) {
  return datafriend_value_count(member) == 1 ? datafriend_difference(v, member) : (DatafriendOwnedValue){0};
}

static bool datafriend_update_member(DatafriendOwnedValue *set, DatafriendValue member, bool insert) {
  DatafriendValue v = datafriend_borrow(set);
  if (datafriend_kind_of(v) != TREE_VALUE) {
    /* Keep scalar rules and lazy conversion of packed inputs in one place. */
    DatafriendOwnedValue next = insert ? datafriend_add(v, member) : datafriend_remove(v, member);
    if (!datafriend_value_valid(datafriend_borrow(&next))) return false;
    datafriend_value_release(set);
    *set = next;
    return true;
  }
  unsigned type = datafriend_value_type(v);
  if (datafriend_value_count(member) != 1 || datafriend_value_type(member) != type) return false;
  uint64_t key = datafriend_key_at(member, 0);
  if (datafriend_has_key(v, key) == insert) return true;

  /* Use the owner's reference directly. The radix tree copies shared paths
   * and may replace ancestors even if a later allocation fails. */
  ContainersRadix tree = datafriend_value_tree(v);
  bool ok = insert ? datafriend_insert_key(&tree, key) : containers_radix_erase(&tree, key) == 1;
  *set = datafriend_finish_tree(tree, type);
  return ok;
}
bool datafriend_insert(DatafriendOwnedValue *set, DatafriendValue member) { return datafriend_update_member(set, member, true); }
bool datafriend_erase(DatafriendOwnedValue *set, DatafriendValue member) { return datafriend_update_member(set, member, false); }

/* Rebuild a canonical logical value from an ordered stream of physical keys.
 * Singletons keep the usual scalar representation, including member zero. */
bool datafriend_append_member(DatafriendDatabase *s, DatafriendWriter *w, unsigned type, uint64_t key) {
  if (type == df_reference && key > UINT32_MAX)
    return datafriend_fail(s, "invalid reference member");
  if (!w->size) {
    datafriend_append(w, set_header, sizeof(set_header));
    datafriend_u8(w, type);
  }
  if (w->size > DF_LOCAL_VALUE_MAX - 8)
    return datafriend_fail(s, "oversized member set");
  datafriend_u64(w, key);
  return datafriend_memory(s, !w->failed);
}
DatafriendBox *datafriend_members_box(DatafriendDatabase *s, DatafriendWriter *w) {
  if (w->size == SET_HEADER_SIZE + 8) {
    unsigned type = w->data[SET_HEADER_SIZE - 1];
    uint64_t key = datafriend_packed_key(w->data + SET_HEADER_SIZE, 0);
    datafriend_scalar_bytes(w->data, type, key);
    w->size = 9;
  }
  return datafriend_fact_box(s, datafriend_written(w));
}

/* Copy unchanged runs as bytes. The existing box is already in key order,
 * so inserting one member does not require decoding and emitting its peers. */
static bool datafriend_append_run(DatafriendDatabase *s, DatafriendWriter *w, unsigned type, DatafriendValue v, size_t i, size_t end) {
  if (i == end) return true;
  if (!datafriend_many(v)) return datafriend_append_member(s, w, type, datafriend_key_at(v, i));
  if (!w->size) {
    datafriend_append(w, set_header, sizeof(set_header));
    datafriend_u8(w, type);
  }
  if (end - i > (DF_LOCAL_VALUE_MAX - w->size) / 8)
    return datafriend_fail(s, "oversized member set");
  datafriend_append(w, datafriend_span_of(v).data + SET_HEADER_SIZE + 8 * i, 8 * (end - i));
  return datafriend_memory(s, !w->failed);
}
bool datafriend_merge_members(DatafriendDatabase *s, DatafriendBox *box, unsigned type, const DatafriendRecord *records,
                      size_t count, DatafriendWriter *w) {
  DatafriendValue old = box ? datafriend_box_ref(box) : datafriend_empty();
  size_t n = datafriend_value_count(old), i = 0;
  w->size = 0;
  for (size_t j = 0; j < count; ++j) {
    uint64_t member = datafriend_member(records[j].key);
    if (type == df_reference && member > UINT32_MAX)
      return datafriend_fail(s, "invalid reference member");
    if (i < n && datafriend_key_at(old, i) < member) {
      size_t end = datafriend_lower_key(old, i + 1, member);
      if (!datafriend_append_run(s, w, type, old, i, end)) return false;
      i = end;
    }
    if (i < n && datafriend_key_at(old, i) == member) ++i;
    if (records[j].value && !datafriend_append_member(s, w, type, member)) return false;
  }
  return datafriend_append_run(s, w, type, old, i, n);
}
