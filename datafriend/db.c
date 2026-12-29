#define _POSIX_C_SOURCE 200809L
#include <time.h>
#include "borrow.h"
#include "store.h"
#include <math.h>

/* The low byte selects an inline scalar, a caller span or a borrowed box.
 * No consumer outside Datafriend needs to know how a value is backed. */
enum { ENCODED = 0, BOX_VALUE = df_reference + 1, EMPTY_VALUE, TREE_VALUE, INVALID_VALUE = 255 };
static df_value scalar(uint64_t kind, uint64_t bits) {
  return (df_value){kind, bits};
}
static df_value inspect_wire(df_value value, const uint8_t *data, size_t size);
df_value df_box_ref(const df_box *box) {
  if (!box) return scalar(INVALID_VALUE, 0);
  return inspect_wire(scalar(BOX_VALUE, (uintptr_t)box), box->data, box->size);
}
static df_value span_value(unsigned kind, const void *bytes, size_t size) {
  if (size > UINT32_MAX || (size && !bytes))
    return scalar(INVALID_VALUE, 0);
  return scalar(kind | ((uint64_t)size << 8), (uintptr_t)bytes);
}
df_value df_int(int64_t n) { return scalar(df_integer_value, (uint64_t)n); }
df_value df_bool(bool n) { return scalar(df_boolean, n); }
df_value df_entity(uint32_t n) { return scalar(df_reference, n); }
df_value df_real(double n) {
  uint64_t bits = 0;
  if (n != 0) memcpy(&bits, &n, sizeof bits);
  return scalar(df_number, bits);
}
df_value df_string(const char *s, size_t n) { return span_value(df_text_value, s, n); }
df_value df_bytes_value(const void *p, size_t n) { return span_value(df_binary, p, n); }
df_value df_encoded(const void *p, size_t n) {
  df_value v = span_value(ENCODED, p, n);
  return v._opaque0 == INVALID_VALUE ? v : inspect_wire(v, p, n);
}

static unsigned kind_of(df_value v) { return (uint8_t)v._opaque0; }
#ifdef DATAFRIEND_EXTERNAL_VALUES
const df_box *df_borrow_box(df_value v) {
  return kind_of(v) == BOX_VALUE ? (const df_box *)(uintptr_t)v._opaque1 : NULL;
}
static const df_external_box *external_value(df_value v) {
  const df_box *box = df_borrow_box(v);
  return box && !box->data ? (const df_external_box *)box : NULL;
}
#endif
static df_bytes span_of(df_value v) {
  if (kind_of(v) == BOX_VALUE)
    return df_box_bytes((const df_box *)(uintptr_t)v._opaque1);
  return df_span((const void *)(uintptr_t)v._opaque1, (uint32_t)(v._opaque0 >> 8));
}

/* Constructors and decoded values share the same validation. A raw value
 * can still be copied verbatim even if its type is unknown to this library. */
typedef struct {
  unsigned tag;
  uint64_t bits;
  df_bytes payload;
} decoded_value;
df_slice df_borrow_encoded(df_value v) {
  if (kind_of(v) != BOX_VALUE && kind_of(v) != ENCODED) return (df_slice){0};
  df_bytes bytes = span_of(v);
  return (df_slice){bytes.data, bytes.size};
}
static decoded_value decode_value(df_value v) {
  unsigned tag = kind_of(v);
  uint64_t bits = v._opaque1;
  df_bytes payload = {0};
  if (tag == BOX_VALUE || tag == ENCODED) {
    df_reader r = {span_of(v), false};
    tag = df_read8(&r);
    switch (tag) {
    case df_boolean: bits = df_read8(&r); break;
    case df_text_value:
    case df_binary: payload = df_read_blob(&r); break;
    case df_integer_value:
    case df_number:
    case df_reference: bits = df_read64(&r); break;
    default: return (decoded_value){0};
    }
    if (!df_end(&r)) return (decoded_value){0};
  } else if (tag == df_text_value || tag == df_binary) {
    payload = span_of(v);
  }
  if ((tag == df_boolean && bits > 1) || (tag == df_reference && bits > UINT32_MAX) ||
      tag > df_reference)
    return (decoded_value){0};
  if (tag == df_number) {
    double d;
    memcpy(&d, &bits, sizeof d);
    if (!isfinite(d)) return (decoded_value){0};
  }
  return (decoded_value){tag, bits, payload};
}
/* Scalar probes and sizing never request contiguous storage. A validated
 * external text/blob has a five-byte header and its payload lives elsewhere. */
