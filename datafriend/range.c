#include "store.h"
#include <math.h>

/* One numeric index per (live view, projected attribute). A descriptor is
 * borrowed from the view. Its storage exists only while it has subscribers. */
typedef struct {
  union {
    int64_t i;
    double d;
  } value;
  uint32_t id;
  bool real;
} entry;
typedef struct range {
  df_watch watch;
  struct range *next;
  df_index *index;
  bool relative;
  uint32_t anchor;
  int32_t from, to;
  entry low, high;
} range;
struct df_index {
  df_index *next;
  df_query *query;
  uint32_t attribute;
  entry *items, *removed;
  size_t count, capacity, removals, removal_capacity;
  range *fixed;
  ct_map anchors, pending;
  size_t radius;
  bool radius_dirty, enabled;
};

/* Comparing the integer to the truncated double first preserves every bit
 * of 64-bit order values even when coordinate bounds are supplied as reals. */
static int mixed(int64_t i, double d) {
  if (d >= 0x1p63)
    return -1;
  if (d < -0x1p63)
    return 1;
  int64_t j = (int64_t)d;
  if (i != j)
    return i < j ? -1 : 1;
  return ((double)j > d) - ((double)j < d);
}
static int compare(const void *a, const void *b) {
  const entry *x = a, *y = b;
  int c;
  if (x->real != y->real)
    c = x->real ? -mixed(y->value.i, x->value.d) : mixed(x->value.i, y->value.d);
  else if (x->real)
    c = (x->value.d > y->value.d) - (x->value.d < y->value.d);
  else
    c = (x->value.i > y->value.i) - (x->value.i < y->value.i);
  return c ? c : (x->id > y->id) - (x->id < y->id);
}
static bool bound(entry *e, df_value v, uint32_t id) {
  e->id = id;
  uint8_t type = df_value_type(v);
  e->real = type == df_number;
  return e->real ? df_value_real(v, &e->value.d) == DF_OK
                 : type == df_integer_value && df_value_int(v, &e->value.i) == DF_OK;
}
static bool decode(entry *e, uint32_t id, df_box *box) {
  if (!box || box->size != 9)
    return false;
  df_value v = df_box_ref(box);
  e->id = id;
  e->real = box->data[0] == df_number;
  return e->real ? df_value_real(v, &e->value.d) == DF_OK : df_value_int(v, &e->value.i) == DF_OK;
}
static bool lookup(const df_index *idx, uint32_t id, entry *e) {
  return decode(e, id, df_view_box(idx->query->result, df_pair_key(id, idx->attribute)));
}
static size_t search(const df_index *idx, entry e, bool upper) {
  size_t lo = 0, hi = idx->count;
  while (lo < hi) {
    size_t m = lo + (hi - lo) / 2;
    if (compare(idx->items + m, &e) < (int)upper)
      lo = m + 1;
    else
      hi = m;
  }
  return lo;
}
static bool reserve(df_index *idx) {
  return df_memory(idx->query->store,
                   ct_array_reserve(&idx->items, &idx->capacity, idx->count + 1, sizeof(entry)));
}
static bool rebuild(df_index *idx) {
  ct_map *facts = &idx->query->result->facts;
  idx->count = 0;
  for (size_t i = 0; i < facts->size; ++i) {
    ct_pair p = facts->items[i];
    entry e;
    if ((uint32_t)p.key != idx->attribute || !decode(&e, p.key >> 32, (df_box *)p.value))
      continue;
    if (!reserve(idx))
      return false;
    idx->items[idx->count++] = e;
  }
  if (idx->count > 1)
    qsort(idx->items, idx->count, sizeof(entry), compare);
  return true;
}
static size_t clamp_index(int64_t i, size_t n) {
  return i < 0 ? 0 : (uint64_t)i > n ? n : (size_t)i;
}
static void bounds(range *r, size_t *lo, size_t *hi) {
  df_index *idx = r->index;
  if (!r->relative) {
    *lo = search(idx, r->low, false);
    *hi = search(idx, r->high, true);
    return;
  }
  entry e;
  if (!lookup(idx, r->anchor, &e)) {
    *lo = *hi = 0;
    return;
  }
  int64_t pos = (int64_t)search(idx, e, false);
  *lo = clamp_index(pos + r->from, idx->count);
  *hi = clamp_index(pos + r->to + 1, idx->count);
}
/* Range results retain the source's immutable boxes. This keeps an explicitly
 * retained result readable after its subscription and source have gone away. */
