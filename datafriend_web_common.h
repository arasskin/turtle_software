#ifndef DATAFRIEND_WEB_COMMON_H
#define DATAFRIEND_WEB_COMMON_H
#include "datafriend_web_c_api.h"
#include "datafriend_web_schema.h"
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <stdio.h>
#define XXH_INLINE_ALL
#include "xxhash.h"
#ifdef DATAFRIEND_TESTING
void *datafriend_web_memory_alloc(size_t);
void *datafriend_web_memory_calloc(size_t, size_t);
void *datafriend_web_memory_realloc(void *, size_t);
#define DATAFRIEND_WEB_MALLOC datafriend_web_memory_alloc
#define DATAFRIEND_WEB_CALLOC datafriend_web_memory_calloc
#define DATAFRIEND_WEB_REALLOC datafriend_web_memory_realloc
#ifndef CONTAINERS_MALLOC
#define CONTAINERS_MALLOC DATAFRIEND_WEB_MALLOC
#endif
#ifndef CONTAINERS_CALLOC
#define CONTAINERS_CALLOC DATAFRIEND_WEB_CALLOC
#endif
#ifndef CONTAINERS_REALLOC
#define CONTAINERS_REALLOC DATAFRIEND_WEB_REALLOC
#endif
#else
#define DATAFRIEND_WEB_MALLOC malloc
#define DATAFRIEND_WEB_CALLOC calloc
#define DATAFRIEND_WEB_REALLOC realloc
#endif
#include "containers_map.h"
#include "containers_buffer.h"
typedef struct DatafriendWebBytes {
  const uint8_t *data;
  size_t size;
} DatafriendWebBytes;
typedef ContainersBuffer DatafriendWebWriter;
typedef struct DatafriendWebReader {
  DatafriendWebBytes data;
  bool failed;
} DatafriendWebReader;
static inline DatafriendWebBytes datafriend_web_span(const void *p, size_t n) {
  DatafriendWebBytes b = {(const uint8_t *)p, n};
  return b;
}
static inline DatafriendWebBytes datafriend_web_text(const char *s) {
  return datafriend_web_span(s, strlen(s));
}
static inline bool datafriend_web_equal(DatafriendWebBytes a, DatafriendWebBytes b) {
  return a.size == b.size && (!a.size || !memcmp(a.data, b.data, a.size));
}
static inline int datafriend_web_compare(DatafriendWebBytes a, DatafriendWebBytes b) {
  size_t n = a.size < b.size ? a.size : b.size;
  int c = n ? memcmp(a.data, b.data, n) : 0;
  return c ? c : (a.size > b.size) - (a.size < b.size);
}
static inline uint64_t datafriend_web_hash(DatafriendWebBytes b) {
  return XXH64(b.data, b.size, 0);
}
static inline bool datafriend_web_reserve(DatafriendWebWriter *w, size_t n) {
  return containers_buffer_reserve(w, n);
}
static inline void datafriend_web_append(DatafriendWebWriter *w, const void *p, size_t n) {
  containers_buffer_append(w, p, n);
}
static inline void datafriend_web_u8(DatafriendWebWriter *w, uint8_t x) {
  datafriend_web_append(w, &x, 1);
}
static inline void datafriend_web_store64(uint8_t p[8], uint64_t x) {
  for (unsigned i = 0; i < 8; ++i)
    p[i] = (uint8_t)(x >> (56 - 8 * i));
}
static inline void datafriend_web_u64(DatafriendWebWriter *w, uint64_t x) {
  uint8_t p[8];
  datafriend_web_store64(p, x);
  datafriend_web_append(w, p, 8);
}
static inline void datafriend_web_u32(DatafriendWebWriter *w, uint32_t x) {
  uint8_t p[4];
  for (unsigned i = 0; i < 4; ++i)
    p[i] = (uint8_t)(x >> (24 - 8 * i));
  datafriend_web_append(w, p, 4);
}
static inline void datafriend_web_blob(DatafriendWebWriter *w, DatafriendWebBytes b) {
  if (b.size > UINT32_MAX) {
    w->failed = true;
    return;
  }
  datafriend_web_u32(w, (uint32_t)b.size);
  datafriend_web_append(w, b.data, b.size);
}
static inline DatafriendWebBytes datafriend_web_written(const DatafriendWebWriter *w) {
  return datafriend_web_span(w->data, w->size);
}
static inline void datafriend_web_writer_free(DatafriendWebWriter *w) {
  containers_buffer_free(w);
}
static inline DatafriendWebBytes datafriend_web_take(DatafriendWebReader *r, size_t n) {
  if (r->failed || n > r->data.size) {
    r->failed = true;
    return datafriend_web_span(NULL, 0);
  }
  DatafriendWebBytes b = datafriend_web_span(r->data.data, n);
  if (n)
    r->data.data += n;
  r->data.size -= n;
  return b;
}
static inline uint8_t datafriend_web_read8(DatafriendWebReader *r) {
  DatafriendWebBytes b = datafriend_web_take(r, 1);
  return b.size ? b.data[0] : 0;
}
static inline uint32_t datafriend_web_read32(DatafriendWebReader *r) {
  uint32_t n = 0;
  for (unsigned i = 0; i < 4; ++i)
    n = n << 8 | datafriend_web_read8(r);
  return n;
}
static inline uint64_t datafriend_web_read64(DatafriendWebReader *r) {
  uint64_t n = 0;
  for (unsigned i = 0; i < 8; ++i)
    n = n << 8 | datafriend_web_read8(r);
  return n;
}
static inline uint64_t datafriend_web_integer(DatafriendWebBytes b) {
  DatafriendWebReader r = {b, false};
  return datafriend_web_read64(&r);
}
static inline DatafriendWebBytes datafriend_web_read_blob(DatafriendWebReader *r) {
  uint32_t n = datafriend_web_read32(r);
  return datafriend_web_take(r, n);
}
static inline uint32_t datafriend_web_count(DatafriendWebReader *r, size_t min) {
  uint32_t n = datafriend_web_read32(r);
  if (n > r->data.size / min) {
    r->failed = true;
    return 0;
  }
  return n;
}
static inline bool datafriend_web_end(DatafriendWebReader *r) {
  return !r->failed && !r->data.size;
}
static inline void datafriend_web_error(DatafriendWebBuffer *out, const char *message) {
  out->size = strlen(message);
  out->data = DATAFRIEND_WEB_MALLOC(out->size);
  if (out->data)
    memcpy(out->data, message, out->size);
  else
    out->size = 0;
}
static inline int datafriend_web_reply(DatafriendWebWriter *w, DatafriendWebBuffer *out) {
  if (w->failed) {
    datafriend_web_writer_free(w);
    datafriend_web_error(out, "out of memory");
    return 1;
  }
  out->data = w->data;
  out->size = w->size;
  memset(w, 0, sizeof(*w));
  return 0;
}
#endif
