#ifndef DATAFRIEND_WEB_PROTOCOL_CODEC_H
#define DATAFRIEND_WEB_PROTOCOL_CODEC_H
#include "datafriend_web_protocol_base.h"
#include "containers_buffer.h"
enum {
  LB_MAX_FRAME = 8 * 1024 * 1024,
  LB_MAX_PACKET = LB_MAX_FRAME - 2048,
  LB_MAX_RECORDS = 1000000
};
typedef struct DatafriendWebProtocolBytes {
  const uint8_t *data;
  size_t size;
} DatafriendWebProtocolBytes;
typedef ContainersBuffer DatafriendWebProtocolBuffer;
typedef struct DatafriendWebProtocolReader {
  DatafriendWebProtocolBytes data;
  bool failed;
} DatafriendWebProtocolReader;
static inline DatafriendWebProtocolBytes datafriend_web_protocol_bytes_make(const void *p, size_t n) {
  DatafriendWebProtocolBytes b = {(const uint8_t *)p, n};
  return b;
}
static inline DatafriendWebProtocolBytes datafriend_web_protocol_buffer_bytes(const DatafriendWebProtocolBuffer *b) {
  return datafriend_web_protocol_bytes_make(b->data, b->size);
}
static inline void datafriend_web_protocol_buffer_free(DatafriendWebProtocolBuffer *b) { containers_buffer_free(b); }
static inline void datafriend_web_protocol_buffer_clear(DatafriendWebProtocolBuffer *b) { containers_buffer_clear(b); }
static inline bool datafriend_web_protocol_buffer_reserve(DatafriendWebProtocolBuffer *b, size_t n) {
  return containers_buffer_reserve_limit(b, n, LB_MAX_FRAME + 4);
}
static inline bool datafriend_web_protocol_append(DatafriendWebProtocolBuffer *b, const void *p, size_t n) {
  return containers_buffer_append_limit(b, p, n, LB_MAX_FRAME + 4);
}
static inline void datafriend_web_protocol_u8(DatafriendWebProtocolBuffer *b, uint8_t n) {
  datafriend_web_protocol_append(b, &n, 1);
}
static inline void datafriend_web_protocol_u32(DatafriendWebProtocolBuffer *b, uint32_t n) {
  uint8_t bytes[4];
  unsigned i;
  for (i = 0; i < 4; ++i)
    bytes[i] = (uint8_t)(n >> (24 - i * 8));
  datafriend_web_protocol_append(b, bytes, 4);
}
static inline void datafriend_web_protocol_u64(DatafriendWebProtocolBuffer *b, uint64_t n) {
  uint8_t bytes[8];
  unsigned i;
  for (i = 0; i < 8; ++i)
    bytes[i] = (uint8_t)(n >> (56 - i * 8));
  datafriend_web_protocol_append(b, bytes, 8);
}
static inline void datafriend_web_protocol_blob(DatafriendWebProtocolBuffer *b, DatafriendWebProtocolBytes data) {
  if (data.size > UINT32_MAX) {
    b->failed = true;
    return;
  }
  datafriend_web_protocol_u32(b, (uint32_t)data.size);
  datafriend_web_protocol_append(b, data.data, data.size);
}
static inline DatafriendWebProtocolBytes datafriend_web_protocol_take(DatafriendWebProtocolReader *r, size_t n) {
  DatafriendWebProtocolBytes out = CT_ZERO;
  if (r->failed || n > r->data.size) {
    r->failed = true;
    return out;
  }
  out = datafriend_web_protocol_bytes_make(r->data.data, n);
  if (n)
    r->data.data += n;
  r->data.size -= n;
  return out;
}
static inline uint8_t datafriend_web_protocol_read_u8(DatafriendWebProtocolReader *r) {
  DatafriendWebProtocolBytes b = datafriend_web_protocol_take(r, 1);
  return b.size ? b.data[0] : 0;
}
static inline uint32_t datafriend_web_protocol_read_u32(DatafriendWebProtocolReader *r) {
  uint32_t n = 0;
  unsigned i;
  for (i = 0; i < 4; ++i)
    n = (n << 8) | datafriend_web_protocol_read_u8(r);
  return n;
}
static inline uint64_t datafriend_web_protocol_read_u64(DatafriendWebProtocolReader *r) {
  uint64_t n = 0;
  unsigned i;
  for (i = 0; i < 8; ++i)
    n = (n << 8) | datafriend_web_protocol_read_u8(r);
  return n;
}
static inline DatafriendWebProtocolBytes datafriend_web_protocol_read_blob(DatafriendWebProtocolReader *r) {
  uint32_t n = datafriend_web_protocol_read_u32(r);
  return datafriend_web_protocol_take(r, n);
}
static inline bool datafriend_web_protocol_reader_end(DatafriendWebProtocolReader *r) {
  return !r->failed && r->data.size == 0;
}
static inline bool datafriend_web_protocol_bytes_equal(DatafriendWebProtocolBytes a, DatafriendWebProtocolBytes b) {
  return a.size == b.size && (!a.size || memcmp(a.data, b.data, a.size) == 0);
}
static inline uint64_t datafriend_web_protocol_integer(DatafriendWebProtocolBytes b) {
  DatafriendWebProtocolReader r = {b, false};
  return datafriend_web_protocol_read_u64(&r);
}
#ifdef __cplusplus
#include "datafriend_web_protocol_cpp_codec.h"
#endif
#endif