static bool project(df_query *q, ct_map *out, uint32_t id) {
  df_store *s = q->store;
  df_cursor column = {0};
  size_t n = q->all ? s->columns.size : q->count;
  for (size_t i = 0; i < n; ++i) {
    if (!q->all && !q->clauses[i].projected)
      continue;
    if (q->all) df_directory_next(&s->columns, &column);
    uint32_t attr = q->all ? (uint32_t)column.key : q->clauses[i].attribute;
    uint64_t key = df_pair_key(id, attr);
    df_box *box = df_view_box(q->result, key);
    if (!box || ct_map_get(out, key))
      continue;
    if (!df_memory(s, ct_map_put(out, key, (uintptr_t)box)))
      return false;
    df_retain(box);
  }
  return true;
}
static bool changes(df_store *s, df_view *v, ct_map *a, ct_map *b) {
  for (size_t i = 0; i < a->size; ++i) {
    ct_pair p = a->items[i], *other = ct_map_get(b, p.key);
    if (other && df_box_equal((df_box *)p.value, (df_box *)other->value))
      continue;
    if (!df_memory(s, ct_map_put(&v->entities, p.key >> 32, 0) &&
                          ct_map_put(&v->attributes, (uint32_t)p.key, 0)))
      return false;
  }
  return true;
}
static bool refresh(range *r, df_writer *out) {
  df_index *idx = r->index;
  df_query *q = idx->query;
  df_store *s = q->store;
  df_view *v = r->watch.result;
  df_entities *ids = v->ordered;
  size_t lo, hi;
  bounds(r, &lo, &hi);
  df_changes_clear(v);
  v->reset = !out;
  v->membership = ids->count != hi - lo;
  bool touched = false;
  for (size_t i = lo; !v->membership && i < hi; ++i) {
    uint32_t id = idx->items[i].id;
    v->membership = id != ids->data[i - lo];
    touched |= ct_map_get(&q->result->entities, id) != NULL;
  }
  if (out && !v->membership && !touched)
    return true;
  if (!df_memory(s, ct_array_reserve(&ids->data, &ids->capacity, hi - lo, sizeof(uint32_t))))
    return false;
  ct_map next = {0};
  for (size_t i = lo; i < hi; ++i) {
    ids->data[i - lo] = idx->items[i].id;
    if (!project(q, &next, idx->items[i].id))
      goto fail;
  }
  ids->count = hi - lo;
  if (out && (!changes(s, v, &v->facts, &next) || !changes(s, v, &next, &v->facts)))
    goto fail;
  df_boxes_free(&v->facts);
  v->facts = next;
  if (s->view && v->watching)
    df_union_rebuild(s);
  if (out && (v->membership || v->entities.size)) {
    df_u64(out, r->watch.id);
    return df_memory(s, !out->failed);
  }
  return true;
fail:
  df_boxes_free(&next);
  return false;
}