static decoded_value describe_value(df_value v) {
#ifdef DATAFRIEND_EXTERNAL_VALUES
  const df_external_box *ext = external_value(v);
  if (ext) return (decoded_value){ext->type, 0, {NULL, ext->box.size - 5}};
#endif
  return decode_value(v);
}
uint8_t df_value_type(df_value v) {
  if (v._opaque0 >> 40) return (uint8_t)(v._opaque0 >> 40);
  return (uint8_t)describe_value(v).tag;
}
size_t df_size(df_value v) { return describe_value(v).payload.size; }
df_status df_read(df_value v, size_t offset, void *destination, size_t length) {
  decoded_value d = describe_value(v);
  if ((d.tag != df_text_value && d.tag != df_binary) || offset > d.payload.size ||
      length > d.payload.size - offset || (length && !destination)) return DF_ERROR;
  if (!length) return DF_OK;
#ifdef DATAFRIEND_EXTERNAL_VALUES
  if (!d.payload.data)
    return df_external_read(external_value(v)->handle, offset + 5, destination, length) ? DF_OK : DF_ERROR;
#endif
  memmove(destination, d.payload.data + offset, length);
  return DF_OK;
}
df_status df_value_int(df_value v, int64_t *out) {
  decoded_value d = describe_value(v);
  if (!out || (d.tag != df_integer_value && d.tag != df_reference)) return DF_ERROR;
  memcpy(out, &d.bits, sizeof *out);
  return DF_OK;
}
df_status df_value_entity(df_value v, uint32_t *out) {
  decoded_value d = describe_value(v);
  if (!out || d.tag != df_reference) return DF_ERROR;
  *out = (uint32_t)d.bits;
  return DF_OK;
}
df_status df_value_bool(df_value v, bool *out) {
  decoded_value d = describe_value(v);
  if (!out || d.tag != df_boolean) return DF_ERROR;
  *out = d.bits != 0;
  return DF_OK;
}
df_status df_value_real(df_value v, double *out) {
  decoded_value d = describe_value(v);
  if (!out || d.tag != df_number) return DF_ERROR;
  memcpy(out, &d.bits, sizeof *out);
  return DF_OK;
}
const char *df_value_text_z(df_value v) {
  if (kind_of(v) != BOX_VALUE) return NULL;
  decoded_value d = decode_value(v);
  return d.tag == df_text_value ? (const char *)d.payload.data : NULL;
}
bool df_text_without_nul(df_value v) {
  decoded_value d = decode_value(v);
  return d.tag == df_text_value && d.payload.data && !memchr(d.payload.data, 0, d.payload.size);
}
static df_status payload_slice(df_value v, unsigned tag, df_slice *out) {
  decoded_value d = decode_value(v);
  if (!out || d.tag != tag) return DF_ERROR;
  *out = (df_slice){d.payload.data, d.payload.size};
  return DF_OK;
}
df_status df_value_text(df_value v, df_slice *out) { return payload_slice(v, df_text_value, out); }
df_status df_value_bytes(df_value v, df_slice *out) { return payload_slice(v, df_binary, out); }

#include "values.inc"

