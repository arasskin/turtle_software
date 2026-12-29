/* Included by db.c. The low byte of a value is its backing kind. Bits 8..39
 * hold a span length, bits 40..47 the element type of a non-singleton.
 * Only immutable roots escape. A NULL pool lets each node outlive any store. */
#include "../containers/radix.h"

static const uint8_t set_header[] = {0xf7, 'D', 'F', 1};
enum { SET_HEADER_SIZE = sizeof(set_header) + 1 };
static bool key_type(unsigned type) { return type == df_integer_value || type == df_reference; }
static uint64_t sign_bit(unsigned type) {
  return type == df_integer_value ? UINT64_C(1) << 63 : 0;
}
static uint64_t packed_key(const uint8_t *keys, size_t i) {
  const uint8_t *p = keys + i * 8;
  uint64_t key = 0;
  for (unsigned j = 0; j < 8; ++j) key = (key << 8) | p[j];
  return key;
}
/* A set has at least two strictly increasing big-endian keys. Unrecognized
 * wire data stays opaque and can still round-trip through df_encoded. */
static df_value inspect_wire(df_value v, const uint8_t *data, size_t size) {
  if (!data || size < SET_HEADER_SIZE + 16 || (size - SET_HEADER_SIZE) % 8 ||
      memcmp(data, set_header, sizeof set_header)) return v;
  unsigned type = data[sizeof set_header];
  if (!key_type(type)) return v;
  const uint8_t *keys = data + SET_HEADER_SIZE;
  size_t count = (size - SET_HEADER_SIZE) / 8;
  for (size_t i = 1; i < count; ++i)
    if (packed_key(keys, i - 1) >= packed_key(keys, i)) return v;
  if (type == df_reference && packed_key(keys, count - 1) > UINT32_MAX) return v;
  v._opaque0 |= (uint64_t)type << 40;
  return v;
}
static ct_radix value_tree(df_value v) {
  return (ct_radix){(ct_radix_branch *)(uintptr_t)v._opaque1, NULL};
}
static bool many(df_value v) { return (v._opaque0 >> 40) != 0; }
/* Caller-owned encoded spans still need copying at append. */
bool df_defer_value(df_value v) {
  return many(v) && (kind_of(v) == TREE_VALUE || kind_of(v) == BOX_VALUE);
}
/* Visit leaves in order, skipping subtrees shared with another snapshot.
 * Two roots can have different heights after a split. Descend the higher
 * one by prefix. Only pointer identity permits skipping a subtree. */
typedef bool (*block_fn)(void *, const ct_record *, unsigned);
static bool visit_blocks(ct_radix_branch *n, ct_radix_branch *other, block_fn visit, void *ctx) {
  bool leaf = n->shift == CT_RADIX_LEAF;
  while (other && other->shift != CT_RADIX_LEAF && (leaf || other->shift > n->shift)) {
    uint64_t prefix = leaf ? ct_radix_records(n)[0].key : ct_radix_dir(n)->prefix;
    unsigned bit = ct_radix_digit(prefix, other->shift);
    other = (other->mask & bit) ? ct_radix_dir(other)->items[ct_radix_index_of(other, bit)].child
                                : NULL;
  }
  if (n == other) return true;
  unsigned count = ct_radix_used(n);
  if (leaf) return visit(ctx, ct_radix_records(n), count);
  for (unsigned i = 0; i < count; ++i)
    if (!visit_blocks(ct_radix_dir(n)->items[i].child, other, visit, ctx)) return false;
  return true;
}
static bool encode_block(void *ctx, const ct_record *records, unsigned n) {
  df_writer *w = ctx;
  for (unsigned i = 0; i < n; ++i) df_u64(w, records[i].key);
  return !w->failed;
}
static bool encode_tree(df_writer *w, df_value v, size_t limit) {
  ct_radix tree = value_tree(v);
  size_t n = ct_radix_count(&tree);
  if (limit < SET_HEADER_SIZE || n > (limit - SET_HEADER_SIZE) / 8) return false;
  size_t bytes = SET_HEADER_SIZE + n * 8;
  if (bytes > SIZE_MAX - w->size || !df_reserve(w, w->size + bytes)) return false;
  df_append(w, set_header, sizeof set_header);
  df_u8(w, df_value_type(v));
  return visit_blocks(tree.root, NULL, encode_block, w);
}

