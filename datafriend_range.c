#include "datafriend_namespace.h"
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
} DatafriendEntry;
typedef struct DatafriendRange {
  DatafriendWatch watch;
  struct DatafriendRange *next;
  DatafriendIndex *index;
  bool relative;
  uint32_t anchor;
  int32_t from, to;
  DatafriendEntry low, high;
} DatafriendRange;
struct DatafriendIndex {
  DatafriendIndex *next;
  DatafriendQuery *query;
  uint32_t attribute;
  DatafriendEntry *items, *removed;
  size_t count, capacity, removals, removal_capacity;
  DatafriendRange *fixed;
  ContainersMap anchors, pending;
  size_t radius;
  bool radius_dirty, enabled;
};

/* Comparing the integer to the truncated double first preserves every bit
 * of 64-bit order values even when coordinate bounds are supplied as reals. */
static int datafriend_mixed(int64_t i, double d) {
  if (d >= 0x1p63)
    return -1;
  if (d < -0x1p63)
    return 1;
  int64_t j = (int64_t)d;
  if (i != j)
    return i < j ? -1 : 1;
  return ((double)j > d) - ((double)j < d);
}
static int datafriend_range_compare(const void *a, const void *b) {
  const DatafriendEntry *x = a, *y = b;
  int c;
  if (x->real != y->real)
    c = x->real ? -datafriend_mixed(y->value.i, x->value.d) : datafriend_mixed(x->value.i, y->value.d);
  else if (x->real)
    c = (x->value.d > y->value.d) - (x->value.d < y->value.d);
  else
    c = (x->value.i > y->value.i) - (x->value.i < y->value.i);
  return c ? c : (x->id > y->id) - (x->id < y->id);
}
static bool datafriend_bound(DatafriendEntry *e, DatafriendValue v, uint32_t id) {
  e->id = id;
  uint8_t type = datafriend_value_type(v);
  e->real = type == df_number;
  return e->real ? datafriend_value_real(v, &e->value.d) == DF_OK
                 : type == df_integer_value && datafriend_value_int(v, &e->value.i) == DF_OK;
}
static bool datafriend_decode(DatafriendEntry *e, uint32_t id, DatafriendBox *box) {
  if (!box || box->size != 9)
    return false;
  DatafriendValue v = datafriend_box_ref(box);
  e->id = id;
  e->real = box->data[0] == df_number;
  return e->real ? datafriend_value_real(v, &e->value.d) == DF_OK : datafriend_value_int(v, &e->value.i) == DF_OK;
}
static bool datafriend_lookup(const DatafriendIndex *idx, uint32_t id, DatafriendEntry *e) {
  return datafriend_decode(e, id, datafriend_view_box(idx->query->result, datafriend_pair_key(id, idx->attribute)));
}
static size_t datafriend_search(const DatafriendIndex *idx, DatafriendEntry e, bool upper) {
  size_t lo = 0, hi = idx->count;
  while (lo < hi) {
    size_t m = lo + (hi - lo) / 2;
    if (datafriend_range_compare(idx->items + m, &e) < (int)upper)
      lo = m + 1;
    else
      hi = m;
  }
  return lo;
}
static bool datafriend_range_reserve(DatafriendIndex *idx) {
  return datafriend_memory(idx->query->ns,
                   containers_array_reserve(&idx->items, &idx->capacity, idx->count + 1, sizeof(DatafriendEntry)));
}
static bool datafriend_range_rebuild(DatafriendIndex *idx) {
  ContainersMap *facts = &idx->query->result->facts;
  idx->count = 0;
  for (size_t i = 0; i < facts->size; ++i) {
    ContainersPair p = facts->items[i];
    DatafriendEntry e;
    if ((uint32_t)p.key != idx->attribute || !datafriend_decode(&e, p.key >> 32, (DatafriendBox *)p.value))
      continue;
    if (!datafriend_range_reserve(idx))
      return false;
    idx->items[idx->count++] = e;
  }
  if (idx->count > 1)
    qsort(idx->items, idx->count, sizeof(DatafriendEntry), datafriend_range_compare);
  return true;
}
static size_t datafriend_clamp_index(int64_t i, size_t n) {
  return i < 0 ? 0 : (uint64_t)i > n ? n : (size_t)i;
}
static void datafriend_bounds(DatafriendRange *r, size_t *lo, size_t *hi) {
  DatafriendIndex *idx = r->index;
  if (!r->relative) {
    *lo = datafriend_search(idx, r->low, false);
    *hi = datafriend_search(idx, r->high, true);
    return;
  }
  DatafriendEntry e;
  if (!datafriend_lookup(idx, r->anchor, &e)) {
    *lo = *hi = 0;
    return;
  }
  int64_t pos = (int64_t)datafriend_search(idx, e, false);
  *lo = datafriend_clamp_index(pos + r->from, idx->count);
  *hi = datafriend_clamp_index(pos + r->to + 1, idx->count);
}
/* Range results retain the source's immutable boxes. This keeps an explicitly
 * retained result readable after its subscription and source have gone away. */