bool df_encode_value(df_writer *w, df_value v, size_t limit) {
  if (kind_of(v) == TREE_VALUE) return encode_tree(w, v, limit);
#ifdef DATAFRIEND_EXTERNAL_VALUES
  const df_external_box *ext = external_value(v);
  if (ext) {
    size_t size = ext->box.size;
    if (size > limit || size > SIZE_MAX - w->size || !df_reserve(w, w->size + size) ||
        !df_external_read(ext->handle, 0, w->data + w->size, size))
      return false;
    w->size += size;
    return true;
  }
#endif
  if (kind_of(v) == BOX_VALUE || kind_of(v) == ENCODED) {
    df_bytes raw = span_of(v);
    if (raw.size > limit) return false;
    df_append(w, raw.data, raw.size);
  } else {
    decoded_value d = decode_value(v);
    if (!d.tag) return false;
    df_u8(w, d.tag);
    if (d.tag == df_text_value || d.tag == df_binary) {
      if (limit < 5 || d.payload.size > limit - 5) return false;
      df_blob(w, d.payload);
    } else if (d.tag == df_boolean) {
      if (limit < 2) return false;
      df_u8(w, (uint8_t)d.bits);
    } else {
      if (limit < 9) return false;
      df_u64(w, d.bits);
    }
  }
  return !w->failed;
}

df_store *df_store_open(const df_options *o, df_buffer *error) {
  if (!o || !o->directory) {
    *error = (df_buffer){0};
    df_error(error, "missing store options");
    return NULL;
  }
  const char *name = o->namespace_name ? o->namespace_name : "default";
  return df_open_sized((const uint8_t *)o->directory, strlen(o->directory), (const uint8_t *)name,
                       strlen(name), o->durability, o->map_bytes ? o->map_bytes : (size_t)1 << 30,
                       error);
}
df_status df_store_close(df_store *s, df_buffer *error) {
  if (s && (s->notifying || s->network_owner)) {
    *error = (df_buffer){0};
    df_error(error, "detach store and finish callbacks before close");
    return DF_ERROR;
  }
  return df_close_checked(s, error) ? DF_ERROR : DF_OK;
}
bool df_store_is_scoped(const df_store *s) { return s && s->scoped; }
size_t df_store_watch_count(const df_store *s) { return s ? s->watches.size : 0; }
const char *df_store_error(const df_store *s) { return s && s->error ? s->error : ""; }
#include "view.inc"

