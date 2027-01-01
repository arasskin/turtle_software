#include "datafriend_namespace.h"
#include "datafriend_core.h"
static bool datafriend_valid(DatafriendView *v, DatafriendBuffer *out) {
  *out = (DatafriendBuffer){0};
  if (!v || v->scope->poisoned) {
    datafriend_error(out, "Datafriend recovery failed or result closed");
    return false;
  }
  return true;
}
void *datafriend_result(void *handle, uint64_t id, DatafriendBuffer *out) {
  DatafriendDatabase *s = handle;
  *out = (DatafriendBuffer){0};
  if (!s || !datafriend_healthy(s)) {
    datafriend_error(out, "closed or poisoned engine");
    return NULL;
  }
  ContainersPair *p = containers_map_get(&s->views, id);
  if (!p) {
    datafriend_error(out, "unknown view");
    return NULL;
  }
  DatafriendView *v = ((DatafriendQuery *)p->value)->result;
  datafriend_view_retain(v);
  return v;
}
void datafriend_view_keep(void *p) { datafriend_view_retain(p); }
void datafriend_result_release(void *p) { datafriend_view_release(p); }
int datafriend_result_same(void *a, void *b) { return a == b; }
int datafriend_view_valid(void *p) {
  DatafriendView *v = p;
  return v && !v->scope->poisoned;
}
size_t datafriend_view_size(void *p) { return ((DatafriendView *)p)->facts.size; }
void *datafriend_view_empty(const uint8_t *name, size_t size) {
  if (size > 1024 || (!name && size))
    return NULL;
  DatafriendDatabaseInfo *s = DATAFRIEND_CALLOC(1, sizeof(*s) + size + 1);
  if (!s)
    return NULL;
  s->refs = 1;
  s->name_size = size;
  if (size)
    memcpy(s->name, name, size);
  DatafriendView *v = datafriend_view_new(s);
  datafriend_database_info_release(s);
  return v;
}
void datafriend_view_database(void *p, const uint8_t **bytes, size_t *size) {
  DatafriendDatabaseInfo *s = ((DatafriendView *)p)->scope;
  *bytes = (const uint8_t *)s->name;
  *size = s->name_size;
}
void *datafriend_view_box(void *p, uint64_t key) {
  ContainersPair *entry = containers_map_get(&((DatafriendView *)p)->facts, key);
  return entry ? (void *)entry->value : NULL;
}
void *datafriend_view_at(void *p, size_t index, uint64_t *key) {
  DatafriendView *v = p;
  if (index >= v->facts.size)
    return NULL;
  ContainersPair pair = v->facts.items[index];
  *key = pair.key;
  return (void *)pair.value;
}
void datafriend_box_keep(void *p) { datafriend_retain(p); }
void datafriend_box_drop(void *p) { datafriend_release(p); }
void datafriend_box_value(void *p, const uint8_t **bytes, size_t *size, uint64_t *hash) {
  DatafriendBox *v = p;
  *bytes = datafriend_box_data(v);
  *size = v->size;
  *hash = v->hash;
}
#ifdef DATAFRIEND_TESTING
void datafriend_test_poison_view(void *p) { ((DatafriendView *)p)->scope->poisoned = true; }
#endif
int datafriend_result_info(void *p, DatafriendBuffer *out) {
  DatafriendView *v = p;
  if (!datafriend_valid(v, out))
    return 1;
  DatafriendWriter w = {0};
  datafriend_u64(&w, v->facts.size);
  return datafriend_reply(&w, out);
}
int datafriend_result_list(void *p, DatafriendBuffer *out) {
  DatafriendView *v = p;
  if (!datafriend_valid(v, out))
    return 1;
  DatafriendWriter w = {0};
  DatafriendDatabase dummy = {0};
  datafriend_view_encode(&dummy, v, &w);
  return datafriend_reply(&w, out);
}
int datafriend_result_changes(void *p, DatafriendBuffer *out) {
  DatafriendView *v = p;
  if (!datafriend_valid(v, out))
    return 1;
  DatafriendWriter w = {0};
  datafriend_u8(&w, v->reset);
  datafriend_u8(&w, v->membership);
  datafriend_u32(&w, (uint32_t)v->entities.size);
  for (size_t i = 0; i < v->entities.size; ++i)
    datafriend_u32(&w, (uint32_t)v->entities.items[i].key);
  datafriend_u32(&w, (uint32_t)v->attributes.size);
  for (size_t i = 0; i < v->attributes.size; ++i)
    datafriend_u32(&w, (uint32_t)v->attributes.items[i].key);
  return datafriend_reply(&w, out);
}
int datafriend_result_value(void *p, uint32_t entity, uint32_t attribute, DatafriendBuffer *out) {
  *out = (DatafriendBuffer){0};
  if (!datafriend_view_valid(p))
    return -1;
  DatafriendBox *v = datafriend_view_box(p, datafriend_pair_key(entity, attribute));
  if (!v)
    return 1;
  out->data = datafriend_box_data(v);
  out->size = v->size;
  return 0;
}
int64_t datafriend_result_find(void *p, uint32_t attribute, const uint8_t *bytes, size_t size) {
  if (!datafriend_view_valid(p) || (!bytes && size))
    return -2;
  DatafriendView *v = p;
  for (size_t i = 0; i < v->facts.size; ++i) {
    ContainersPair pair = v->facts.items[i];
    if ((uint32_t)pair.key == attribute &&
        datafriend_equal(datafriend_box_bytes((DatafriendBox *)pair.value), datafriend_span(bytes, size)))
      return (int64_t)(pair.key >> 32);
  }
  return -1;
}
int64_t datafriend_result_count_value(void *p, uint32_t attribute, const uint8_t *bytes, size_t size) {
  if (!datafriend_view_valid(p) || (!bytes && size))
    return -1;
  DatafriendView *v = p;
  int64_t n = 0;
  for (size_t i = 0; i < v->facts.size; ++i) {
    ContainersPair pair = v->facts.items[i];
    if ((uint32_t)pair.key == attribute &&
        datafriend_equal(datafriend_box_bytes((DatafriendBox *)pair.value), datafriend_span(bytes, size)))
      ++n;
  }
  return n;
}
int datafriend_result_attributes(void *p, uint32_t entity, DatafriendBuffer *out) {
  DatafriendView *v = p;
  if (!datafriend_valid(v, out))
    return 1;
  DatafriendWriter w = {0};
  uint32_t n = 0;
  for (size_t i = 0; i < v->facts.size; ++i)
    if (v->facts.items[i].key >> 32 == entity)
      ++n;
  datafriend_u32(&w, n);
  for (size_t i = 0; i < v->facts.size; ++i)
    if (v->facts.items[i].key >> 32 == entity)
      datafriend_u32(&w, (uint32_t)v->facts.items[i].key);
  return datafriend_reply(&w, out);
}
typedef struct DatafriendSortKey {
  uint32_t id;
  bool missing[2];
  int64_t value[2];
} DatafriendSortKey;
static int datafriend_compare_keys(const void *a, const void *b) {
  const DatafriendSortKey *x = a, *y = b;
  for (unsigned i = 0; i < 2; ++i) {
    if (x->missing[i] != y->missing[i])
      return x->missing[i] ? 1 : -1;
    if (x->value[i] != y->value[i])
      return x->value[i] > y->value[i] ? 1 : -1;
  }
  return (x->id > y->id) - (x->id < y->id);
}
static int datafriend_compare_ids(const void *a, const void *b) {
  const DatafriendSortKey *x = a, *y = b;
  return (x->id > y->id) - (x->id < y->id);
}
bool datafriend_view_changes(const DatafriendView *v, DatafriendChanges *out) {
  if (!out)
    return false;
  *out = (DatafriendChanges){0};
  if (!v || v->scope->poisoned)
    return false;
  out->view = v;
  out->reset = v->reset;
  out->membership = v->membership;
  return true;
}
static bool datafriend_next_change(const ContainersMap *map, size_t *index, uint32_t *id) {
  if (!id || *index >= map->size)
    return false;
  *id = (uint32_t)map->items[(*index)++].key;
  return true;
}
bool datafriend_changes_next_entity(DatafriendChanges *it, uint32_t *entity) {
  return it && it->view && !it->reset &&
         datafriend_next_change(&it->view->entities, &it->entity_index, entity);
}
bool datafriend_changes_next_attribute(DatafriendChanges *it, uint32_t *attribute) {
  return it && it->view && !it->reset &&
         datafriend_next_change(&it->view->attributes, &it->attribute_index, attribute);
}
bool datafriend_view_single_change(DatafriendView *v, uint32_t attribute, uint32_t *entity) {
  if (!v || !entity || v->scope->poisoned || v->reset || v->membership ||
      v->entities.size != 1 || v->attributes.size != 1 || v->attributes.items[0].key != attribute)
    return false;
  *entity = (uint32_t)v->entities.items[0].key;
  return true;
}
bool datafriend_view_order_changed(DatafriendView *v, uint32_t order, uint32_t secondary) {
  return !v || v->scope->poisoned || v->reset || v->membership ||
         (order && containers_map_get(&v->attributes, order)) ||
         (secondary && containers_map_get(&v->attributes, secondary));
}
DatafriendStatus datafriend_range_ids(DatafriendView *v, const uint32_t **ids, size_t *count) {
  if (!datafriend_view_valid(v) || !v->ordered || !ids || !count)
    return DF_ERROR;
  *ids = v->ordered->data;
  *count = v->ordered->count;
  return DF_OK;
}
DatafriendStatus datafriend_view_entities(DatafriendView *v, uint32_t order, uint32_t secondary, DatafriendEntities *out) {
  out->count = 0;
  if (!v || v->scope->poisoned)
    return DF_ERROR;
  if (v->ordered && !order && !secondary) {
    size_t n = v->ordered->count;
    if (!containers_array_reserve(&out->data, &out->capacity, n, sizeof(*out->data)))
      return DF_ERROR;
    if (n)
      memcpy(out->data, v->ordered->data, n * sizeof(*out->data));
    out->count = n;
    return DF_OK;
  }
  if (!containers_array_reserve(&out->scratch, &out->scratch_capacity, v->facts.size, sizeof(DatafriendSortKey)))
    return DF_ERROR;
  DatafriendSortKey *keys = out->scratch;
  for (size_t i = 0; i < v->facts.size; ++i)
    keys[i] = (DatafriendSortKey){(uint32_t)(v->facts.items[i].key >> 32), {false, false}, {0, 0}};
  if (v->facts.size > 1)
    qsort(keys, v->facts.size, sizeof(*keys), datafriend_compare_ids);
  size_t count = 0;
  for (size_t i = 0; i < v->facts.size; ++i)
    if (!count || keys[i].id != keys[count - 1].id)
      keys[count++] = keys[i];
  uint32_t attributes[] = {order, secondary};
  for (size_t i = 0; i < count; ++i) {
    for (unsigned j = 0; j < 2; ++j) {
      if (!attributes[j])
        continue;
      DatafriendBox *box = datafriend_view_box(v, datafriend_pair_key(keys[i].id, attributes[j]));
      if (!box) {
        keys[i].missing[j] = true;
        continue;
      }
      if (box->size != 9 || box->data[0] != 3)
        return DF_ERROR;
      uint64_t bits = datafriend_integer(datafriend_span(box->data + 1, 8));
      memcpy(&keys[i].value[j], &bits, 8);
    }
  }
  if ((order || secondary) && count > 1)
    qsort(keys, count, sizeof(*keys), datafriend_compare_keys);
  if (!containers_array_reserve(&out->data, &out->capacity, count, sizeof(*out->data)))
    return DF_ERROR;
  for (size_t i = 0; i < count; ++i)
    out->data[i] = keys[i].id;
  out->count = count;
  return DF_OK;
}
void datafriend_entities_free(DatafriendEntities *e) {
  free(e->data);
  free(e->scratch);
  memset(e, 0, sizeof(*e));
}
int datafriend_result_entities(void *p, uint32_t order, uint32_t secondary, DatafriendBuffer *out) {
  if (!datafriend_valid(p, out))
    return 1;
  DatafriendEntities e = {0};
  if (datafriend_view_entities(p, order, secondary, &e) != DF_OK) {
    datafriend_entities_free(&e);
    datafriend_error(out, "invalid ordering or out of memory");
    return 1;
  }
  out->data = (uint8_t *)e.data;
  out->size = e.count * sizeof(uint32_t);
  e.data = NULL;
  datafriend_entities_free(&e);
  return 0;
}