static bool datafriend_project(DatafriendQuery *q, ContainersMap *out, uint32_t id) {
  DatafriendDatabase *s = q->ns;
  DatafriendCursor column = {0};
  size_t n = q->all ? s->columns.size : q->count;
  for (size_t i = 0; i < n; ++i) {
    if (!q->all && !q->clauses[i].projected)
      continue;
    if (q->all) datafriend_directory_next(&s->columns, &column);
    uint32_t attr = q->all ? (uint32_t)column.key : q->clauses[i].attribute;
    uint64_t key = datafriend_pair_key(id, attr);
    DatafriendBox *box = datafriend_view_box(q->result, key);
    if (!box || containers_map_get(out, key))
      continue;
    if (!datafriend_memory(s, containers_map_put(out, key, (uintptr_t)box)))
      return false;
    datafriend_retain(box);
  }
  return true;
}
static bool datafriend_changes(DatafriendDatabase *s, DatafriendView *v, ContainersMap *a, ContainersMap *b) {
  for (size_t i = 0; i < a->size; ++i) {
    ContainersPair p = a->items[i], *other = containers_map_get(b, p.key);
    if (other && datafriend_box_equal((DatafriendBox *)p.value, (DatafriendBox *)other->value))
      continue;
    if (!datafriend_memory(s, containers_map_put(&v->entities, p.key >> 32, 0) &&
                          containers_map_put(&v->attributes, (uint32_t)p.key, 0)))
      return false;
  }
  return true;
}
static bool datafriend_refresh(DatafriendRange *r, DatafriendWriter *out) {
  DatafriendIndex *idx = r->index;
  DatafriendQuery *q = idx->query;
  DatafriendDatabase *s = q->ns;
  DatafriendView *v = r->watch.result;
  DatafriendEntities *ids = v->ordered;
  size_t lo, hi;
  datafriend_bounds(r, &lo, &hi);
  datafriend_changes_clear(v);
  v->reset = !out;
  v->membership = ids->count != hi - lo;
  bool touched = false;
  for (size_t i = lo; !v->membership && i < hi; ++i) {
    uint32_t id = idx->items[i].id;
    v->membership = id != ids->data[i - lo];
    touched |= containers_map_get(&q->result->entities, id) != NULL;
  }
  if (out && !v->membership && !touched)
    return true;
  if (!datafriend_memory(s, containers_array_reserve(&ids->data, &ids->capacity, hi - lo, sizeof(uint32_t))))
    return false;
  ContainersMap next = {0};
  for (size_t i = lo; i < hi; ++i) {
    ids->data[i - lo] = idx->items[i].id;
    if (!datafriend_project(q, &next, idx->items[i].id))
      goto fail;
  }
  ids->count = hi - lo;
  if (out && (!datafriend_changes(s, v, &v->facts, &next) || !datafriend_changes(s, v, &next, &v->facts)))
    goto fail;
  datafriend_boxes_free(&v->facts);
  v->facts = next;
  if (s->view && v->watching)
    datafriend_union_rebuild(s);
  if (out && (v->membership || v->entities.size)) {
    datafriend_u64(out, r->watch.id);
    return datafriend_memory(s, !out->failed);
  }
  return true;
fail:
  datafriend_boxes_free(&next);
  return false;
}

