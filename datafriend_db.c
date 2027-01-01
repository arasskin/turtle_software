#define _POSIX_C_SOURCE 200809L
#include <time.h>
#include "datafriend_borrow.h"
#include "datafriend_namespace.h"
#include <math.h>

/* The low byte selects an inline scalar, a caller span or a borrowed box.
 * No consumer outside Datafriend needs to know how a value is backed. */
enum { ENCODED = 0, BOX_VALUE = df_reference + 1, EMPTY_VALUE, TREE_VALUE, INVALID_VALUE = 255 };
static DatafriendValue datafriend_scalar(uint64_t kind, uint64_t bits) {
  return (DatafriendValue){kind, bits};
}
static DatafriendValue datafriend_inspect_wire(DatafriendValue value, const uint8_t *data, size_t size);
DatafriendValue datafriend_box_ref(const DatafriendBox *box) {
  if (!box) return datafriend_scalar(INVALID_VALUE, 0);
  return datafriend_inspect_wire(datafriend_scalar(BOX_VALUE, (uintptr_t)box), box->data, box->size);
}
static DatafriendValue datafriend_span_value(unsigned kind, const void *bytes, size_t size) {
  if (size > UINT32_MAX || (size && !bytes))
    return datafriend_scalar(INVALID_VALUE, 0);
  return datafriend_scalar(kind | ((uint64_t)size << 8), (uintptr_t)bytes);
}
DatafriendValue datafriend_int(int64_t n) { return datafriend_scalar(df_integer_value, (uint64_t)n); }
DatafriendValue datafriend_bool(bool n) { return datafriend_scalar(df_boolean, n); }
DatafriendValue datafriend_entity(uint32_t n) { return datafriend_scalar(df_reference, n); }
DatafriendValue datafriend_real(double n) {
  uint64_t bits = 0;
  if (n != 0) memcpy(&bits, &n, sizeof bits);
  return datafriend_scalar(df_number, bits);
}
DatafriendValue datafriend_string(const char *s, size_t n) { return datafriend_span_value(df_text_value, s, n); }
DatafriendValue datafriend_bytes_value(const void *p, size_t n) { return datafriend_span_value(df_binary, p, n); }
DatafriendValue datafriend_encoded(const void *p, size_t n) {
  DatafriendValue v = datafriend_span_value(ENCODED, p, n);
  return v._opaque0 == INVALID_VALUE ? v : datafriend_inspect_wire(v, p, n);
}

static unsigned datafriend_kind_of(DatafriendValue v) { return (uint8_t)v._opaque0; }
#ifdef DATAFRIEND_EXTERNAL_VALUES
const DatafriendBox *datafriend_borrow_box(DatafriendValue v) {
  return datafriend_kind_of(v) == BOX_VALUE ? (const DatafriendBox *)(uintptr_t)v._opaque1 : NULL;
}
static const DatafriendExternalBox *datafriend_external_value(DatafriendValue v) {
  const DatafriendBox *box = datafriend_borrow_box(v);
  return box && !box->data ? (const DatafriendExternalBox *)box : NULL;
}
#endif
static DatafriendBytes datafriend_span_of(DatafriendValue v) {
  if (datafriend_kind_of(v) == BOX_VALUE)
    return datafriend_box_bytes((const DatafriendBox *)(uintptr_t)v._opaque1);
  return datafriend_span((const void *)(uintptr_t)v._opaque1, (uint32_t)(v._opaque0 >> 8));
}

/* Constructors and decoded values share the same validation. A raw value
 * can still be copied verbatim even if its type is unknown to this library. */
