#ifndef DATAFRIEND_COMMON_H
#define DATAFRIEND_COMMON_H
#include "datafriend_c_api.h"
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <stdio.h>
#define XXH_INLINE_ALL
#include "xxhash.h"
#ifdef DATAFRIEND_TESTING
void *datafriend_memory_alloc(size_t);
void *datafriend_memory_calloc(size_t, size_t);
void *datafriend_memory_realloc(void *, size_t);
#define DATAFRIEND_MALLOC datafriend_memory_alloc
#define DATAFRIEND_CALLOC datafriend_memory_calloc
#define DATAFRIEND_REALLOC datafriend_memory_realloc
#ifndef CONTAINERS_MALLOC
#define CONTAINERS_MALLOC DATAFRIEND_MALLOC
#endif
#ifndef CONTAINERS_CALLOC
#define CONTAINERS_CALLOC DATAFRIEND_CALLOC
#endif
#ifndef CONTAINERS_REALLOC
#define CONTAINERS_REALLOC DATAFRIEND_REALLOC
#endif
#else
#define DATAFRIEND_MALLOC malloc
#define DATAFRIEND_CALLOC calloc
#define DATAFRIEND_REALLOC realloc
#endif
#include "containers_map.h"
#include "containers_buffer.h"
typedef struct DatafriendBytes {
  const uint8_t *data;
  size_t size;
} DatafriendBytes;
typedef ContainersBuffer DatafriendWriter;
typedef struct DatafriendReader {
  DatafriendBytes data;
  bool failed;
} DatafriendReader;
static inline DatafriendBytes datafriend_span(const void *p, size_t n) {
  DatafriendBytes b = {(const uint8_t *)p, n};
  return b;
}
static inline DatafriendBytes datafriend_text(const char *s) {
  return datafriend_span(s, strlen(s));
}
static inline bool datafriend_equal(DatafriendBytes a, DatafriendBytes b) {
  return a.size == b.size && (!a.size || !memcmp(a.data, b.data, a.size));
}
static inline int datafriend_compare(DatafriendBytes a, DatafriendBytes b) {
  size_t n = a.size < b.size ? a.size : b.size;
  int c = n ? memcmp(a.data, b.data, n) : 0;
  return c ? c : (a.size > b.size) - (a.size < b.size);
}
static inline uint64_t datafriend_hash(DatafriendBytes b) {
  return XXH64(b.data, b.size, 0);
}
static inline bool datafriend_reserve(DatafriendWriter *w, size_t n) {
  return containers_buffer_reserve(w, n);
}
static inline void datafriend_append(DatafriendWriter *w, const void *p, size_t n) {
  containers_buffer_append(w, p, n);
}
static inline void datafriend_u8(DatafriendWriter *w, uint8_t x) {
  datafriend_append(w, &x, 1);
}
static inline void datafriend_store64(uint8_t p[8], uint64_t x) {
  for (unsigned i = 0; i < 8; ++i)
    p[i] = (uint8_t)(x >> (56 - 8 * i));
}
static inline void datafriend_u64(DatafriendWriter *w, uint64_t x) {
  uint8_t p[8];
  datafriend_store64(p, x);
  datafriend_append(w, p, 8);
}
static inline void datafriend_store32(uint8_t p[4], uint32_t x) {
  for (unsigned i = 0; i < 4; ++i)
    p[i] = (uint8_t)(x >> (24 - 8 * i));
}
static inline void datafriend_u32(DatafriendWriter *w, uint32_t x) {
  uint8_t p[4];
  datafriend_store32(p, x);
  datafriend_append(w, p, 4);
}
static inline void datafriend_blob(DatafriendWriter *w, DatafriendBytes b) {
  if (b.size > UINT32_MAX) {
    w->failed = true;
    return;
  }
  datafriend_u32(w, (uint32_t)b.size);
  datafriend_append(w, b.data, b.size);
}
static inline DatafriendBytes datafriend_written(const DatafriendWriter *w) {
  return datafriend_span(w->data, w->size);
}
static inline void datafriend_writer_free(DatafriendWriter *w) {
  containers_buffer_free(w);
}
static inline DatafriendBytes datafriend_take(DatafriendReader *r, size_t n) {
  if (r->failed || n > r->data.size) {
    r->failed = true;
    return datafriend_span(NULL, 0);
  }
  DatafriendBytes b = datafriend_span(r->data.data, n);
  if (n)
    r->data.data += n;
  r->data.size -= n;
  return b;
}
static inline uint8_t datafriend_read8(DatafriendReader *r) {
  DatafriendBytes b = datafriend_take(r, 1);
  return b.size ? b.data[0] : 0;
}
static inline uint32_t datafriend_read32(DatafriendReader *r) {
  uint32_t n = 0;
  for (unsigned i = 0; i < 4; ++i)
    n = n << 8 | datafriend_read8(r);
  return n;
}
static inline uint64_t datafriend_read64(DatafriendReader *r) {
  uint64_t n = 0;
  for (unsigned i = 0; i < 8; ++i)
    n = n << 8 | datafriend_read8(r);
  return n;
}
static inline uint64_t datafriend_integer(DatafriendBytes b) {
  DatafriendReader r = {b, false};
  return datafriend_read64(&r);
}
static inline DatafriendBytes datafriend_read_blob(DatafriendReader *r) {
  uint32_t n = datafriend_read32(r);
  return datafriend_take(r, n);
}
static inline uint32_t datafriend_count(DatafriendReader *r, size_t min) {
  uint32_t n = datafriend_read32(r);
  if (n > r->data.size / min) {
    r->failed = true;
    return 0;
  }
  return n;
}
static inline bool datafriend_end(DatafriendReader *r) {
  return !r->failed && !r->data.size;
}
static inline void datafriend_error(DatafriendBuffer *out, const char *message) {
  out->size = strlen(message);
  out->data = DATAFRIEND_MALLOC(out->size);
  if (out->data)
    memcpy(out->data, message, out->size);
  else
    out->size = 0;
}
static inline int datafriend_reply(DatafriendWriter *w, DatafriendBuffer *out) {
  if (w->failed) {
    datafriend_writer_free(w);
    datafriend_error(out, "out of memory");
    return 1;
  }
  out->data = w->data;
  out->size = w->size;
  memset(w, 0, sizeof(*w));
  return 0;
}
#endif