static void datafriend_clear_index(DatafriendIndex *idx) {
  free(idx->items);
  free(idx->removed);
  containers_map_free(&idx->anchors);
  containers_map_free(&idx->pending);
  *idx = (DatafriendIndex){.next = idx->next, .query = idx->query, .attribute = idx->attribute};
}
void datafriend_ranges_free(DatafriendQuery *q) {
  while (q->indexes) {
    DatafriendIndex *idx = q->indexes;
    q->indexes = idx->next;
    datafriend_clear_index(idx);
    free(idx);
  }
}
DatafriendIndex *datafriend_order(DatafriendView *v, uint32_t attr) {
  if (!v || !v->source || v->scope->poisoned || !attr)
    return NULL;
  DatafriendQuery *q = v->source;
  bool found = q->all;
  for (uint32_t i = 0; i < q->count; i++)
    found |= q->clauses[i].projected && q->clauses[i].attribute == attr;
  if (!found) {
    datafriend_fail(q->ns, "order attribute is not projected");
    return NULL;
  }
  for (DatafriendIndex *idx = q->indexes; idx; idx = idx->next)
    if (idx->attribute == attr)
      return idx;
  DatafriendIndex *idx = DATAFRIEND_CALLOC(1, sizeof(*idx));
  if (!datafriend_memory(q->ns, idx != NULL))
    return NULL;
  idx->query = q;
  idx->attribute = attr;
  idx->next = q->indexes;
  q->indexes = idx;
  return idx;
}
static bool datafriend_active(const DatafriendIndex *idx) { return idx->enabled || idx->fixed || idx->anchors.size; }
DatafriendStatus datafriend_index_enable(DatafriendIndex *idx) {
  if (!idx || idx->query->ns->scope->poisoned || (!datafriend_active(idx) && !datafriend_range_rebuild(idx)))
    return DF_ERROR;
  idx->enabled = true;
  return DF_OK;
}
size_t datafriend_index_count(const DatafriendIndex *idx) {
  return idx && datafriend_active(idx) && !idx->query->ns->scope->poisoned ? idx->count : 0;
}
DatafriendStatus datafriend_index_rank(const DatafriendIndex *idx, uint32_t id, size_t *position) {
  if (!idx || !position || !datafriend_active(idx) || idx->query->ns->scope->poisoned)
    return DF_ERROR;
  DatafriendEntry e;
  if (!datafriend_lookup(idx, id, &e))
    return DF_ABSENT;
  size_t rank = datafriend_search(idx, e, false);
  if (rank >= idx->count || idx->items[rank].id != id)
    return DF_ABSENT;
  *position = rank;
  return DF_OK;
}
DatafriendStatus datafriend_index_at(const DatafriendIndex *idx, int64_t position, uint32_t *entity) {
  if (!idx || !entity || !datafriend_active(idx) || idx->query->ns->scope->poisoned)
    return DF_ERROR;
  if (position < 0)
    position += (int64_t)idx->count;
  if (position < 0 || (uint64_t)position >= idx->count)
    return DF_ABSENT;
  *entity = idx->items[position].id;
  return DF_OK;
}
static size_t datafriend_radius(const DatafriendRange *r) {
  size_t left = r->from < 0 ? (size_t)-(int64_t)r->from : 0;
  size_t right = r->to > 0 ? (size_t)r->to : 0;
  return left > right ? left : right;
}
static DatafriendWatch *datafriend_range_subscribe(DatafriendIndex *idx, DatafriendRange spec, DatafriendClosure cb) {
  DatafriendQuery *q = idx->query;
  DatafriendDatabase *s = q->ns;
  if (!datafriend_healthy(s) || !s->next_view)
    return NULL;
  DatafriendRange *r = DATAFRIEND_MALLOC(sizeof(*r));
  if (!datafriend_memory(s, r != NULL))
    return NULL;
  *r = spec;
  r->index = idx;
  DatafriendView *v = r->watch.result = datafriend_view_new(s->scope);
  if (!datafriend_memory(s, v && (v->ordered = DATAFRIEND_CALLOC(1, sizeof(DatafriendEntities)))) ||
      (!datafriend_active(idx) && !datafriend_range_rebuild(idx)) || !datafriend_refresh(r, NULL))
    goto fail;
  if (r->relative) {
    ContainersPair *p = containers_map_get(&idx->anchors, r->anchor);
    r->next = p ? (DatafriendRange *)p->value : NULL;
    if (!datafriend_memory(s, containers_map_put(&idx->anchors, r->anchor, (uintptr_t)r)))
      goto fail;
    if (datafriend_radius(r) >= idx->radius) {
      idx->radius = datafriend_radius(r);
      idx->radius_dirty = false;
    }
  } else {
    r->next = idx->fixed;
    idx->fixed = r;
  }
  ++q->owners;
  r->watch.id = s->next_view++;
  return datafriend_watch_register(s, &r->watch, cb);
fail:
  datafriend_view_release(v);
  free(r);
  if (!datafriend_active(idx))
    datafriend_clear_index(idx);
  return NULL;
}
static bool datafriend_numeric_bounds(DatafriendIndex *idx, DatafriendValue low, DatafriendValue high, DatafriendEntry *a, DatafriendEntry *b) {
  if (!datafriend_bound(a, low, 0) || !datafriend_bound(b, high, UINT32_MAX) || datafriend_range_compare(a, b) > 0)
    return datafriend_fail(idx->query->ns, "invalid numeric range");
  return true;
}
DatafriendWatch *datafriend_watch_range(DatafriendIndex *idx, DatafriendValue low, DatafriendValue high, DatafriendClosure cb) {
  DatafriendRange r = {0};
  if (!idx || !datafriend_numeric_bounds(idx, low, high, &r.low, &r.high))
    return NULL;
  return datafriend_range_subscribe(idx, r, cb);
}