static void clear_index(df_index *idx) {
  free(idx->items);
  free(idx->removed);
  ct_map_free(&idx->anchors);
  ct_map_free(&idx->pending);
  *idx = (df_index){.next = idx->next, .query = idx->query, .attribute = idx->attribute};
}
void df_ranges_free(df_query *q) {
  while (q->indexes) {
    df_index *idx = q->indexes;
    q->indexes = idx->next;
    clear_index(idx);
    free(idx);
  }
}
df_index *df_order(df_view *v, uint32_t attr) {
  if (!v || !v->source || v->scope->poisoned || !attr)
    return NULL;
  df_query *q = v->source;
  bool found = q->all;
  for (uint32_t i = 0; i < q->count; i++)
    found |= q->clauses[i].projected && q->clauses[i].attribute == attr;
  if (!found) {
    df_fail(q->store, "order attribute is not projected");
    return NULL;
  }
  for (df_index *idx = q->indexes; idx; idx = idx->next)
    if (idx->attribute == attr)
      return idx;
  df_index *idx = calloc(1, sizeof(*idx));
  if (!df_memory(q->store, idx != NULL))
    return NULL;
  idx->query = q;
  idx->attribute = attr;
  idx->next = q->indexes;
  q->indexes = idx;
  return idx;
}
static bool active(const df_index *idx) { return idx->enabled || idx->fixed || idx->anchors.size; }
df_status df_index_enable(df_index *idx) {
  if (!idx || idx->query->store->scope->poisoned || (!active(idx) && !rebuild(idx)))
    return DF_ERROR;
  idx->enabled = true;
  return DF_OK;
}
size_t df_index_count(const df_index *idx) {
  return idx && active(idx) && !idx->query->store->scope->poisoned ? idx->count : 0;
}
df_status df_index_rank(const df_index *idx, uint32_t id, size_t *position) {
  if (!idx || !position || !active(idx) || idx->query->store->scope->poisoned)
    return DF_ERROR;
  entry e;
  if (!lookup(idx, id, &e))
    return DF_ABSENT;
  size_t rank = search(idx, e, false);
  if (rank >= idx->count || idx->items[rank].id != id)
    return DF_ABSENT;
  *position = rank;
  return DF_OK;
}
df_status df_index_at(const df_index *idx, int64_t position, uint32_t *entity) {
  if (!idx || !entity || !active(idx) || idx->query->store->scope->poisoned)
    return DF_ERROR;
  if (position < 0)
    position += (int64_t)idx->count;
  if (position < 0 || (uint64_t)position >= idx->count)
    return DF_ABSENT;
  *entity = idx->items[position].id;
  return DF_OK;
}
static size_t radius(const range *r) {
  size_t left = r->from < 0 ? (size_t)-(int64_t)r->from : 0;
  size_t right = r->to > 0 ? (size_t)r->to : 0;
  return left > right ? left : right;
}
static df_watch *subscribe(df_index *idx, range spec, df_closure cb) {
  df_query *q = idx->query;
  df_store *s = q->store;
  if (!df_healthy(s) || !s->next_view)
    return NULL;
  range *r = malloc(sizeof(*r));
  if (!df_memory(s, r != NULL))
    return NULL;
  *r = spec;
  r->index = idx;
  df_view *v = r->watch.result = df_view_new(s->scope);
  if (!df_memory(s, v && (v->ordered = calloc(1, sizeof(df_entities)))) ||
      (!active(idx) && !rebuild(idx)) || !refresh(r, NULL))
    goto fail;
  if (r->relative) {
    ct_pair *p = ct_map_get(&idx->anchors, r->anchor);
    r->next = p ? (range *)p->value : NULL;
    if (!df_memory(s, ct_map_put(&idx->anchors, r->anchor, (uintptr_t)r)))
      goto fail;
    if (radius(r) >= idx->radius) {
      idx->radius = radius(r);
      idx->radius_dirty = false;
    }
  } else {
    r->next = idx->fixed;
    idx->fixed = r;
  }
  ++q->owners;
  r->watch.id = s->next_view++;
  return df_watch_register(s, &r->watch, cb);
fail:
  df_view_release(v);
  free(r);
  if (!active(idx))
    clear_index(idx);
  return NULL;
}
static bool numeric_bounds(df_index *idx, df_value low, df_value high, entry *a, entry *b) {
  if (!bound(a, low, 0) || !bound(b, high, UINT32_MAX) || compare(a, b) > 0)
    return df_fail(idx->query->store, "invalid numeric range");
  return true;
}
df_watch *df_watch_range(df_index *idx, df_value low, df_value high, df_closure cb) {
  range r = {0};
  if (!idx || !numeric_bounds(idx, low, high, &r.low, &r.high))
    return NULL;
  return subscribe(idx, r, cb);
}

/* The source has not changed, so only the two edges can gain or lose
 * projected facts. Reserve change tracking before releasing any boxes. */
static void drop_row(df_view *v, df_query *q, uint32_t id) {
  df_cursor column = {0};
  size_t fields = q->all ? q->store->columns.size : q->count;
  for (size_t i = 0; i < fields; ++i) {
    if (q->all) df_directory_next(&q->store->columns, &column);
    uint32_t a = q->all ? (uint32_t)column.key : q->clauses[i].attribute;
    uint64_t key = df_pair_key(id, a);
    df_box *box = df_view_box(v, key);
    if (box) {
      ct_map_erase(&v->facts, key);
      df_release(box);
      ct_map_put(&v->attributes, a, 0);
    }
  }
  ct_map_put(&v->entities, id, 0);
}

/* Consecutive slices of the same index have at most one common interval.
 * Skip it in both directions. Only the packed IDs may need a memmove. */