df_value df_empty(void) { return scalar(EMPTY_VALUE, 0); }
bool df_is_empty(df_value v) { return kind_of(v) == EMPTY_VALUE; }
bool df_value_valid(df_value v) {
  return df_var_index(v) == -1 && kind_of(v) != INVALID_VALUE &&
         (kind_of(v) != df_number || df_value_type(v) == df_number);
}
df_value df_borrow(const df_owned_value *owner) {
  return owner && owner->_value._opaque0 ? owner->_value : scalar(INVALID_VALUE, 0);
}
df_owned_value df_value_retain(df_value v) {
  if (!df_value_valid(v)) return (df_owned_value){0};
  switch (kind_of(v)) {
  case TREE_VALUE:
    ct_radix_hold(value_tree(v).root);
    break;
  case BOX_VALUE:
    df_retain((df_box *)(uintptr_t)v._opaque1);
    break;
  case ENCODED:
  case df_text_value:
  case df_binary: {
    /* Caller storage may disappear immediately. Own its encoded bytes. */
    df_writer w = {0};
    df_box *b = NULL;
    if (kind_of(v) == ENCODED) b = df_box_new(span_of(v));
    else if (df_encode_value(&w, v, UINT32_MAX)) b = df_box_new(df_written(&w));
    df_writer_free(&w);
    if (!b) return (df_owned_value){0};
    v = df_box_ref(b);
    break;
  }
  }
  return (df_owned_value){v};
}
void df_value_release(df_owned_value *owner) {
  if (!owner) return;
  df_value v = owner->_value;
  if (kind_of(v) == TREE_VALUE) ct_radix_drop(NULL, value_tree(v).root);
  if (kind_of(v) == BOX_VALUE) df_release((df_box *)(uintptr_t)v._opaque1);
  *owner = (df_owned_value){0};
}
size_t df_value_count(df_value v) {
  if (!many(v)) return df_value_valid(v) && !df_is_empty(v);
  if (kind_of(v) == TREE_VALUE) return value_tree(v).root->count;
  return (span_of(v).size - SET_HEADER_SIZE) / 8;
}
static uint64_t key_at(df_value v, size_t i) {
  if (!many(v)) return describe_value(v).bits ^ sign_bit(df_value_type(v));
  if (kind_of(v) != TREE_VALUE) return packed_key(span_of(v).data + SET_HEADER_SIZE, i);
  ct_radix tree = value_tree(v);
  ct_record record;
  bool ok = ct_radix_select(&tree, i, &record);
  assert(ok);
  (void)ok;
  return record.key;
}
/* Both the reverse index and the physical store need the same ordered
 * symmetric difference. Skip identical blocks at the ends of packed values
 * so a point change does not perform a membership probe for every sibling. */