/* The source has not changed, so only the two edges can gain or lose
 * projected facts. Reserve change tracking before releasing any boxes. */
static void datafriend_drop_row(DatafriendView *v, DatafriendQuery *q, uint32_t id) {
  DatafriendCursor column = {0};
  size_t fields = q->all ? q->ns->columns.size : q->count;
  for (size_t i = 0; i < fields; ++i) {
    if (q->all) datafriend_directory_next(&q->ns->columns, &column);
    uint32_t a = q->all ? (uint32_t)column.key : q->clauses[i].attribute;
    uint64_t key = datafriend_pair_key(id, a);
    DatafriendBox *box = datafriend_view_box(v, key);
    if (box) {
      containers_map_erase(&v->facts, key);
      datafriend_release(box);
      containers_map_put(&v->attributes, a, 0);
    }
  }
  containers_map_put(&v->entities, id, 0);
}

/* Consecutive slices of the same index have at most one common interval.
 * Skip it in both directions. Only the packed IDs may need a memmove. */
static bool datafriend_move_window(DatafriendRange *r, size_t old, size_t lo, size_t hi) {
  DatafriendIndex *idx = r->index;
  DatafriendQuery *q = idx->query;
  DatafriendDatabase *s = q->ns;
  DatafriendView *v = r->watch.result;
  DatafriendEntities *ids = v->ordered;
  size_t end = old + ids->count;
  size_t first = old > lo ? old : lo, last = end < hi ? end : hi;
  size_t kept = first < last ? last - first : 0;
  size_t leaving = ids->count - kept, entering = hi - lo - kept;
  size_t fields = q->all ? s->columns.size : q->count;
  if (!datafriend_memory(s, containers_map_reserve(&v->entities, leaving + entering) &&
                        containers_map_reserve(&v->attributes, fields)))
    return false;

  /* Appends leave all old facts intact until allocation succeeds. */
  size_t before = v->facts.size;
  for (size_t i = lo; i < hi;) {
    if (kept && i == first)
      i = last;
    else if (!datafriend_project(q, &v->facts, idx->items[i++].id))
      goto undo;
  }
  if (!datafriend_memory(s, containers_array_reserve(&ids->data, &ids->capacity, hi - lo, sizeof(*ids->data))))
    goto undo;

  datafriend_changes_clear(v);
  v->membership = true;
  for (size_t j = before; j < v->facts.size; ++j) {
    uint64_t key = v->facts.items[j].key;
    containers_map_put(&v->entities, key >> 32, 0);
    containers_map_put(&v->attributes, (uint32_t)key, 0);
  }
  for (size_t i = old; i < end;) {
    if (kept && i == first)
      i = last;
    else
      datafriend_drop_row(v, q, idx->items[i++].id);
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
    ContainersPair pair = v->facts.items[v->facts.size - 1];
    containers_map_erase(&v->facts, pair.key);
    datafriend_release((DatafriendBox *)pair.value);
  }
  return false;
}

