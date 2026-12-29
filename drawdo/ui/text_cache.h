#ifndef APP_TEXT_CACHE_H
#define APP_TEXT_CACHE_H
#include "containers/array.h"
typedef struct cache_resource {
  int width, height;
  uint32_t image, view;
  int content_width;
  bool color;
} cache_resource;
typedef struct {
  uint64_t style; // Zero for legacy labels
  float scale;
} cache_font;
typedef struct cache_entry {
  cache_font font;
  struct cache_entry *previous, *next, *hash_next;
  uint64_t hash, frame;
  size_t bytes;
  float pixels, ratio;
  int width, height;
  cache_resource resource;
  char text[];
} cache_entry;
typedef struct text_cache {
  cache_entry **buckets, *first, *last;
  size_t bucket_count, count, budget, limit, bytes, pinned_bytes, pinned_count;
  uint64_t frame;
  bool temporary;
  void (*release)(cache_resource *);
} text_cache;
typedef bool (*cache_build)(void *, cache_resource *);
cache_resource *drawdo_cache_find_font(text_cache *, cache_font, const char *, float, float, int, int);
cache_resource *drawdo_cache_insert_font(text_cache *, cache_font, const char *, float, float, int, int,
                                  size_t, cache_build, void *);
void drawdo_cache_init(text_cache *, size_t, size_t, void (*)(cache_resource *));
cache_resource *drawdo_cache_find(text_cache *, const char *, float, float, int, int);
cache_resource *drawdo_cache_insert(text_cache *, const char *, float, float, int, int, size_t,
                             cache_build, void *);
size_t drawdo_cache_begin_temporary(text_cache *);
void drawdo_cache_end_temporary(text_cache *, size_t retained);
void drawdo_cache_end_frame(text_cache *);
void drawdo_cache_clear(text_cache *);
#endif
