#ifndef DRAWDO_UI_RASTER_H
#define DRAWDO_UI_RASTER_H
#include "containers_array.h"
typedef struct DrawdoUiTextBitmap {
  int width, height;               /* Dimensions of the pixel buffer. */
  int layout_width, layout_height; /* Before scaling the bitmap. */
  uint8_t *pixels;
  size_t size;
  int content_width;
  bool color;
} DrawdoUiTextBitmap;
/* ASCII can go straight to an alpha surface. For other text the native
 * renderer draws the foreground in magenta so intrinsic glyph colors can
 * be distinguished from tintable text, including white emoji details.
 * Compact a monochrome RGBA result in place before upload. */
static inline void drawdo_ui_text_compact(DrawdoUiTextBitmap *b) {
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
bool drawdo_ui_text_raster_init(void);
/* Height zero: ellipsized label. Positive height: wrapped paragraph, clipped to
 * the viewport, using the same metrics as the native multiline editor. */
bool drawdo_ui_text_raster_render(const char *, float, int width, int height, bool alternate, float ratio,
                        DrawdoUiTextBitmap *);
void drawdo_ui_text_raster_shutdown(void);

#include "drawdo_ui_font.h"
bool drawdo_ui_text_raster_styled(const char *, DrawdoUiFont, float scale, int width, int height, DrawdoUiTextBitmap *);
#endif
