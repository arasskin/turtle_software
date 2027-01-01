#include "drawdo_ui_text_cache.h"
static uint64_t drawdo_ui_key_hash(DrawdoUiCacheFont font, const char *text, float pixels, float ratio, int width, int height) {
  uint64_t h = UINT64_C(14695981039346656037);
  for (const unsigned char *s = (const unsigned char *)text; *s; s++) {
    h ^= *s;
    h *= UINT64_C(1099511628211);
  }
  uint32_t bits;
  if (pixels == 0)
    pixels = 0;
  memcpy(&bits, &pixels, 4);
  h ^= bits;
  h *= UINT64_C(1099511628211);
  memcpy(&bits, &ratio, 4);
  h ^= bits;
  h *= UINT64_C(1099511628211);
  h ^= (uint32_t)width;
  h *= UINT64_C(1099511628211);
  h ^= (uint32_t)height;
  h = (h ^ font.style) * UINT64_C(1099511628211);
  memcpy(&bits, &font.scale, 4);
  return h ^ bits;
}
void drawdo_ui_cache_init(DrawdoUiTextCache *c, size_t budget, size_t limit, void (*release)(DrawdoUiCacheResource *)) {
  *c = (DrawdoUiTextCache){0};
  c->budget = budget;
  c->limit = limit;
  c->frame = 1;
  c->release = release;
}
static void drawdo_ui_unlink_lru(DrawdoUiTextCache *c, DrawdoUiCacheEntry *e) {
  if (e->previous)
    e->previous->next = e->next;
  else
    c->first = e->next;
  if (e->next)
    e->next->previous = e->previous;
  else
    c->last = e->previous;
}
static void drawdo_ui_prepend(DrawdoUiTextCache *c, DrawdoUiCacheEntry *e) {
  e->previous = NULL;
  e->next = c->first;
  if (c->first)
    c->first->previous = e;
  else
    c->last = e;
  c->first = e;
}
DrawdoUiCacheResource *drawdo_ui_cache_find_font(DrawdoUiTextCache *c, DrawdoUiCacheFont font, const char *text, float pixels, float ratio, int width,
                           int height) {
  if (!c->bucket_count)
    return NULL;
  uint64_t hash = drawdo_ui_key_hash(font, text, pixels, ratio, width, height);
  for (DrawdoUiCacheEntry *e = c->buckets[hash & (c->bucket_count - 1)]; e; e = e->hash_next)
    if (e->hash == hash && e->font.style == font.style && e->font.scale == font.scale &&
         e->pixels == pixels && e->ratio == ratio && e->width == width &&
        e->height == height && !strcmp(e->text, text)) {
      if (c->temporary && e->frame == c->frame)
        return &e->resource;
      if (e->frame != c->frame) {
        e->frame = c->frame;
        c->pinned_bytes += e->bytes;
        c->pinned_count++;
      }
      drawdo_ui_unlink_lru(c, e);
      drawdo_ui_prepend(c, e);
      return &e->resource;
    }
  return NULL;
}
static void drawdo_ui_erase(DrawdoUiTextCache *c, DrawdoUiCacheEntry *e) {
  DrawdoUiCacheEntry **slot = &c->buckets[e->hash & (c->bucket_count - 1)];
  while (*slot != e)
    slot = &(*slot)->hash_next;
  *slot = e->hash_next;
  drawdo_ui_unlink_lru(c, e);
  c->bytes -= e->bytes;
  c->count--;
  if (c->release)
    c->release(&e->resource);
  free(e);
}
static bool drawdo_ui_grow(DrawdoUiTextCache *c) {
  if (c->bucket_count && c->count + 1 <= c->bucket_count * 3 / 4)
    return true;
  size_t n = c->bucket_count ? c->bucket_count * 2 : 16;
  if (n < c->bucket_count || n > SIZE_MAX / sizeof(DrawdoUiCacheEntry *))
    return false;
  DrawdoUiCacheEntry **b = calloc(n, sizeof(*b));
  if (!b)
    return false;
  for (DrawdoUiCacheEntry *e = c->first; e; e = e->next) {
    size_t i = e->hash & (n - 1);
    e->hash_next = b[i];
    b[i] = e;
  }
  free(c->buckets);
  c->buckets = b;
  c->bucket_count = n;
  return true;
}
DrawdoUiCacheResource *drawdo_ui_cache_insert_font(DrawdoUiTextCache *c, DrawdoUiCacheFont font, const char *text, float pixels, float ratio, int width,
                             int height, size_t bytes, DrawdoUiCacheBuild build, void *ctx) {
  DrawdoUiCacheResource *hit = drawdo_ui_cache_find_font(c, font, text, pixels, ratio, width, height);
  if (hit)
    return hit;
  if (bytes > c->budget - c->pinned_bytes || c->pinned_count >= c->limit || !drawdo_ui_grow(c))
    return NULL;
  size_t n = strlen(text);
  if (n > SIZE_MAX - sizeof(DrawdoUiCacheEntry) - 1)
    return NULL;
  DrawdoUiCacheEntry *e = calloc(1, sizeof(*e) + n + 1);
  if (!e)
    return NULL;
  DrawdoUiCacheEntry *old = c->last;
  while (c->bytes > c->budget - bytes || c->count >= c->limit) {
    // A retained scene can outlive newer, speculative labels.
    while (old->frame == c->frame)
      old = old->previous;
    DrawdoUiCacheEntry *previous = old->previous;
    drawdo_ui_erase(c, old);
    old = previous;
  }
  if (!build(ctx, &e->resource)) {
    if (c->release)
      c->release(&e->resource);
    free(e);
    return NULL;
  }
  memcpy(e->text, text, n + 1);
  e->hash = drawdo_ui_key_hash(font, text, pixels, ratio, width, height);
  e->font = font;
  e->pixels = pixels;
  e->ratio = ratio;
  e->width = width;
  e->height = height;
  e->bytes = bytes;
  e->frame = c->frame;
  size_t i = e->hash & (c->bucket_count - 1);
  e->hash_next = c->buckets[i];
  c->buckets[i] = e;
  drawdo_ui_prepend(c, e);
  c->count++;
  c->bytes += bytes;
  c->pinned_bytes += bytes;
  c->pinned_count++;
  return &e->resource;
}
/* While preparing offscreen images, only newly pinned entries move to the
 * front. Release those pins after submission without retiring the live scene. */