static bool move_window(range *r, size_t old, size_t lo, size_t hi) {
  df_index *idx = r->index;
  df_query *q = idx->query;
  df_store *s = q->store;
  df_view *v = r->watch.result;
  df_entities *ids = v->ordered;
  size_t end = old + ids->count;
  size_t first = old > lo ? old : lo, last = end < hi ? end : hi;
  size_t kept = first < last ? last - first : 0;
  size_t leaving = ids->count - kept, entering = hi - lo - kept;
  size_t fields = q->all ? s->columns.size : q->count;
  if (!df_memory(s, ct_map_reserve(&v->entities, leaving + entering) &&
                        ct_map_reserve(&v->attributes, fields)))
    return false;

  /* Appends leave all old facts intact until allocation succeeds. */
  size_t before = v->facts.size;
  for (size_t i = lo; i < hi;) {
    if (kept && i == first)
      i = last;
    else if (!project(q, &v->facts, idx->items[i++].id))
      goto undo;
  }
  if (!df_memory(s, ct_array_reserve(&ids->data, &ids->capacity, hi - lo, sizeof(*ids->data))))
    goto undo;

  df_changes_clear(v);
  v->membership = true;
  for (size_t j = before; j < v->facts.size; ++j) {
    uint64_t key = v->facts.items[j].key;
    ct_map_put(&v->entities, key >> 32, 0);
    ct_map_put(&v->attributes, (uint32_t)key, 0);
  }
  for (size_t i = old; i < end;) {
    if (kept && i == first)
      i = last;
    else
      drop_row(v, q, idx->items[i++].id);
  }
  if (kept && lo != old)
    memmove(ids->data + (first - lo), ids->data + (first - old), kept * sizeof(*ids->data));
  for (size_t i = lo; i < hi;) {
    if (kept && i == first)
      i = last;
    else {
      ids->data[i - lo] = idx->items[i].id;
      ++i;
    }
  }
  ids->count = hi - lo;
  return true;
undo:
  while (v->facts.size > before) {
    ct_pair pair = v->facts.items[v->facts.size - 1];
    ct_map_erase(&v->facts, pair.key);
    df_release((df_box *)pair.value);
  }
  return false;
}

df_status df_range_set(df_watch *w, df_value low, df_value high) {
  if (!w || !w->result || !w->result->ordered)
    return DF_ERROR;
  range *r = (range *)w;
  df_index *idx = r->index;
  df_store *s = idx->query->store;
  entry a, b;
  if (r->relative) {
    df_fail(s, "cannot move a relative range");
    return DF_ERROR;
  }
  if (!df_healthy(s) || !numeric_bounds(idx, low, high, &a, &b))
    return DF_ERROR;
  if (!compare(&a, &r->low) && !compare(&b, &r->high))
    return DF_OK;

  /* Edits outside the range may have shifted its rank since the last call. */
  size_t old = search(idx, r->low, false), count = w->result->ordered->count;
  size_t lo = search(idx, a, false), hi = search(idx, b, true);
  bool changed = hi - lo != count || (count && old != lo);
  if (changed && !move_window(r, old, lo, hi))
    return DF_ERROR;
  if (changed && s->view)
    df_union_rebuild(s);
  /* Even a silent move changes which future insertions affect this watch. */
  r->low = a;
  r->high = b;
  if (changed && w->callback.call) {
    /* Normal single-watch publication. The callback may remove this range. */
    uint8_t message[12] = {0, 0, 0, 1};
    df_store64(message + 4, w->id);
    df_notify(s, df_span(message, sizeof(message)));
  }
  return DF_OK;
}
df_watch *df_watch_relative(df_index *idx, uint32_t anchor, int32_t low, int32_t high,
                            df_closure cb) {
  if (!idx)
    return NULL;
  if (low > high) {
    df_fail(idx->query->store, "reversed relative range");
    return NULL;
  }
  return subscribe(idx, (range){.relative = true, .anchor = anchor, .from = low, .to = high}, cb);
}
df_query *df_range_source(df_watch *w) { return ((range *)w)->index->query; }
void df_range_remove(df_watch *w) {
  range *r = (range *)w;
  df_index *idx = r->index;
  df_query *q = idx->query;
  ct_pair *p = r->relative ? ct_map_get(&idx->anchors, r->anchor) : NULL;
  range *head = p ? (range *)p->value : idx->fixed;
  range **link = &head;
  while (*link != r)
    link = &(*link)->next;
  *link = r->next;
  if (r->relative && radius(r) == idx->radius)
    idx->radius_dirty = true;
  if (!p)
    idx->fixed = head;
  else if (head)
    p->value = (uintptr_t)head;
  else
    ct_map_erase(&idx->anchors, r->anchor);
  if (!active(idx))
    clear_index(idx);
  df_query_release(q->store, q);
}