DatafriendStatus datafriend_range_set(DatafriendWatch *w, DatafriendValue low, DatafriendValue high) {
  if (!w || !w->result || !w->result->ordered)
    return DF_ERROR;
  DatafriendRange *r = (DatafriendRange *)w;
  DatafriendIndex *idx = r->index;
  DatafriendDatabase *s = idx->query->ns;
  DatafriendEntry a, b;
  if (r->relative) {
    datafriend_fail(s, "cannot move a relative range");
    return DF_ERROR;
  }
  if (!datafriend_healthy(s) || !datafriend_numeric_bounds(idx, low, high, &a, &b))
    return DF_ERROR;
  if (!datafriend_range_compare(&a, &r->low) && !datafriend_range_compare(&b, &r->high))
    return DF_OK;

  /* Edits outside the range may have shifted its rank since the last call. */
  size_t old = datafriend_search(idx, r->low, false), count = w->result->ordered->count;
  size_t lo = datafriend_search(idx, a, false), hi = datafriend_search(idx, b, true);
  bool changed = hi - lo != count || (count && old != lo);
  if (changed && !datafriend_move_window(r, old, lo, hi))
    return DF_ERROR;
  if (changed && s->view)
    datafriend_union_rebuild(s);
  /* Even a silent move changes which future insertions affect this watch. */
  r->low = a;
  r->high = b;
  if (changed && w->callback.call) {
    /* Normal single-watch publication. The callback may remove this range. */
    uint8_t message[12] = {0, 0, 0, 1};
    datafriend_store64(message + 4, w->id);
    datafriend_notify(s, datafriend_span(message, sizeof(message)));
  }
  return DF_OK;
}
DatafriendWatch *datafriend_watch_relative(DatafriendIndex *idx, uint32_t anchor, int32_t low, int32_t high,
                            DatafriendClosure cb) {
  if (!idx)
    return NULL;
  if (low > high) {
    datafriend_fail(idx->query->ns, "reversed relative range");
    return NULL;
  }
  return datafriend_range_subscribe(idx, (DatafriendRange){.relative = true, .anchor = anchor, .from = low, .to = high}, cb);
}
DatafriendQuery *datafriend_range_source(DatafriendWatch *w) { return ((DatafriendRange *)w)->index->query; }
void datafriend_range_remove(DatafriendWatch *w) {
  DatafriendRange *r = (DatafriendRange *)w;
  DatafriendIndex *idx = r->index;
  DatafriendQuery *q = idx->query;
  ContainersPair *p = r->relative ? containers_map_get(&idx->anchors, r->anchor) : NULL;
  DatafriendRange *head = p ? (DatafriendRange *)p->value : idx->fixed;
  DatafriendRange **link = &head;
  while (*link != r)
    link = &(*link)->next;
  *link = r->next;
  if (r->relative && datafriend_radius(r) == idx->radius)
    idx->radius_dirty = true;
  if (!p)
    idx->fixed = head;
  else if (head)
    p->value = (uintptr_t)head;
  else
    containers_map_erase(&idx->anchors, r->anchor);
  if (!datafriend_active(idx))
    datafriend_clear_index(idx);
  datafriend_query_release(q->ns, q);
}

/* Capture old keys while query evaluation still owns the old boxes. Insert
 * only the final keys once all projected facts for the edit have settled. */
bool datafriend_ranges_record(DatafriendQuery *q, uint64_t key, DatafriendBox *old) {
  if (!old)
    return true;
  for (DatafriendIndex *idx = q->indexes; idx; idx = idx->next) {
    DatafriendEntry e;
    if (!datafriend_active(idx) || idx->attribute != (uint32_t)key || !datafriend_decode(&e, key >> 32, old))
      continue;
    if (!datafriend_memory(q->ns, containers_array_reserve(&idx->removed, &idx->removal_capacity,
                                              idx->removals + 1, sizeof(DatafriendEntry))))
      return false;
    idx->removed[idx->removals++] = e;
  }
  return true;
}
static bool datafriend_schedule(DatafriendIndex *idx, DatafriendRange *r) {
  return datafriend_memory(idx->query->ns, containers_map_put(&idx->pending, r->watch.id, (uintptr_t)r));
}
/* A changed entity can only affect anchors within the largest watched
 * offset of its old or new position. Deduplicate candidates across a batch. */
