#ifndef DRAWDO_UI_TEXT_CACHE_H
#define DRAWDO_UI_TEXT_CACHE_H
#include "containers_array.h"
typedef struct DrawdoUiCacheResource {
  int width, height;
  uint32_t image, view;
  int content_width;
  bool color;
} DrawdoUiCacheResource;
typedef struct {
  uint64_t style; // Zero for legacy labels
  float scale;
} DrawdoUiCacheFont;
typedef struct DrawdoUiCacheEntry {
  DrawdoUiCacheFont font;
  struct DrawdoUiCacheEntry *previous, *next, *hash_next;
  uint64_t hash, frame;
  size_t bytes;
  float pixels, ratio;
  int width, height;
  DrawdoUiCacheResource resource;
  char text[];
} DrawdoUiCacheEntry;
typedef struct DrawdoUiTextCache {
  DrawdoUiCacheEntry **buckets, *first, *last;
  size_t bucket_count, count, budget, limit, bytes, pinned_bytes, pinned_count;
  uint64_t frame;
  bool temporary;
  void (*release)(DrawdoUiCacheResource *);
} DrawdoUiTextCache;
typedef bool (*DrawdoUiCacheBuild)(void *, DrawdoUiCacheResource *);
DrawdoUiCacheResource *drawdo_ui_cache_find_font(DrawdoUiTextCache *, DrawdoUiCacheFont, const char *, float, float, int, int);
DrawdoUiCacheResource *drawdo_ui_cache_insert_font(DrawdoUiTextCache *, DrawdoUiCacheFont, const char *, float, float, int, int,
                                  size_t, DrawdoUiCacheBuild, void *);
void drawdo_ui_cache_init(DrawdoUiTextCache *, size_t, size_t, void (*)(DrawdoUiCacheResource *));
DrawdoUiCacheResource *drawdo_ui_cache_find(DrawdoUiTextCache *, const char *, float, float, int, int);
DrawdoUiCacheResource *drawdo_ui_cache_insert(DrawdoUiTextCache *, const char *, float, float, int, int, size_t,
                             DrawdoUiCacheBuild, void *);
size_t drawdo_ui_cache_begin_temporary(DrawdoUiTextCache *);
void drawdo_ui_cache_end_temporary(DrawdoUiTextCache *, size_t retained);
void drawdo_ui_cache_end_frame(DrawdoUiTextCache *);
void drawdo_ui_cache_clear(DrawdoUiTextCache *);
#endif
