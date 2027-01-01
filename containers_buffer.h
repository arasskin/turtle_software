#ifndef CONTAINERS_BUFFER_H
#define CONTAINERS_BUFFER_H
#include "containers_array.h"

/* Binary buffer with sticky allocation/overflow failure. Appends borrow input
 * outside the buffer (growth can relocate it). Clear retains capacity; free
 * releases it. Neither operation owns anything referenced by the bytes. */
typedef struct ContainersBuffer {
  uint8_t *data;
  size_t size, capacity;
  bool failed;
} ContainersBuffer;
static inline bool containers_buffer_reserve_limit(ContainersBuffer *b, size_t size, size_t limit) {
  if (b->failed)
    return false;
  if (size > limit) {
    b->failed = true;
    return false;
  }
  if (size && size < 64)
    size = limit < 64 ? limit : 64;
  if (!containers_array_reserve_limit(&b->data, &b->capacity, size, 1, limit)) {
    b->failed = true;
    return false;
  }
  return true;
}
static inline bool containers_buffer_reserve(ContainersBuffer *b, size_t size) {
  return containers_buffer_reserve_limit(b, size, SIZE_MAX);
}
static inline bool containers_buffer_append_limit(ContainersBuffer *b, const void *data, size_t size,
                                          size_t limit) {
  if (size > SIZE_MAX - b->size || !containers_buffer_reserve_limit(b, b->size + size, limit)) {
    b->failed = true;
    return false;
  }
  if (size)
    memcpy(b->data + b->size, data, size);
  b->size += size;
  return true;
}
static inline bool containers_buffer_append(ContainersBuffer *b, const void *data, size_t size) {
  return containers_buffer_append_limit(b, data, size, SIZE_MAX);
}
static inline void containers_buffer_clear(ContainersBuffer *b) {
  b->size = 0;
  b->failed = false;
}
static inline void containers_buffer_free(ContainersBuffer *b) {
  free(b->data);
  memset(b, 0, sizeof(*b));
}
#endif