static bool datafriend_near_key(DatafriendIndex *idx, DatafriendEntry e) {
  for (DatafriendRange *r = idx->fixed; r; r = r->next)
    if (datafriend_range_compare(&r->low, &e) <= 0 && datafriend_range_compare(&r->high, &e) >= 0 && !datafriend_schedule(idx, r))
      return false;
  if (!idx->anchors.size)
    return true;
  size_t pos = datafriend_search(idx, e, false);
  size_t lo = pos > idx->radius ? pos - idx->radius : 0;
  size_t hi = datafriend_clamp_index((int64_t)pos + idx->radius + 1, idx->count);
  for (size_t i = lo; i < hi; i++) {
    ContainersPair *p = containers_map_get(&idx->anchors, idx->items[i].id);
    for (DatafriendRange *r = p ? (DatafriendRange *)p->value : NULL; r; r = r->next)
      if (!datafriend_schedule(idx, r))
        return false;
  }
  return true;
}
static bool datafriend_update_keys(DatafriendIndex *idx, ContainersMap *ids) {
  for (size_t i = 0; i < idx->removals; i++) {
    DatafriendEntry e = idx->removed[i];
    size_t j = datafriend_search(idx, e, false);
    if (j == idx->count || datafriend_range_compare(&e, idx->items + j))
      continue;
    --idx->count;
    memmove(idx->items + j, idx->items + j + 1, (idx->count - j) * sizeof(DatafriendEntry));
  }
  for (size_t i = 0; i < ids->size; i++) {
    DatafriendEntry e;
    if (!datafriend_lookup(idx, ids->items[i].key, &e))
      continue;
    size_t j = datafriend_search(idx, e, false);
    if (j < idx->count && !datafriend_range_compare(&e, idx->items + j))
      continue;
    if (!datafriend_range_reserve(idx))
      return false;
    memmove(idx->items + j + 1, idx->items + j, (idx->count - j) * sizeof(DatafriendEntry));
    idx->items[j] = e;
    ++idx->count;
  }
  return true;
}
bool datafriend_ranges_update(DatafriendQuery *q, DatafriendWriter *out) {
  ContainersMap *ids = &q->result->entities;
  for (DatafriendIndex *idx = q->indexes; idx; idx = idx->next) {
    if (!datafriend_active(idx))
      continue;
    /* Recompute once per batch of removals, never once per watch during teardown. */
    if (idx->radius_dirty) {
      idx->radius = 0;
      for (size_t i = 0; i < idx->anchors.size; i++)
        for (DatafriendRange *r = (DatafriendRange *)idx->anchors.items[i].value; r; r = r->next)
          if (datafriend_radius(r) > idx->radius)
            idx->radius = datafriend_radius(r);
      idx->radius_dirty = false;
    }
    bool keys = containers_map_get(&q->result->attributes, idx->attribute) != NULL;
    bool all = !out || ids->size > 32 || (idx->radius > 32 && ids->size > 1);
    if (!all)
      for (size_t j = 0; j < idx->removals; ++j)
        if (!datafriend_near_key(idx, idx->removed[j]))
          return false;
    if (!out || (keys && ids->size > 32)) {
      if (!datafriend_range_rebuild(idx))
        return false;
    } else if (keys && !datafriend_update_keys(idx, ids))
      return false;
    idx->removals = 0;
    if (all) {
      for (DatafriendRange *r = idx->fixed; r; r = r->next)
        if (!datafriend_refresh(r, out))
          return false;
      for (size_t i = 0; i < idx->anchors.size; i++)
        for (DatafriendRange *r = (DatafriendRange *)idx->anchors.items[i].value; r; r = r->next)
          if (!datafriend_refresh(r, out))
            return false;
    } else {
      for (size_t j = 0; j < ids->size; j++) {
        DatafriendEntry e;
        if (datafriend_lookup(idx, ids->items[j].key, &e) && !datafriend_near_key(idx, e))
          return false;
      }
      for (size_t j = 0; j < idx->pending.size; j++)
        if (!datafriend_refresh((DatafriendRange *)idx->pending.items[j].value, out))
          return false;
    }
    containers_map_clear(&idx->pending);
  }
  return true;
}