/* Capture old keys while query evaluation still owns the old boxes. Insert
 * only the final keys once all projected facts for the edit have settled. */
bool df_ranges_record(df_query *q, uint64_t key, df_box *old) {
  if (!old)
    return true;
  for (df_index *idx = q->indexes; idx; idx = idx->next) {
    entry e;
    if (!active(idx) || idx->attribute != (uint32_t)key || !decode(&e, key >> 32, old))
      continue;
    if (!df_memory(q->store, ct_array_reserve(&idx->removed, &idx->removal_capacity,
                                              idx->removals + 1, sizeof(entry))))
      return false;
    idx->removed[idx->removals++] = e;
  }
  return true;
}
static bool schedule(df_index *idx, range *r) {
  return df_memory(idx->query->store, ct_map_put(&idx->pending, r->watch.id, (uintptr_t)r));
}
/* A changed entity can only affect anchors within the largest watched
 * offset of its old or new position. Deduplicate candidates across a batch. */
static bool near_key(df_index *idx, entry e) {
  for (range *r = idx->fixed; r; r = r->next)
    if (compare(&r->low, &e) <= 0 && compare(&r->high, &e) >= 0 && !schedule(idx, r))
      return false;
  if (!idx->anchors.size)
    return true;
  size_t pos = search(idx, e, false);
  size_t lo = pos > idx->radius ? pos - idx->radius : 0;
  size_t hi = clamp_index((int64_t)pos + idx->radius + 1, idx->count);
  for (size_t i = lo; i < hi; i++) {
    ct_pair *p = ct_map_get(&idx->anchors, idx->items[i].id);
    for (range *r = p ? (range *)p->value : NULL; r; r = r->next)
      if (!schedule(idx, r))
        return false;
  }
  return true;
}
static bool update_keys(df_index *idx, ct_map *ids) {
  for (size_t i = 0; i < idx->removals; i++) {
    entry e = idx->removed[i];
    size_t j = search(idx, e, false);
    if (j == idx->count || compare(&e, idx->items + j))
      continue;
    --idx->count;
    memmove(idx->items + j, idx->items + j + 1, (idx->count - j) * sizeof(entry));
  }
  for (size_t i = 0; i < ids->size; i++) {
    entry e;
    if (!lookup(idx, ids->items[i].key, &e))
      continue;
    size_t j = search(idx, e, false);
    if (j < idx->count && !compare(&e, idx->items + j))
      continue;
    if (!reserve(idx))
      return false;
    memmove(idx->items + j + 1, idx->items + j, (idx->count - j) * sizeof(entry));
    idx->items[j] = e;
    ++idx->count;
  }
  return true;
}
bool df_ranges_update(df_query *q, df_writer *out) {
  ct_map *ids = &q->result->entities;
  for (df_index *idx = q->indexes; idx; idx = idx->next) {
    if (!active(idx))
      continue;
    /* Recompute once per batch of removals, never once per watch during teardown. */
    if (idx->radius_dirty) {
      idx->radius = 0;
      for (size_t i = 0; i < idx->anchors.size; i++)
        for (range *r = (range *)idx->anchors.items[i].value; r; r = r->next)
          if (radius(r) > idx->radius)
            idx->radius = radius(r);
      idx->radius_dirty = false;
    }
    bool keys = ct_map_get(&q->result->attributes, idx->attribute) != NULL;
    bool all = !out || ids->size > 32 || (idx->radius > 32 && ids->size > 1);
    if (!all)
      for (size_t j = 0; j < idx->removals; ++j)
        if (!near_key(idx, idx->removed[j]))
          return false;
    if (!out || (keys && ids->size > 32)) {
      if (!rebuild(idx))
        return false;
    } else if (keys && !update_keys(idx, ids))
      return false;
    idx->removals = 0;
    if (all) {
      for (range *r = idx->fixed; r; r = r->next)
        if (!refresh(r, out))
          return false;
      for (size_t i = 0; i < idx->anchors.size; i++)
        for (range *r = (range *)idx->anchors.items[i].value; r; r = r->next)
          if (!refresh(r, out))
            return false;
    } else {
      for (size_t j = 0; j < ids->size; j++) {
        entry e;
        if (lookup(idx, ids->items[j].key, &e) && !near_key(idx, e))
          return false;
      }
      for (size_t j = 0; j < idx->pending.size; j++)
        if (!refresh((range *)idx->pending.items[j].value, out))
          return false;
    }
    ct_map_clear(&idx->pending);
  }
  return true;
}