typedef struct {
  unsigned tag;
  uint64_t bits;
  DatafriendBytes payload;
} DatafriendDecodedValue;
DatafriendSlice datafriend_borrow_encoded(DatafriendValue v) {
  if (datafriend_kind_of(v) != BOX_VALUE && datafriend_kind_of(v) != ENCODED) return (DatafriendSlice){0};
  DatafriendBytes bytes = datafriend_span_of(v);
  return (DatafriendSlice){bytes.data, bytes.size};
}
static DatafriendDecodedValue datafriend_decode_value(DatafriendValue v) {
  unsigned tag = datafriend_kind_of(v);
  uint64_t bits = v._opaque1;
  DatafriendBytes payload = {0};
  if (tag == BOX_VALUE || tag == ENCODED) {
    DatafriendReader r = {datafriend_span_of(v), false};
    tag = datafriend_read8(&r);
    switch (tag) {
    case df_boolean: bits = datafriend_read8(&r); break;
    case df_text_value:
    case df_binary: payload = datafriend_read_blob(&r); break;
    case df_integer_value:
    case df_number:
    case df_reference: bits = datafriend_read64(&r); break;
    default: return (DatafriendDecodedValue){0};
    }
    if (!datafriend_end(&r)) return (DatafriendDecodedValue){0};
  } else if (tag == df_text_value || tag == df_binary) {
    payload = datafriend_span_of(v);
  }
  if ((tag == df_boolean && bits > 1) || (tag == df_reference && bits > UINT32_MAX) ||
      tag > df_reference)
    return (DatafriendDecodedValue){0};
  if (tag == df_number) {
    double d;
    memcpy(&d, &bits, sizeof d);
    if (!isfinite(d)) return (DatafriendDecodedValue){0};
  }
  return (DatafriendDecodedValue){tag, bits, payload};
}
/* Scalar probes and sizing never request contiguous storage. A validated
 * external text/blob has a five-byte header and its payload lives elsewhere. */
static DatafriendDecodedValue datafriend_describe_value(DatafriendValue v) {
#ifdef DATAFRIEND_EXTERNAL_VALUES
  const DatafriendExternalBox *ext = datafriend_external_value(v);
  if (ext) return (DatafriendDecodedValue){ext->type, 0, {NULL, ext->box.size - 5}};
#endif
  return datafriend_decode_value(v);
}
uint8_t datafriend_value_type(DatafriendValue v) {
  if (v._opaque0 >> 40) return (uint8_t)(v._opaque0 >> 40);
  return (uint8_t)datafriend_describe_value(v).tag;
}
size_t datafriend_size(DatafriendValue v) { return datafriend_describe_value(v).payload.size; }
DatafriendStatus datafriend_read(DatafriendValue v, size_t offset, void *destination, size_t length) {
  DatafriendDecodedValue d = datafriend_describe_value(v);
  if ((d.tag != df_text_value && d.tag != df_binary) || offset > d.payload.size ||
      length > d.payload.size - offset || (length && !destination)) return DF_ERROR;
  if (!length) return DF_OK;
#ifdef DATAFRIEND_EXTERNAL_VALUES
  if (!d.payload.data)
    return datafriend_external_read(datafriend_external_value(v)->handle, offset + 5, destination, length) ? DF_OK : DF_ERROR;
#endif
  memmove(destination, d.payload.data + offset, length);
  return DF_OK;
}
DatafriendStatus datafriend_value_int(DatafriendValue v, int64_t *out) {
  DatafriendDecodedValue d = datafriend_describe_value(v);
  if (!out || (d.tag != df_integer_value && d.tag != df_reference)) return DF_ERROR;
  memcpy(out, &d.bits, sizeof *out);
  return DF_OK;
}
DatafriendStatus datafriend_value_entity(DatafriendValue v, uint32_t *out) {
  DatafriendDecodedValue d = datafriend_describe_value(v);
  if (!out || d.tag != df_reference) return DF_ERROR;
  *out = (uint32_t)d.bits;
  return DF_OK;
}
DatafriendStatus datafriend_value_bool(DatafriendValue v, bool *out) {
  DatafriendDecodedValue d = datafriend_describe_value(v);
  if (!out || d.tag != df_boolean) return DF_ERROR;
  *out = d.bits != 0;
  return DF_OK;
}
DatafriendStatus datafriend_value_real(DatafriendValue v, double *out) {
  DatafriendDecodedValue d = datafriend_describe_value(v);
  if (!out || d.tag != df_number) return DF_ERROR;
  memcpy(out, &d.bits, sizeof *out);
  return DF_OK;
}
const char *datafriend_value_text_z(DatafriendValue v) {
  if (datafriend_kind_of(v) != BOX_VALUE) return NULL;
  DatafriendDecodedValue d = datafriend_decode_value(v);
  return d.tag == df_text_value ? (const char *)d.payload.data : NULL;
}
bool datafriend_text_without_nul(DatafriendValue v) {
  DatafriendDecodedValue d = datafriend_decode_value(v);
  return d.tag == df_text_value && d.payload.data && !memchr(d.payload.data, 0, d.payload.size);
}
static DatafriendStatus datafriend_payload_slice(DatafriendValue v, unsigned tag, DatafriendSlice *out) {
  DatafriendDecodedValue d = datafriend_decode_value(v);
  if (!out || d.tag != tag) return DF_ERROR;
  *out = (DatafriendSlice){d.payload.data, d.payload.size};
  return DF_OK;
}
DatafriendStatus datafriend_value_text(DatafriendValue v, DatafriendSlice *out) { return datafriend_payload_slice(v, df_text_value, out); }
DatafriendStatus datafriend_value_bytes(DatafriendValue v, DatafriendSlice *out) { return datafriend_payload_slice(v, df_binary, out); }

