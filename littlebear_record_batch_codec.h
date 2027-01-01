#ifndef LITTLEBEAR_RECORD_BATCH_CODEC_H
#define LITTLEBEAR_RECORD_BATCH_CODEC_H
#include "littlebear_codec.h"
#include "littlebear_index.h"
typedef struct LittlebearChange {
  LittlebearRecordId id;
  LittlebearBytes value;
  bool present;
} LittlebearChange;
typedef struct LittlebearRecordBatch {
  LittlebearChange *changes;
  size_t count, position;
  LittlebearBytes records_payload; /* borrows the request's copied payload */
} LittlebearRecordBatch;
static inline int littlebear_change_order(const void *a, const void *b) {
  LittlebearRecordId x = ((const LittlebearChange *)a)->id, y = ((const LittlebearChange *)b)->id;
  return (x > y) - (x < y);
}
static inline bool littlebear_decode_record_batch(LittlebearRecordBatch *t, LittlebearBytes payload) {
  LittlebearReader r = {payload, false};
  uint32_t count;
  size_t i;
  t->records_payload = r.data;
  count = littlebear_read_u32(&r);
  if (r.failed || count > LB_MAX_RECORDS || count > r.data.size / (sizeof(LittlebearRecordId) + 1))
    return false;
  if (count) {
    t->changes = (LittlebearChange *)calloc(count, sizeof(*t->changes));
    if (!t->changes)
      return false;
  }
  t->count = count;
  for (i = 0; i < count; ++i) {
    LittlebearChange *c = &t->changes[i];
    const uint8_t *key = r.data.data;
    c->id = littlebear_read_id(&r);
    uint8_t present = littlebear_read_u8(&r);
    if (present > 1)
      return false;
    c->present = present != 0;
    if (c->present) {
      XXH64_state_t hash;
      c->value = littlebear_read_blob(&r);
      if (c->value.size < 8 || c->value.size > 65535)
        return false;
      XXH64_reset(&hash, 0);
      XXH64_update(&hash, key, sizeof(c->id));
      XXH64_update(&hash, c->value.data + 8, c->value.size - 8);
      if (littlebear_integer(c->value) != XXH64_digest(&hash))
        return false;
    }
  }
  if (!littlebear_reader_end(&r))
    return false;
  if (count > 1)
    qsort(t->changes, count, sizeof(*t->changes), littlebear_change_order);
  for (i = 1; i < count; ++i)
    if (t->changes[i - 1].id == t->changes[i].id)
      return false;
  return true;
}
#endif