df_status df_store_get(df_store *s, uint32_t entity, uint32_t attribute, df_value *out) {
  if (s && s->prefer_view) {
    df_status status = df_view_get(s->view, entity, attribute, out);
    if (status != DF_UNKNOWN)
      return status;
  }
  return df_store_get_fresh(s, entity, attribute, out);
}
df_status df_store_get_fresh(df_store *s, uint32_t entity, uint32_t attribute, df_value *out) {
  if (!out) return DF_ERROR;
  *out = scalar(INVALID_VALUE, 0);
  if (!s || !df_healthy(s) || !attribute)
    return DF_ERROR;
#ifdef DATAFRIEND_IPC
  if (s->client) {
    df_status status = df_client_get(s, df_pair_key(entity, attribute), out);
    if (status == DF_ABSENT) *out = df_empty();
    return status;
  }
#endif
  df_box *b = df_current(s, df_pair_key(entity, attribute));
  if (!b) {
    if (!df_healthy(s)) return DF_ERROR;
    *out = df_empty();
    return DF_ABSENT;
  }
  *out = df_box_ref(b);
  return DF_OK;
}
df_status df_view_get(df_view *v, uint32_t entity, uint32_t attribute, df_value *out) {
  if (!out) return DF_ERROR;
  *out = scalar(INVALID_VALUE, 0);
  if (!v || v->scope->poisoned || !attribute)
    return DF_ERROR;
  if (v->incomplete)
    return DF_UNKNOWN;
  df_box *b = df_view_box(v, df_pair_key(entity, attribute));
  if (!b) {
    df_status status = v->aggregate ? missing(v->aggregate, df_pair_key(entity, attribute)) : DF_ABSENT;
    if (status == DF_ABSENT) *out = df_empty();
    return status;
  }
  *out = df_box_ref(b);
  return DF_OK;
}
const char *df_view_text_z(df_view *v, uint32_t entity, uint32_t attribute) {
  df_value b;
  return df_view_get(v, entity, attribute, &b) == DF_OK ? df_value_text_z(b) : NULL;
}
const char *df_store_text_z(df_store *s, uint32_t entity, uint32_t attribute) {
  df_value b;
  return df_store_get(s, entity, attribute, &b) == DF_OK ? df_value_text_z(b) : NULL;
}
void df_store_set_budget(df_store *s, df_budget *budget) {
  if (s && !s->notifying)
    s->budget = budget;
}
static uint64_t now_us(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
static bool time_left(df_store *s) {
  uint64_t limit = s->budget ? s->budget->remaining_us : 3000;
  if (!limit)
    return false;
  uint64_t now = now_us();
  if (!s->propagation_start)
    s->propagation_start = now;
  return now - s->propagation_start < limit;
}
static df_watch *lookup(df_store *s, uint64_t id) {
  ct_pair *p = ct_map_get(&s->watches, id);
  return p ? (df_watch *)p->value : NULL;
}
static void invoke(df_store *s, df_watch *w) {
  if (!w || !w->callback.call)
    return;
  df_view *v = w->result;
  df_view_retain(v);
  ++s->notifying;
  w->callback.call(w->callback.context, v);
  --s->notifying;
  df_view_release(v);
}
/* The original publication buffer belongs to the edit or network reply.
 * Only a yield needs to keep any of its IDs. Never retain a watch pointer. */
bool df_propagate(df_store *s) {
  if (!s || s->notifying)
    return s && s->resume.size;
  while (s->resume.size && time_left(s)) {
    uint64_t id = df_integer(df_span(s->resume.data + s->resume_at, 8));
    s->resume_at += 8;
    if (s->resume_at == s->resume.size)
      s->resume_at = s->resume.size = 0;
    df_watch *w = lookup(s, id);
    if (w) {
      /* A later edit may have replaced the original change summary. */
      w->result->reset = true;
      invoke(s, w);
    }
  }
  if (s->propagation_start && s->budget) {
    uint64_t used = now_us() - s->propagation_start;
    uint64_t left = s->budget->remaining_us;
    s->budget->remaining_us = used >= left ? 0 : left - used;
  }
  s->propagation_start = 0;
  return s->resume.size != 0;
}
static void finish(df_store *s) {
  if (s->notifying)
    return;
  if (s->resume.failed) {
    /* A committed edit cannot roll back. Recover by refreshing live views. */
    s->resume_at = 0;
    ct_buffer_clear(&s->resume);
    df_notify_reset(s);
  } else if (s->propagation_start) {
    df_propagate(s);
  }
}
void df_notify(df_store *s, df_bytes bytes) {
  if (!s->watches.size)
    return;
  df_reader r = {bytes, false};
  uint32_t count = df_count(&r, 8);
  if (r.failed || r.data.size != (size_t)count * 8 || !count)
    return;
  uint64_t publication = ++s->publication;
  while (r.data.size) {
    df_bytes rest = r.data;
    df_watch *w = lookup(s, df_read64(&r));
    if (!w || !w->callback.call)
      continue;
    /* Direct inputs remain synchronous. Follow-up edits share the deadline.
     * Unwind deep chains before continuing on a fresh C stack. */
    if (s->notifying && (s->notifying >= 32 || !time_left(s))) {
      if (s->resume_at && rest.size > s->resume.capacity - s->resume.size) {
        s->resume.size -= s->resume_at;
        memmove(s->resume.data, s->resume.data + s->resume_at, s->resume.size);
        s->resume_at = 0;
      }
      df_append(&s->resume, rest.data, rest.size);
      break;
    }
    if (publication != s->publication)
      w->result->reset = true;
    invoke(s, w);
  }
  finish(s);
}
void df_notify_reset(df_store *s) {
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
    df_watch *w = (df_watch *)ct_map_get(&s->watches, next)->value;
    w->result->reset = true;
    invoke(s, w);
    last = next;
  }
  --s->notifying;
  finish(s);
}
df_watch *df_watch_query(df_store *s, df_query_spec spec, df_closure cb) {
  if (!s)
    return NULL;
  df_watch *w = calloc(1, sizeof(*w));
  if (!df_memory(s, w != NULL))
    return NULL;
  if (!df_subscribe_direct(s, spec, &w->id)) {
    free(w);
    return NULL;
  }
  w->result = ((df_query *)ct_map_get(&s->views, w->id)->value)->result;
  df_view_retain(w->result);
  return df_watch_register(s, w, cb);
}
df_watch *df_watch_register(df_store *s, df_watch *w, df_closure cb) {
  w->callback = cb;
  if (!df_memory(s, ct_map_put(&s->watches, w->id, (uintptr_t)w))) {
    if (w->result->ordered)
      df_range_remove(w);
    else
      df_wire_unsubscribe(s, w->id);
    df_view_release(w->result);
    free(w);
    return NULL;
  }
  if (!w->result->watching++ && s->view)
    df_union_membership(s, w->result);
  uint64_t id = w->id;
  if (cb.call) {
    invoke(s, w);
    finish(s);
  }
  return lookup(s, id);
}
df_watch *df_watch_entity(df_store *s, uint32_t entity, const uint32_t *fields, size_t count,
                          df_closure cb) {
  if (!count || count > 32 || !fields) {
    df_fail(s, "invalid entity fields");
    return NULL;
  }
  df_match clauses[32];
  for (size_t i = 0; i < count; ++i)
    clauses[i] = (df_match){df_entity(entity), fields[i], df_var((int)i), true};
  return df_watch_query(s, (df_query_spec){clauses, count, false}, cb);
}
void df_watch_remove(df_store *s, df_watch **ptr) {
  df_watch *w = *ptr;
  if (!w)
    return;
  ct_pair *p = ct_map_get(&s->watches, w->id);
  if (!p || (df_watch *)p->value != w)
    return;
  *ptr = NULL;
  ct_map_erase(&s->watches, w->id);
  if (!--w->result->watching && s->view)
    df_union_membership(s, w->result);
  if (w->result->ordered)
    df_range_remove(w);
  else
    df_wire_unsubscribe(s, w->id);
  df_view_release(w->result);
  free(w);
}
void df_watches_free(df_store *s) {
  if (s->view) {
    s->view->aggregate = NULL;
    s->view->incomplete = true;
    df_boxes_clear(&s->view->facts);
    df_view_release(s->view);
    s->view = NULL;
    s->prefer_view = false;
  }
  while (s->watches.size) {
    df_watch *w = (df_watch *)s->watches.items[s->watches.size - 1].value;
    df_watch_remove(s, &w);
  }
  ct_map_free(&s->watches);
}
df_view *df_query_once(df_store *s, df_query_spec spec) {
  uint64_t id;
  if (!s || !df_subscribe_direct(s, spec, &id))
    return NULL;
  df_view *live = ((df_query *)ct_map_get(&s->views, id)->value)->result;
  /* A detached result must stay a snapshot even when another identical live
   * query owns the source map. Share immutable boxes, not the mutable map. */
  df_view *v = df_view_new(s->scope);
  bool ok = v && ct_map_reserve(&v->facts, live->facts.size);
  for (size_t i = 0; ok && i < live->facts.size; ++i) {
    ct_pair p = live->facts.items[i];
    ok = ct_map_put(&v->facts, p.key, p.value);
    if (ok)
      df_retain((df_box *)p.value);
  }
  df_wire_unsubscribe(s, id);
  if (!df_memory(s, ok)) {
    df_view_release(v);
    return NULL;
  }
  return v;
}