#include "datafriend_values.h"

bool datafriend_encode_value(DatafriendWriter *w, DatafriendValue v, size_t limit) {
  if (datafriend_kind_of(v) == TREE_VALUE) return datafriend_encode_tree(w, v, limit);
#ifdef DATAFRIEND_EXTERNAL_VALUES
  const DatafriendExternalBox *ext = datafriend_external_value(v);
  if (ext) {
    size_t size = ext->box.size;
    if (size > limit || size > SIZE_MAX - w->size || !datafriend_reserve(w, w->size + size) ||
        !datafriend_external_read(ext->handle, 0, w->data + w->size, size))
      return false;
    w->size += size;
    return true;
  }
#endif
  if (datafriend_kind_of(v) == BOX_VALUE || datafriend_kind_of(v) == ENCODED) {
    DatafriendBytes raw = datafriend_span_of(v);
    if (raw.size > limit) return false;
    datafriend_append(w, raw.data, raw.size);
  } else {
    DatafriendDecodedValue d = datafriend_decode_value(v);
    if (!d.tag) return false;
    datafriend_u8(w, d.tag);
    if (d.tag == df_text_value || d.tag == df_binary) {
      if (limit < 5 || d.payload.size > limit - 5) return false;
      datafriend_blob(w, d.payload);
    } else if (d.tag == df_boolean) {
      if (limit < 2) return false;
      datafriend_u8(w, (uint8_t)d.bits);
    } else {
      if (limit < 9) return false;
      datafriend_u64(w, d.bits);
    }
  }
  return !w->failed;
}

DatafriendDatabase *datafriend_database_open_standalone(const DatafriendOptions *o, DatafriendBuffer *error) {
  if (!o || !o->directory) {
    *error = (DatafriendBuffer){0};
    datafriend_error(error, "missing namespace options");
    return NULL;
  }
  const char *name = o->database_name ? o->database_name : "default";
  return datafriend_open_sized((const uint8_t *)o->directory, strlen(o->directory), (const uint8_t *)name,
                       strlen(name), o->durability, o->map_bytes ? o->map_bytes : (size_t)1 << 30,
                       error);
}
DatafriendStatus datafriend_database_close(DatafriendDatabase *s, DatafriendBuffer *error) {
  if (s && (s->notifying || s->network_owner)) {
    *error = (DatafriendBuffer){0};
    datafriend_error(error, "detach namespace and finish callbacks before close");
    return DF_ERROR;
  }
  return datafriend_close_checked(s, error) ? DF_ERROR : DF_OK;
}
bool datafriend_database_is_scoped(const DatafriendDatabase *s) { return s && s->scoped; }
size_t datafriend_database_watch_count(const DatafriendDatabase *s) { return s ? s->watches.size : 0; }
const char *datafriend_database_error(const DatafriendDatabase *s) { return s && s->error ? s->error : ""; }
#include "datafriend_view.h"

