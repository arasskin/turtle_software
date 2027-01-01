#include "datafriend_web_namespace.h"
#include <math.h>

bool datafriend_web_encode_value(DatafriendWebWriter *w, DatafriendWebValue v) {
  size_t start = w->size;
  if ((v.size && !v.data) || v.size > 65527)
    return false;
  if (!v.tag)
    datafriend_web_append(w, v.data, v.size);
  else {
    datafriend_web_u8(w, v.tag);
    switch (v.tag) {
    case 1:
      if (v.bits > 1)
        return false;
      datafriend_web_u8(w, (uint8_t)v.bits);
      break;
    case 2:
    case 5:
      datafriend_web_blob(w, datafriend_web_span(v.data, v.size));
      break;
    case 4: {
      double d;
      memcpy(&d, &v.bits, 8);
      if (!isfinite(d))
        return false;
      if (d == 0)
        v.bits = 0;
      datafriend_web_u64(w, v.bits);
      break;
    }
    case 6:
      if (v.bits > UINT32_MAX)
        return false; /* fall through */
    case 3:
      datafriend_web_u64(w, v.bits);
      break;
    default:
      return false;
    }
  }
  return !w->failed && w->size - start <= 65527;
}
DatafriendWebDatabase *datafriend_web_database_open_standalone(const DatafriendWebOptions *o, DatafriendWebBuffer *error) {
  if (!o || !o->directory) {
    *error = (DatafriendWebBuffer){0};
    datafriend_web_error(error, "missing namespace options");
    return NULL;
  }
  const char *name = o->database_name ? o->database_name : "default";
  return datafriend_web_open_sized((const uint8_t *)o->directory, strlen(o->directory), (const uint8_t *)name,
                       strlen(name), o->durability, o->map_bytes ? o->map_bytes : (size_t)1 << 30,
                       error);
}
DatafriendWebStatus datafriend_web_database_close(DatafriendWebDatabase *s, DatafriendWebBuffer *error) {
  if (s && (s->notifying || s->network_owner)) {
    *error = (DatafriendWebBuffer){0};
    datafriend_web_error(error, "detach namespace and finish callbacks before close");
    return DF_ERROR;
  }
  return datafriend_web_close_checked(s, error) ? DF_ERROR : DF_OK;
}
size_t datafriend_web_database_watch_count(const DatafriendWebDatabase *s) { return s ? s->watches.size : 0; }
const char *datafriend_web_database_error(const DatafriendWebDatabase *s) { return s && s->error ? s->error : ""; }
DatafriendWebStatus datafriend_web_get(DatafriendWebDatabase *s, uint32_t entity, uint32_t attribute, DatafriendWebSlice *out) {
  *out = (DatafriendWebSlice){0};
  if (!s || !datafriend_web_healthy(s) || !datafriend_web_attribute_name(attribute))
    return DF_ERROR;
  DatafriendWebBox *b = datafriend_web_current(s, datafriend_web_pair_key(entity, attribute));
  if (!b)
    return DF_ABSENT;
  *out = (DatafriendWebSlice){b->data, b->size};
  return DF_OK;
}
DatafriendWebStatus datafriend_web_view_get(DatafriendWebView *v, uint32_t entity, uint32_t attribute, DatafriendWebSlice *out) {
  *out = (DatafriendWebSlice){0};
  if (!v || v->scope->poisoned || !datafriend_web_attribute_name(attribute))
    return DF_ERROR;
  DatafriendWebBox *b = datafriend_web_view_box(v, datafriend_web_pair_key(entity, attribute));
  if (!b)
    return DF_ABSENT;
  *out = (DatafriendWebSlice){b->data, b->size};
  return DF_OK;
}
DatafriendWebStatus datafriend_web_value_int(DatafriendWebSlice b, int64_t *out) {
  if (!b.data || b.size != 9 || (b.data[0] != 3 && b.data[0] != 6))
    return DF_ERROR;
  uint64_t n = datafriend_web_integer(datafriend_web_span(b.data + 1, 8));
  memcpy(out, &n, 8);
  return DF_OK;
}
DatafriendWebStatus datafriend_web_value_bool(DatafriendWebSlice b, bool *out) {
  if (!b.data || b.size != 2 || b.data[0] != 1 || b.data[1] > 1)
    return DF_ERROR;
  *out = b.data[1] != 0;
  return DF_OK;
}
DatafriendWebStatus datafriend_web_value_text(DatafriendWebSlice b, DatafriendWebSlice *out) {
  if (!b.data || b.size < 5 || b.data[0] != 2)
    return DF_ERROR;
  DatafriendWebReader r = {datafriend_web_span(b.data + 1, 4), false};
  if (datafriend_web_read32(&r) != b.size - 5)
    return DF_ERROR;
  *out = (DatafriendWebSlice){b.data + 5, b.size - 5};
  return DF_OK;
}
DatafriendWebStatus datafriend_web_value_real(DatafriendWebSlice b, double *out) {
  if (!b.data || b.size != 9 || b.data[0] != 4)
    return DF_ERROR;
  uint64_t n = datafriend_web_integer(datafriend_web_span(b.data + 1, 8));
  double value;
  memcpy(&value, &n, 8);
  if (!isfinite(value))
    return DF_ERROR;
  *out = value;
  return DF_OK;
}
DatafriendWebStatus datafriend_web_value_entity(DatafriendWebSlice b, uint32_t *out) {
  if (!b.data || b.size != 9 || b.data[0] != 6)
    return DF_ERROR;
  uint64_t n = datafriend_web_integer(datafriend_web_span(b.data + 1, 8));
  if (n > UINT32_MAX)
    return DF_ERROR;
  *out = (uint32_t)n;
  return DF_OK;
}
DatafriendWebStatus datafriend_web_value_bytes(DatafriendWebSlice b, DatafriendWebSlice *out) {
  if (!b.data || b.size < 5 || b.data[0] != 5)
    return DF_ERROR;
  DatafriendWebReader r = {datafriend_web_span(b.data + 1, 4), false};
  if (datafriend_web_read32(&r) != b.size - 5)
    return DF_ERROR;
  *out = (DatafriendWebSlice){b.data + 5, b.size - 5};
  return DF_OK;
}
static void datafriend_web_notify_one(DatafriendWebDatabase *s, uint64_t id) {
  ContainersPair *p = containers_map_get(&s->watches, id);
  if (!p)
    return;
  DatafriendWebWatch *w = (DatafriendWebWatch *)p->value;
  DatafriendWebWatchFn cb = w->callback;
  void *ctx = w->context;
  DatafriendWebView *v = w->result;
  datafriend_web_view_retain(v);
  if (cb)
    cb(ctx, v);
  datafriend_web_view_release(v);
}
void datafriend_web_notify(DatafriendWebDatabase *s, DatafriendWebBytes bytes) {
  if (!s->watches.size || s->notifying)
    return;
  DatafriendWebReader r = {bytes, false};
  uint32_t count = datafriend_web_count(&r, 8);
  if (r.failed || r.data.size != (size_t)count * 8)
    return;
  s->notifying = true;
  for (uint32_t i = 0; i < count; ++i)
    datafriend_web_notify_one(s, datafriend_web_read64(&r));
  s->notifying = false;
}
void datafriend_web_notify_reset(DatafriendWebDatabase *s) {
  if (s->notifying)
    return;
  /* Callback removal can move map entries; IDs form a stable traversal. New
   * watches get their own initial notification, never this recovery event. */
  uint64_t last = 0, end = s->next_view;
  s->notifying = true;
  for (;;) {
    uint64_t next = end;
    for (size_t i = 0; i < s->watches.size; ++i) {
      uint64_t id = s->watches.items[i].key;
      if (id > last && id < next)
        next = id;
    }
    if (next == end)
      break;
    DatafriendWebWatch *w = (DatafriendWebWatch *)containers_map_get(&s->watches, next)->value;
    w->result->reset = true;
    datafriend_web_notify_one(s, next);
    last = next;
  }
  s->notifying = false;
}
DatafriendWebWatch *datafriend_web_watch_query(DatafriendWebDatabase *s, DatafriendWebQuerySpec spec, DatafriendWebWatchFn cb, void *ctx) {
  if (!s)
    return NULL;
  DatafriendWebWatch *w = DATAFRIEND_WEB_CALLOC(1, sizeof(*w));
  if (!datafriend_web_memory(s, w != NULL))
    return NULL;
  if (!datafriend_web_subscribe_direct(s, spec, &w->id)) {
    free(w);
    return NULL;
  }
  w->result = ((DatafriendWebQuery *)containers_map_get(&s->views, w->id)->value)->result;
  datafriend_web_view_retain(w->result);
  w->callback = cb;
  w->context = ctx;
  if (!datafriend_web_memory(s, containers_map_put(&s->watches, w->id, (uintptr_t)w))) {
    datafriend_web_unsubscribe(s, w->id);
    datafriend_web_view_release(w->result);
    free(w);
    return NULL;
  }
  bool previous = s->notifying;
  s->notifying = true;
  datafriend_web_notify_one(s, w->id);
  s->notifying = previous;
  return w;
}
DatafriendWebWatch *datafriend_web_watch_entity(DatafriendWebDatabase *s, uint32_t entity, const uint32_t *fields, size_t count,
                          DatafriendWebWatchFn cb, void *ctx) {
  if (!count || count > 32 || !fields) {
    datafriend_web_fail(s, "invalid entity fields");
    return NULL;
  }
  DatafriendWebMatch clauses[32];
  for (size_t i = 0; i < count; ++i)
    clauses[i] = (DatafriendWebMatch){datafriend_web_entity(entity), fields[i], datafriend_web_var((int)i), true};
  return datafriend_web_watch_query(s, (DatafriendWebQuerySpec){clauses, count, false}, cb, ctx);
}
void datafriend_web_watch_remove(DatafriendWebDatabase *s, DatafriendWebWatch **ptr) {
  DatafriendWebWatch *w = *ptr;
  if (!w)
    return;
  ContainersPair *p = containers_map_get(&s->watches, w->id);
  if (!p || (DatafriendWebWatch *)p->value != w)
    return;
  *ptr = NULL;
  containers_map_erase(&s->watches, w->id);
  datafriend_web_unsubscribe(s, w->id);
  datafriend_web_view_release(w->result);
  free(w);
}
void datafriend_web_watches_free(DatafriendWebDatabase *s) {
  while (s->watches.size) {
    DatafriendWebWatch *w = (DatafriendWebWatch *)s->watches.items[s->watches.size - 1].value;
    datafriend_web_watch_remove(s, &w);
  }
  containers_map_free(&s->watches);
}
DatafriendWebView *datafriend_web_query_once(DatafriendWebDatabase *s, DatafriendWebQuerySpec spec) {
  uint64_t id;
  if (!s || !datafriend_web_subscribe_direct(s, spec, &id))
    return NULL;
  DatafriendWebView *live = ((DatafriendWebQuery *)containers_map_get(&s->views, id)->value)->result;
  /* A detached result must stay a snapshot even when another identical live
   * query owns the source map. Share immutable boxes, not the mutable map. */
  DatafriendWebView *v = datafriend_web_view_new(s->scope);
  bool ok = v && containers_map_reserve(&v->facts, live->facts.size);
  for (size_t i = 0; ok && i < live->facts.size; ++i) {
    ContainersPair p = live->facts.items[i];
    ok = containers_map_put(&v->facts, p.key, p.value);
    if (ok)
      datafriend_web_retain((DatafriendWebBox *)p.value);
  }
  datafriend_web_unsubscribe(s, id);
  if (!datafriend_web_memory(s, ok)) {
    datafriend_web_view_release(v);
    return NULL;
  }
  return v;
}