df_member_diff df_diff_members(df_value before, df_value after) {
  df_member_diff d = {before, after, 0, 0, df_value_count(before), df_value_count(after)};
  if (!many(before) || !many(after) || df_value_type(before) != df_value_type(after) ||
      kind_of(before) == TREE_VALUE || kind_of(after) == TREE_VALUE) return d;
  const uint8_t *a = span_of(before).data + SET_HEADER_SIZE;
  const uint8_t *b = span_of(after).data + SET_HEADER_SIZE;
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
bool df_next_member_change(df_member_diff *d, uint64_t *key, bool *added) {
  bool distinct = df_value_type(d->before) != df_value_type(d->after);
  while (d->i < d->n || d->j < d->m) {
    uint64_t x = d->i < d->n ? key_at(d->before, d->i) : 0;
    uint64_t y = d->j < d->m ? key_at(d->after, d->j) : 0;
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
void df_scalar_bytes(uint8_t bytes[9], unsigned type, uint64_t key) {
  bytes[0] = type;
  df_store64(bytes + 1, key ^ sign_bit(type));
}
df_iterator df_each(df_value v) { return (df_iterator){v, 0}; }
bool df_next(df_iterator *it, df_value *out) {
  if (!it || !out || it->position >= df_value_count(it->value)) return false;
  df_value v = it->value;
  unsigned type = df_value_type(v);
  *out = many(v) ? scalar(type, key_at(v, it->position) ^ sign_bit(type)) : v;
  ++it->position;
  return true;
}
static size_t lower_key(df_value v, size_t low, uint64_t key) {
  size_t high = df_value_count(v);
  while (low < high) {
    size_t mid = low + (high - low) / 2;
    uint64_t candidate = key_at(v, mid);
    if (key <= candidate) high = mid;
    else low = mid + 1;
  }
  return low;
}
static bool has_key(df_value v, uint64_t key) {
  if (kind_of(v) == TREE_VALUE) return ct_radix_find_record(value_tree(v).root, key) != NULL;
  size_t i = lower_key(v, 0, key);
  return i < df_value_count(v) && key_at(v, i) == key;
}
static bool same_handle(df_value a, df_value b) {
  return a._opaque0 == b._opaque0 && a._opaque1 == b._opaque1;
}
bool df_equal_values(df_value a, df_value b) {
  if (!df_value_valid(a) || !df_value_valid(b)) return false;
  if (same_handle(a, b)) return true;
  size_t count = df_value_count(a);
  if (count != df_value_count(b) || df_value_type(a) != df_value_type(b)) return false;
  if (many(a)) {
    for (size_t i = 0; i < count; ++i)
      if (key_at(a, i) != key_at(b, i)) return false;
    return true;
  }
  decoded_value x = decode_value(a), y = decode_value(b);
  if (!x.tag) return df_equal(span_of(a), span_of(b));
  if (x.tag == df_text_value || x.tag == df_binary) return df_equal(x.payload, y.payload);
  return x.bits == y.bits;
}
bool df_contains(df_value v, df_value member) {
  if (df_value_count(member) != 1 || df_value_type(v) != df_value_type(member)) return false;
  return many(v) ? has_key(v, key_at(member, 0)) : df_equal_values(v, member);
}

/* Keep singletons inline. Only the changed path of a live radix snapshot
 * needs copying. A packed input can be searched directly until a write. */
static df_owned_value finish_tree(ct_radix tree, unsigned type) {
  if (ct_radix_count(&tree) > 1)
    return (df_owned_value){scalar(TREE_VALUE | ((uint64_t)type << 40), (uintptr_t)tree.root)};
  df_value v = df_empty();
  ct_record r;
  if (ct_radix_select(&tree, 0, &r)) v = scalar(type, r.key ^ sign_bit(type));
  ct_radix_destroy(&tree);
  return (df_owned_value){v};
}
static bool insert_key(ct_radix *tree, uint64_t key) {
  return ct_radix_set(tree, (ct_record){.key = key}) >= 0;
}
static bool start_tree(ct_radix *tree, df_value v) {
  if (kind_of(v) == TREE_VALUE) {
    ct_radix source = value_tree(v);
    *tree = ct_radix_snapshot(&source);
    return true;
  }
  size_t n = df_value_count(v);
  for (size_t i = 0; i < n; ++i)
    if (!insert_key(tree, key_at(v, i))) return false;
  return true;
}

/* All three operations probe the smaller input. Keep the original snapshot
 * until the first change, including for packed values from a store. */
typedef struct {
  df_value base, probe;
  ct_radix result;
  bool erase, on_match, changed;
} set_merge;
static bool merge_key(set_merge *m, uint64_t key) {
  if (has_key(m->probe, key) != m->on_match) return true;
  if (!m->changed && !start_tree(&m->result, m->base)) return false;
  m->changed = true;
  return m->erase ? ct_radix_erase(&m->result, key) == 1 : insert_key(&m->result, key);
}
static bool merge_block(void *ctx, const ct_record *records, unsigned n) {
  for (unsigned i = 0; i < n; ++i)
    if (!merge_key(ctx, records[i].key)) return false;
  return true;
}
static df_owned_value merge_keys(df_value source, set_merge m) {
  if (kind_of(source) == TREE_VALUE) {
    ct_radix_branch *skip = !m.on_match && kind_of(m.probe) == TREE_VALUE
                          ? value_tree(m.probe).root : NULL;
    if (!visit_blocks(value_tree(source).root, skip, merge_block, &m)) goto fail;
  } else {
    size_t n = df_value_count(source);
    for (size_t i = 0; i < n; ++i)
      if (!merge_key(&m, key_at(source, i))) goto fail;
  }
  return m.changed ? finish_tree(m.result, df_value_type(source)) : df_value_retain(m.base);
fail:
  ct_radix_destroy(&m.result);
  return (df_owned_value){0};
}
enum set_op { SET_UNION, SET_INTERSECTION, SET_DIFFERENCE };
static df_owned_value combine(df_value a, df_value b, enum set_op op) {
  if (!df_value_valid(a) || !df_value_valid(b)) return (df_owned_value){0};
  if (df_is_empty(a)) return df_value_retain(op == SET_UNION ? b : a);
  if (df_is_empty(b)) return df_value_retain(op == SET_INTERSECTION ? b : a);
  if (same_handle(a, b))
    return df_value_retain(op == SET_DIFFERENCE ? df_empty() : a);
  unsigned type = df_value_type(a);
  if (type != df_value_type(b)) return (df_owned_value){0};
  if (!key_type(type)) {
    bool equal = df_equal_values(a, b);
    if (op == SET_UNION && !equal) return (df_owned_value){0};
    bool keep = op == SET_DIFFERENCE ? !equal : equal;
    return df_value_retain(keep ? a : df_empty());
  }

  bool smaller = df_value_count(a) <= df_value_count(b);
  df_value small = smaller ? a : b, large = smaller ? b : a;
  if (op == SET_UNION)
    return merge_keys(small, (set_merge){.base = large, .probe = large});
  if (op == SET_INTERSECTION)
    return merge_keys(small, (set_merge){.base = small, .probe = large, .erase = true});
  if (smaller)
    return merge_keys(a, (set_merge){.base = df_empty(), .probe = b});
  return merge_keys(b, (set_merge){.base = a, .probe = a, .erase = true, .on_match = true});
}
df_owned_value df_union(df_value a, df_value b) { return combine(a, b, SET_UNION); }
df_owned_value df_intersection(df_value a, df_value b) { return combine(a, b, SET_INTERSECTION); }
df_owned_value df_difference(df_value a, df_value b) { return combine(a, b, SET_DIFFERENCE); }
df_owned_value df_add(df_value v, df_value member) {
  return df_value_count(member) == 1 ? df_union(v, member) : (df_owned_value){0};
}
df_owned_value df_remove(df_value v, df_value member) {
  return df_value_count(member) == 1 ? df_difference(v, member) : (df_owned_value){0};
}

/* Rebuild a canonical logical value from an ordered stream of physical keys.
 * Singletons keep the usual scalar representation, including member zero. */
bool df_append_member(df_store *s, df_writer *w, unsigned type, uint64_t key) {
  if (type == df_reference && key > UINT32_MAX)
    return df_fail(s, "invalid reference member");
  if (!w->size) {
    df_append(w, set_header, sizeof(set_header));
    df_u8(w, type);
  }
  if (w->size > DF_LOCAL_VALUE_MAX - 8)
    return df_fail(s, "oversized member set");
  df_u64(w, key);
  return df_memory(s, !w->failed);
}
df_box *df_members_box(df_store *s, df_writer *w) {
  if (w->size == SET_HEADER_SIZE + 8) {
    unsigned type = w->data[SET_HEADER_SIZE - 1];
    uint64_t key = packed_key(w->data + SET_HEADER_SIZE, 0);
    df_scalar_bytes(w->data, type, key);
    w->size = 9;
  }
  return df_fact_box(s, df_written(w));
}

/* Copy unchanged runs as bytes. The existing box is already in key order,
 * so inserting one member does not require decoding and emitting its peers. */
static bool append_run(df_store *s, df_writer *w, unsigned type, df_value v, size_t i, size_t end) {
  if (i == end) return true;
  if (!many(v)) return df_append_member(s, w, type, key_at(v, i));
  if (!w->size) {
    df_append(w, set_header, sizeof(set_header));
    df_u8(w, type);
  }
  if (end - i > (DF_LOCAL_VALUE_MAX - w->size) / 8)
    return df_fail(s, "oversized member set");
  df_append(w, span_of(v).data + SET_HEADER_SIZE + 8 * i, 8 * (end - i));
  return df_memory(s, !w->failed);
}
bool df_merge_members(df_store *s, df_box *box, unsigned type, const df_record *records,
                      size_t count, df_writer *w) {
  df_value old = box ? df_box_ref(box) : df_empty();
  size_t n = df_value_count(old), i = 0;
  w->size = 0;
  for (size_t j = 0; j < count; ++j) {
    uint64_t member = df_member(records[j].key);
    if (type == df_reference && member > UINT32_MAX)
      return df_fail(s, "invalid reference member");
    if (i < n && key_at(old, i) < member) {
      size_t end = lower_key(old, i + 1, member);
      if (!append_run(s, w, type, old, i, end)) return false;
      i = end;
    }
    if (i < n && key_at(old, i) == member) ++i;
    if (records[j].value && !df_append_member(s, w, type, member)) return false;
  }
  return append_run(s, w, type, old, i, n);
}
