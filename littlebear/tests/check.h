#ifndef LB_TEST_CHECK_H
#define LB_TEST_CHECK_H
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char test_context[160];
#define CHECK(condition)                                                                           \
  do {                                                                                             \
    if (!(condition)) {                                                                            \
      fprintf(stderr, "%s:%d: check failed: %s\n%s\n", __FILE__, __LINE__, #condition,             \
              test_context);                                                                       \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* Same deterministic MT19937-64 stream as the original model tests. */
typedef struct {
  uint64_t words[312];
  size_t position;
} generator;
static inline generator seeded(uint64_t seed) {
  generator g = {{seed}, 312};
  for (size_t i = 1; i < 312; i++) {
    uint64_t prev = g.words[i - 1];
    g.words[i] = 6364136223846793005ULL * (prev ^ (prev >> 62)) + i;
  }
  return g;
}
static inline uint64_t draw(generator *g) {
  if (g->position == 312) {
    for (size_t i = 0; i < 312; i++) {
      uint64_t x = (g->words[i] & ~0x7fffffffULL) | (g->words[(i + 1) % 312] & 0x7fffffffULL);
      g->words[i] = g->words[(i + 156) % 312] ^ (x >> 1) ^ ((x & 1) ? 0xb5026f5aa96619e9ULL : 0);
    }
    g->position = 0;
  }
  uint64_t x = g->words[g->position++];
  x ^= (x >> 29) & 0x5555555555555555ULL;
  x ^= (x << 17) & 0x71d67fffeda60000ULL;
  x ^= (x << 37) & 0xfff7eee000000000ULL;
  return x ^ (x >> 43);
}
static inline void *aligned_memory(size_t alignment, size_t bytes) {
  void *p = NULL;
  if (!alignment)
    return malloc(bytes);
  return posix_memalign(&p, alignment, bytes) ? NULL : p;
}
#endif
