#ifndef CONTAINERS_BYTES_H
#define CONTAINERS_BYTES_H
#include "containers_array.h"
#include <stdint.h>
#include <string.h>
typedef struct ContainersBytes {
  uint8_t *data;
  size_t size, capacity;
} ContainersBytes;
static inline bool containers_bytes_append(ContainersBytes *b, const void *p, size_t n) {
  if (b->size == SIZE_MAX || n > SIZE_MAX - b->size - 1 ||
      !containers_array_reserve(&b->data, &b->capacity, b->size + n + 1, 1))
    return false;
  if (n)
    memcpy(b->data + b->size, p, n);
  b->size += n;
  b->data[b->size] = 0;
  return true;
}
/* Input must not alias the buffer. Failure preserves its contents. */
static inline bool containers_bytes_set(ContainersBytes *b, const char *p, size_t n) {
  if (n == SIZE_MAX || !containers_array_reserve(&b->data, &b->capacity, n + 1, 1))
    return false;
  if (n)
    memcpy(b->data, p, n);
  b->size = n;
  b->data[n] = 0;
  return true;
}
static inline const char *containers_bytes_string(const ContainersBytes *b) {
  return b->data ? (const char *)b->data : "";
}
static inline void containers_bytes_free(ContainersBytes *b) {
  free(b->data);
  memset(b, 0, sizeof(*b));
}
#endif
