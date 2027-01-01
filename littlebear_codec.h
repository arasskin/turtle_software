#ifndef LITTLEBEAR_CODEC_H
#define LITTLEBEAR_CODEC_H
#include "littlebear_models.h"
#include "littlebear_record_id.h"
typedef struct LittlebearReader {
  LittlebearBytes data;
  bool failed;
} LittlebearReader;
static inline void littlebear_buffer_free(LittlebearBuffer *b) { containers_buffer_free(b); }
static inline void littlebear_buffer_clear(LittlebearBuffer *b) { containers_buffer_clear(b); }
static inline bool littlebear_buffer_reserve(LittlebearBuffer *b, size_t n) {
  return containers_buffer_reserve_limit(b, n, LB_MAX_FRAME + 4);
}
static inline bool littlebear_append(LittlebearBuffer *b, const void *p, size_t n) {
  return containers_buffer_append_limit(b, p, n, LB_MAX_FRAME + 4);
}
static inline void littlebear_u8(LittlebearBuffer *b, uint8_t n) {
  littlebear_append(b, &n, 1);
}
static inline void littlebear_u32(LittlebearBuffer *b, uint32_t n) {
  uint8_t bytes[4];
  unsigned i;
  for (i = 0; i < 4; ++i)
    bytes[i] = (uint8_t)(n >> (24 - i * 8));
  littlebear_append(b, bytes, 4);
}
static inline void littlebear_u64(LittlebearBuffer *b, uint64_t n) {
  uint8_t bytes[8];
  unsigned i;
  for (i = 0; i < 8; ++i)
    bytes[i] = (uint8_t)(n >> (56 - i * 8));
  littlebear_append(b, bytes, 8);
}
static inline void littlebear_blob(LittlebearBuffer *b, LittlebearBytes data) {
  if (data.size > UINT32_MAX) {
    b->failed = true;
    return;
  }
  littlebear_u32(b, (uint32_t)data.size);
  littlebear_append(b, data.data, data.size);
}
static inline LittlebearBytes littlebear_take(LittlebearReader *r, size_t n) {
  LittlebearBytes out = CT_ZERO;
  if (r->failed || n > r->data.size) {
    r->failed = true;
    return out;
  }
  out = littlebear_bytes_make(r->data.data, n);
  if (n)
    r->data.data += n;
  r->data.size -= n;
  return out;
}
static inline uint8_t littlebear_read_u8(LittlebearReader *r) {
  LittlebearBytes b = littlebear_take(r, 1);
  return b.size ? b.data[0] : 0;
}
static inline uint32_t littlebear_read_u32(LittlebearReader *r) {
  uint32_t n = 0;
  unsigned i;
  for (i = 0; i < 4; ++i)
    n = (n << 8) | littlebear_read_u8(r);
  return n;
}
static inline uint64_t littlebear_read_u64(LittlebearReader *r) {
  uint64_t n = 0;
  unsigned i;
  for (i = 0; i < 8; ++i)
    n = (n << 8) | littlebear_read_u8(r);
  return n;
}
static inline LittlebearRecordId littlebear_read_id(LittlebearReader *r) {
#ifdef LB_MEMBER_IDS
  uint64_t primary = littlebear_read_u64(r);
  return littlebear_pair(primary, littlebear_read_u64(r));
#else
  return littlebear_read_u64(r);
#endif
}
static inline void littlebear_write_id(LittlebearBuffer *b, LittlebearRecordId id) {
#ifdef LB_MEMBER_IDS
  littlebear_u64(b, id >> 64);
#endif
  littlebear_u64(b, (uint64_t)id);
}
static inline LittlebearBytes littlebear_read_blob(LittlebearReader *r) {
  uint32_t n = littlebear_read_u32(r);
  return littlebear_take(r, n);
}
static inline bool littlebear_reader_end(LittlebearReader *r) {
  return !r->failed && r->data.size == 0;
}
static inline uint64_t littlebear_integer(LittlebearBytes b) {
  LittlebearReader r = {b, false};
  return littlebear_read_u64(&r);
}
static inline void littlebear_reply_header(LittlebearBuffer *out, uint8_t status, uint64_t epoch,
                                   uint64_t revision) {
  littlebear_buffer_clear(out);
  littlebear_u8(out, status);
  littlebear_u64(out, epoch);
  littlebear_u64(out, revision);
}
static inline void littlebear_reply_rejected(LittlebearBuffer *out) {
  littlebear_reply_header(out, lb_status_rejected, 0, 0);
  littlebear_blob(out, littlebear_bytes_make("request rejected", 16));
}
#endif