DatafriendStatus datafriend_get(DatafriendDatabase *s, uint32_t entity, uint32_t attribute, DatafriendValue *out) {
  if (s && s->prefer_view) {
    DatafriendStatus status = datafriend_view_get(s->view, entity, attribute, out);
    if (status != DF_UNKNOWN)
      return status;
  }
  return datafriend_get_fresh(s, entity, attribute, out);
}
DatafriendStatus datafriend_get_fresh(DatafriendDatabase *s, uint32_t entity, uint32_t attribute, DatafriendValue *out) {
  if (!out) return DF_ERROR;
  *out = datafriend_scalar(INVALID_VALUE, 0);
  if (!s || !datafriend_healthy(s) || !attribute)
    return DF_ERROR;
#ifdef DATAFRIEND_IPC
  if (s->client) {
    DatafriendStatus status = datafriend_client_get(s, datafriend_pair_key(entity, attribute), out);
    if (status == DF_ABSENT) *out = datafriend_empty();
    return status;
  }
#endif
  DatafriendBox *b = datafriend_current(s, datafriend_pair_key(entity, attribute));
  if (!b) {
    if (!datafriend_healthy(s)) return DF_ERROR;
    *out = datafriend_empty();
    return DF_ABSENT;
  }
  *out = datafriend_box_ref(b);
  return DF_OK;
}
DatafriendStatus datafriend_view_get(DatafriendView *v, uint32_t entity, uint32_t attribute, DatafriendValue *out) {
  if (!out) return DF_ERROR;
  *out = datafriend_scalar(INVALID_VALUE, 0);
  if (!v || v->scope->poisoned || !attribute)
    return DF_ERROR;
  if (v->incomplete)
    return DF_UNKNOWN;
  DatafriendBox *b = datafriend_view_box(v, datafriend_pair_key(entity, attribute));
  if (!b) {
    DatafriendStatus status = v->aggregate ? datafriend_missing(v->aggregate, datafriend_pair_key(entity, attribute)) : DF_ABSENT;
    if (status == DF_ABSENT) *out = datafriend_empty();
    return status;
  }
  *out = datafriend_box_ref(b);
  return DF_OK;
}
const char *datafriend_view_text_z(DatafriendView *v, uint32_t entity, uint32_t attribute) {
  DatafriendValue b;
  return datafriend_view_get(v, entity, attribute, &b) == DF_OK ? datafriend_value_text_z(b) : NULL;
}
const char *datafriend_text_z(DatafriendDatabase *s, uint32_t entity, uint32_t attribute) {
  DatafriendValue b;
  return datafriend_get(s, entity, attribute, &b) == DF_OK ? datafriend_value_text_z(b) : NULL;
}
void datafriend_database_set_budget(DatafriendDatabase *s, DatafriendBudget *budget) {
  if (s && !s->notifying)
    s->budget = budget;
}
static uint64_t datafriend_now_us(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
static bool datafriend_time_left(DatafriendDatabase *s) {
  uint64_t limit = s->budget ? s->budget->remaining_us : 3000;
  if (!limit)
    return false;
  uint64_t now = datafriend_now_us();
  if (!s->propagation_start)
    s->propagation_start = now;
  return now - s->propagation_start < limit;
}
static DatafriendWatch *datafriend_lookup(DatafriendDatabase *s, uint64_t id) {
  ContainersPair *p = containers_map_get(&s->watches, id);
  return p ? (DatafriendWatch *)p->value : NULL;
}
static void datafriend_invoke(DatafriendDatabase *s, DatafriendWatch *w) {
  if (!w || !w->callback.call)
    return;
  DatafriendView *v = w->result;
  datafriend_view_retain(v);
  ++s->notifying;
  w->callback.call(w->callback.context, v);
  --s->notifying;
  datafriend_view_release(v);
}
/* The original publication buffer belongs to the edit or network reply.
 * Only a yield needs to keep any of its IDs. Never retain a watch pointer. */
bool datafriend_propagate(DatafriendDatabase *s) {
  if (!s || s->notifying)
    return s && s->resume.size;
  while (s->resume.size && datafriend_time_left(s)) {
    uint64_t id = datafriend_integer(datafriend_span(s->resume.data + s->resume_at, 8));
    s->resume_at += 8;
    if (s->resume_at == s->resume.size)
      s->resume_at = s->resume.size = 0;
    DatafriendWatch *w = datafriend_lookup(s, id);
    if (w) {
      /* A later edit may have replaced the original change summary. */
      w->result->reset = true;
      datafriend_invoke(s, w);
    }
  }
  if (s->propagation_start && s->budget) {
    uint64_t used = datafriend_now_us() - s->propagation_start;
    uint64_t left = s->budget->remaining_us;
    s->budget->remaining_us = used >= left ? 0 : left - used;
  }
  s->propagation_start = 0;
  return s->resume.size != 0;
}
static void datafriend_finish(DatafriendDatabase *s) {
  if (s->notifying)
    return;
  if (s->resume.failed) {
    /* A committed edit cannot roll back. Recover by refreshing live views. */
    s->resume_at = 0;
    containers_buffer_clear(&s->resume);
    datafriend_notify_reset(s);
  } else if (s->propagation_start) {
    datafriend_propagate(s);
  }
}
void datafriend_notify(DatafriendDatabase *s, DatafriendBytes bytes) {
  if (!s->watches.size)
    return;
  DatafriendReader r = {bytes, false};
  uint32_t count = datafriend_count(&r, 8);
  if (r.failed || r.data.size != (size_t)count * 8 || !count)
    return;
  uint64_t publication = ++s->publication;
  while (r.data.size) {
    DatafriendBytes rest = r.data;
    DatafriendWatch *w = datafriend_lookup(s, datafriend_read64(&r));
    if (!w || !w->callback.call)
      continue;
    /* Direct inputs remain synchronous. Follow-up edits share the deadline.
     * Unwind deep chains before continuing on a fresh C stack. */
    if (s->notifying && (s->notifying >= 32 || !datafriend_time_left(s))) {
      if (s->resume_at && rest.size > s->resume.capacity - s->resume.size) {
        s->resume.size -= s->resume_at;
        memmove(s->resume.data, s->resume.data + s->resume_at, s->resume.size);
        s->resume_at = 0;
      }
      datafriend_append(&s->resume, rest.data, rest.size);
      break;
    }
    if (publication != s->publication)
      w->result->reset = true;
    datafriend_invoke(s, w);
  }
  datafriend_finish(s);
}
void datafriend_notify_reset(DatafriendDatabase *s) {
  if (s->notifying)
    return;
  /* Callback removal can move map entries; IDs form a stable traversal. New
   * watches get their own initial notification, never this recovery event. */
  uint64_t last = 0, end = s->next_view;
  ++s->notifying;
  for (;;) {
    uint64_t next = end;
    for (size_t i = 0; i < s->watches.size; ++i) {
      uint64_t id = s->watches.items[i].key;
      if (id > last && id < next)
        next = id;
    }
    if (next == end)
      break;
    DatafriendWatch *w = (DatafriendWatch *)containers_map_get(&s->watches, next)->value;
    w->result->reset = true;
    datafriend_invoke(s, w);
    last = next;
  }
  --s->notifying;
  datafriend_finish(s);
}
DatafriendWatch *datafriend_watch_query(DatafriendDatabase *s, DatafriendQuerySpec spec, DatafriendClosure cb) {
  if (!s)
    return NULL;
  DatafriendWatch *w = DATAFRIEND_CALLOC(1, sizeof(*w));
  if (!datafriend_memory(s, w != NULL))
    return NULL;
  if (!datafriend_subscribe_direct(s, spec, &w->id)) {
    free(w);
    return NULL;
  }
  w->result = ((DatafriendQuery *)containers_map_get(&s->views, w->id)->value)->result;
  datafriend_view_retain(w->result);
  return datafriend_watch_register(s, w, cb);
}
DatafriendWatch *datafriend_watch_register(DatafriendDatabase *s, DatafriendWatch *w, DatafriendClosure cb) {
  w->callback = cb;
  if (!datafriend_memory(s, containers_map_put(&s->watches, w->id, (uintptr_t)w))) {
    if (w->result->ordered)
      datafriend_range_remove(w);
    else
      datafriend_wire_unsubscribe(s, w->id);
    datafriend_view_release(w->result);
    free(w);
    return NULL;
  }
  if (!w->result->watching++ && s->view)
    datafriend_union_membership(s, w->result);
  uint64_t id = w->id;
  if (cb.call) {
    datafriend_invoke(s, w);
    datafriend_finish(s);
  }
  return datafriend_lookup(s, id);
}
DatafriendWatch *datafriend_watch_entity(DatafriendDatabase *s, uint32_t entity, const uint32_t *fields, size_t count,
                          DatafriendClosure cb) {
  if (!count || count > 32 || !fields) {
    datafriend_fail(s, "invalid entity fields");
    return NULL;
  }
  DatafriendMatch clauses[32];
  for (size_t i = 0; i < count; ++i)
    clauses[i] = (DatafriendMatch){datafriend_entity(entity), fields[i], datafriend_var((int)i), true};
  return datafriend_watch_query(s, (DatafriendQuerySpec){clauses, count, false}, cb);
}
void datafriend_watch_remove(DatafriendDatabase *s, DatafriendWatch **ptr) {
  DatafriendWatch *w = *ptr;
  if (!w)
    return;
  ContainersPair *p = containers_map_get(&s->watches, w->id);
  if (!p || (DatafriendWatch *)p->value != w)
    return;
  *ptr = NULL;
  containers_map_erase(&s->watches, w->id);
  if (!--w->result->watching && s->view)
    datafriend_union_membership(s, w->result);
  if (w->result->ordered)
    datafriend_range_remove(w);
  else
    datafriend_wire_unsubscribe(s, w->id);
  datafriend_view_release(w->result);
  free(w);
}
void datafriend_watches_free(DatafriendDatabase *s) {
  if (s->view) {
    s->view->aggregate = NULL;
    s->view->incomplete = true;
    datafriend_boxes_clear(&s->view->facts);
    datafriend_view_release(s->view);
    s->view = NULL;
    s->prefer_view = false;
  }
  while (s->watches.size) {
    DatafriendWatch *w = (DatafriendWatch *)s->watches.items[s->watches.size - 1].value;
    datafriend_watch_remove(s, &w);
  }
  containers_map_free(&s->watches);
}
DatafriendView *datafriend_query_once(DatafriendDatabase *s, DatafriendQuerySpec spec) {
  uint64_t id;
  if (!s || !datafriend_subscribe_direct(s, spec, &id))
    return NULL;
  DatafriendView *live = ((DatafriendQuery *)containers_map_get(&s->views, id)->value)->result;
  /* A detached result must stay a snapshot even when another identical live
   * query owns the source map. Share immutable boxes, not the mutable map. */
  DatafriendView *v = datafriend_view_new(s->scope);
  bool ok = v && containers_map_reserve(&v->facts, live->facts.size);
  for (size_t i = 0; ok && i < live->facts.size; ++i) {
    ContainersPair p = live->facts.items[i];
    ok = containers_map_put(&v->facts, p.key, p.value);
    if (ok)
      datafriend_retain((DatafriendBox *)p.value);
  }
  datafriend_wire_unsubscribe(s, id);
  if (!datafriend_memory(s, ok)) {
    datafriend_view_release(v);
    return NULL;
  }
  return v;
}