size_t drawdo_ui_cache_begin_temporary(DrawdoUiTextCache *c) {
  c->temporary = true;
  return c->pinned_count;
}
void drawdo_ui_cache_end_temporary(DrawdoUiTextCache *c, size_t retained) {
  for (DrawdoUiCacheEntry *e = c->first; c->pinned_count > retained; e = e->next) {
    e->frame = 0;
    c->pinned_bytes -= e->bytes;
    c->pinned_count--;
  }
  c->temporary = false;
}
void drawdo_ui_cache_end_frame(DrawdoUiTextCache *c) {
  c->pinned_bytes = c->pinned_count = 0;
  if (++c->frame == 0) {
    for (DrawdoUiCacheEntry *e = c->first; e; e = e->next)
      e->frame = 0;
    c->frame = 1;
  }
}
void drawdo_ui_cache_clear(DrawdoUiTextCache *c) {
  while (c->last)
    drawdo_ui_erase(c, c->last);
  free(c->buckets);
  c->buckets = NULL;
  c->bucket_count = 0;
  drawdo_ui_cache_end_frame(c);
}

DrawdoUiCacheResource *drawdo_ui_cache_find(DrawdoUiTextCache *c, const char *text, float pixels, float ratio, int width,
                           int height) {
  return drawdo_ui_cache_find_font(c, (DrawdoUiCacheFont){0}, text, pixels, ratio, width, height);
}
DrawdoUiCacheResource *drawdo_ui_cache_insert(DrawdoUiTextCache *c, const char *text, float pixels, float ratio, int width,
                             int height, size_t bytes, DrawdoUiCacheBuild build, void *ctx) {
  return drawdo_ui_cache_insert_font(c, (DrawdoUiCacheFont){0}, text, pixels, ratio, width, height, bytes, build, ctx);
}
