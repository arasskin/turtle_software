#include "datafriend_web_namespace.h"
#include "datafriend_web_core.h"
static bool datafriend_web_valid(DatafriendWebView *v, DatafriendWebBuffer *out) {
  *out = (DatafriendWebBuffer){0};
  if (!v || v->scope->poisoned) {
    datafriend_web_error(out, "Datafriend recovery failed or result closed");
    return false;
  }
  return true;
}
void *datafriend_web_result(void *handle, uint64_t id, DatafriendWebBuffer *out) {
  DatafriendWebDatabase *s = handle;
  *out = (DatafriendWebBuffer){0};
  if (!s || !datafriend_web_healthy(s)) {
    datafriend_web_error(out, "closed or poisoned engine");
    return NULL;
  }
  ContainersPair *p = containers_map_get(&s->views, id);
  if (!p) {
    datafriend_web_error(out, "unknown view");
    return NULL;
  }
  DatafriendWebView *v = ((DatafriendWebQuery *)p->value)->result;
  datafriend_web_view_retain(v);
  return v;
}
void datafriend_web_view_keep(void *p) { datafriend_web_view_retain(p); }
void datafriend_web_result_release(void *p) { datafriend_web_view_release(p); }
int datafriend_web_result_same(void *a, void *b) { return a == b; }
int datafriend_web_view_valid(void *p) {
  DatafriendWebView *v = p;
  return v && !v->scope->poisoned;
}
size_t datafriend_web_view_size(void *p) { return ((DatafriendWebView *)p)->facts.size; }
void *datafriend_web_view_empty(const uint8_t *name, size_t size) {
  if (size > 1024 || (!name && size))
    return NULL;
  DatafriendWebScope *s = DATAFRIEND_WEB_CALLOC(1, sizeof(*s) + size + 1);
  if (!s)
    return NULL;
  s->refs = 1;
  s->name_size = size;
  if (size)
    memcpy(s->name, name, size);
  DatafriendWebView *v = datafriend_web_view_new(s);
  datafriend_web_scope_release(s);
  return v;
}
void datafriend_web_view_database(void *p, const uint8_t **bytes, size_t *size) {
  DatafriendWebScope *s = ((DatafriendWebView *)p)->scope;
  *bytes = (const uint8_t *)s->name;
  *size = s->name_size;
}
void *datafriend_web_view_box(void *p, uint64_t key) {
  ContainersPair *entry = containers_map_get(&((DatafriendWebView *)p)->facts, key);
  return entry ? (void *)entry->value : NULL;
}
void *datafriend_web_view_at(void *p, size_t index, uint64_t *key) {
  DatafriendWebView *v = p;
  if (index >= v->facts.size)
    return NULL;
  ContainersPair pair = v->facts.items[index];
  *key = pair.key;
  return (void *)pair.value;
}
void datafriend_web_box_keep(void *p) { datafriend_web_retain(p); }
void datafriend_web_box_drop(void *p) { datafriend_web_release(p); }
void datafriend_web_box_value(void *p, const uint8_t **bytes, size_t *size, uint64_t *hash) {
  DatafriendWebBox *v = p;
  *bytes = v->data;
  *size = v->size;
  *hash = v->hash;
}
#ifdef DATAFRIEND_TESTING
void datafriend_web_test_poison_view(void *p) { ((DatafriendWebView *)p)->scope->poisoned = true; }
#endif
int datafriend_web_result_info(void *p, DatafriendWebBuffer *out) {
  DatafriendWebView *v = p;
  if (!datafriend_web_valid(v, out))
    return 1;
  DatafriendWebWriter w = {0};
  datafriend_web_u64(&w, v->facts.size);
  return datafriend_web_reply(&w, out);
}
int datafriend_web_result_list(void *p, DatafriendWebBuffer *out) {
  DatafriendWebView *v = p;
  if (!datafriend_web_valid(v, out))
    return 1;
  DatafriendWebWriter w = {0};
  DatafriendWebDatabase dummy = {0};
  datafriend_web_view_encode(&dummy, v, &w);
  return datafriend_web_reply(&w, out);
}
int datafriend_web_result_changes(void *p, DatafriendWebBuffer *out) {
  DatafriendWebView *v = p;
  if (!datafriend_web_valid(v, out))
    return 1;
  DatafriendWebWriter w = {0};
  datafriend_web_u8(&w, v->reset);
  datafriend_web_u8(&w, v->membership);
  datafriend_web_u32(&w, (uint32_t)v->entities.size);
  for (size_t i = 0; i < v->entities.size; ++i)
    datafriend_web_u32(&w, (uint32_t)v->entities.items[i].key);
  datafriend_web_u32(&w, (uint32_t)v->attributes.size);
  for (size_t i = 0; i < v->attributes.size; ++i)
    datafriend_web_blob(&w, datafriend_web_text(datafriend_web_attribute_name((uint32_t)v->attributes.items[i].key)));
  return datafriend_web_reply(&w, out);
}
uint32_t datafriend_web_result_attribute(void *p, const uint8_t *name, size_t size) {
  (void)p;
  if (!name && size)
    return 0;
  return datafriend_web_attribute_id(name, size);
}
int datafriend_web_result_value(void *p, uint32_t entity, uint32_t attribute, DatafriendWebBuffer *out) {
  *out = (DatafriendWebBuffer){0};
  if (!datafriend_web_view_valid(p))
    return -1;
  DatafriendWebBox *v = datafriend_web_view_box(p, datafriend_web_pair_key(entity, attribute));
  if (!v)
    return 1;
  out->data = v->data;
  out->size = v->size;
  return 0;
}
int64_t datafriend_web_result_find(void *p, uint32_t attribute, const uint8_t *bytes, size_t size) {
  if (!datafriend_web_view_valid(p) || (!bytes && size))
    return -2;
  DatafriendWebView *v = p;
  for (size_t i = 0; i < v->facts.size; ++i) {
    ContainersPair pair = v->facts.items[i];
    if ((uint32_t)pair.key == attribute &&
        datafriend_web_equal(datafriend_web_box_bytes((DatafriendWebBox *)pair.value), datafriend_web_span(bytes, size)))
      return (int64_t)(pair.key >> 32);
  }
  return -1;
}
int64_t datafriend_web_result_count_value(void *p, uint32_t attribute, const uint8_t *bytes, size_t size) {
  if (!datafriend_web_view_valid(p) || (!bytes && size))
    return -1;
  DatafriendWebView *v = p;
  int64_t n = 0;
  for (size_t i = 0; i < v->facts.size; ++i) {
    ContainersPair pair = v->facts.items[i];
    if ((uint32_t)pair.key == attribute &&
        datafriend_web_equal(datafriend_web_box_bytes((DatafriendWebBox *)pair.value), datafriend_web_span(bytes, size)))
      ++n;
  }
  return n;
}
int datafriend_web_result_attributes(void *p, uint32_t entity, DatafriendWebBuffer *out) {
  DatafriendWebView *v = p;
  if (!datafriend_web_valid(v, out))
    return 1;
  DatafriendWebWriter w = {0};
  uint32_t n = 0;
  for (size_t i = 0; i < v->facts.size; ++i)
    if (v->facts.items[i].key >> 32 == entity)
      ++n;
  datafriend_web_u32(&w, n);
  for (size_t i = 0; i < v->facts.size; ++i)
    if (v->facts.items[i].key >> 32 == entity)
      datafriend_web_blob(&w, datafriend_web_text(datafriend_web_attribute_name((uint32_t)v->facts.items[i].key)));
  return datafriend_web_reply(&w, out);
}
typedef struct DatafriendWebSortKey {
  uint32_t id;
  bool missing[2];
  int64_t value[2];
} DatafriendWebSortKey;
static int datafriend_web_compare_keys(const void *a, const void *b) {
  const DatafriendWebSortKey *x = a, *y = b;
  for (unsigned i = 0; i < 2; ++i) {
    if (x->missing[i] != y->missing[i])
      return x->missing[i] ? 1 : -1;
    if (x->value[i] != y->value[i])
      return x->value[i] > y->value[i] ? 1 : -1;
  }
  return (x->id > y->id) - (x->id < y->id);
}
static int datafriend_web_compare_ids(const void *a, const void *b) {
  const DatafriendWebSortKey *x = a, *y = b;
  return (x->id > y->id) - (x->id < y->id);
}
DatafriendWebStatus datafriend_web_view_entities(DatafriendWebView *v, uint32_t order, uint32_t secondary, DatafriendWebEntities *out) {
  out->count = 0;
  if (!v || v->scope->poisoned || (order && !datafriend_web_attribute_name(order)) ||
      (secondary && !datafriend_web_attribute_name(secondary)))
    return DF_ERROR;
  if (!containers_array_reserve(&out->scratch, &out->scratch_capacity, v->facts.size, sizeof(DatafriendWebSortKey)))
    return DF_ERROR;
  DatafriendWebSortKey *keys = out->scratch;
  for (size_t i = 0; i < v->facts.size; ++i)
    keys[i] = (DatafriendWebSortKey){(uint32_t)(v->facts.items[i].key >> 32), {false, false}, {0, 0}};
  if (v->facts.size > 1)
    qsort(keys, v->facts.size, sizeof(*keys), datafriend_web_compare_ids);
  size_t count = 0;
  for (size_t i = 0; i < v->facts.size; ++i)
    if (!count || keys[i].id != keys[count - 1].id)
      keys[count++] = keys[i];
  uint32_t attributes[] = {order, secondary};
  for (size_t i = 0; i < count; ++i) {
    for (unsigned j = 0; j < 2; ++j) {
      if (!attributes[j])
        continue;
      DatafriendWebBox *box = datafriend_web_view_box(v, datafriend_web_pair_key(keys[i].id, attributes[j]));
      if (!box) {
        keys[i].missing[j] = true;
        continue;
      }
      if (box->size != 9 || box->data[0] != 3)
        return DF_ERROR;
      uint64_t bits = datafriend_web_integer(datafriend_web_span(box->data + 1, 8));
      memcpy(&keys[i].value[j], &bits, 8);
    }
  }
  if ((order || secondary) && count > 1)
    qsort(keys, count, sizeof(*keys), datafriend_web_compare_keys);
  if (!containers_array_reserve(&out->data, &out->capacity, count, sizeof(*out->data)))
    return DF_ERROR;
  for (size_t i = 0; i < count; ++i)
    out->data[i] = keys[i].id;
  out->count = count;
  return DF_OK;
}
void datafriend_web_entities_free(DatafriendWebEntities *e) {
  free(e->data);
  free(e->scratch);
  memset(e, 0, sizeof(*e));
}
int datafriend_web_result_entities(void *p, uint32_t order, uint32_t secondary, DatafriendWebBuffer *out) {
  if (!datafriend_web_valid(p, out))
    return 1;
  DatafriendWebEntities e = {0};
  if (datafriend_web_view_entities(p, order, secondary, &e) != DF_OK) {
    datafriend_web_entities_free(&e);
    datafriend_web_error(out, "invalid ordering or out of memory");
    return 1;
  }
  out->data = (uint8_t *)e.data;
  out->size = e.count * sizeof(uint32_t);
  e.data = NULL;
  datafriend_web_entities_free(&e);
  return 0;
}
