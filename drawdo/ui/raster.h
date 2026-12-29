#ifndef APP_TEXT_RASTER_H
#define APP_TEXT_RASTER_H
#include "containers/array.h"
typedef struct text_bitmap {
  int width, height;               /* Dimensions of the pixel buffer. */
  int layout_width, layout_height; /* Before scaling the bitmap. */
  uint8_t *pixels;
  size_t size;
  int content_width;
  bool color;
} text_bitmap;
/* ASCII can go straight to an alpha surface. For other text the native
 * renderer draws the foreground in magenta so intrinsic glyph colors can
 * be distinguished from tintable text, including white emoji details.
 * Compact a monochrome RGBA result in place before upload. */
static inline void drawdo_text_compact(text_bitmap *b) {
  if (!b->color)
    return;
  size_t n = b->size / 4;
  for (size_t i = 0; i < n; i++) {
    const uint8_t *p = b->pixels + 4 * i;
    if (p[0] != p[3] || p[1] != 0 || p[2] != p[3])
      return;
  }
  for (size_t i = 0; i < n; i++)
    b->pixels[i] = b->pixels[4 * i + 3];
  b->size = n;
  b->color = false;
}
bool drawdo_text_raster_init(void);
/* Height zero: ellipsized label. Positive height: wrapped paragraph, clipped to
 * the viewport, using the same metrics as the native multiline editor. */
bool drawdo_text_raster_render(const char *, float, int width, int height, bool alternate, float ratio,
                        text_bitmap *);
void drawdo_text_raster_shutdown(void);

#include "font.h"
bool drawdo_text_raster_styled(const char *, ui_font, float scale, int width, int height, text_bitmap *);
#endif
