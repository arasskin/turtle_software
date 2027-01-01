#ifndef DRAWDO_UI_GPU_H
#define DRAWDO_UI_GPU_H
#include "drawdo_ui.h"
/* One Sokol context. Repaint the last scene each frame, rebuild only on change.
 * Textures returned by drawdo_ui_text are pinned until the next drawdo_ui_text_begin. */
typedef struct {
  uint32_t view;
  float w, h, content_width; /* Laid-out text can be narrower than the texture. */
  bool color;                /* Intrinsic glyph colors alongside tintable foreground. */
} DrawdoUiLabel;
typedef struct {
  uint32_t image, view;
} DrawdoUiImage;
/* Upload premultiplied RGBA8 pixels. Keep the image alive while its scene is drawn. */
DrawdoUiImage drawdo_ui_upload(const uint8_t *pixels, int width, int height);
void drawdo_ui_destroy_image(DrawdoUiImage *);
/* drawdo_ui_render_to_texture opens and closes an offscreen pass before the display
 * pass. Use drawdo_ui_draw_texture to add the result to a scene. The caller owns
 * the target and releases it with drawdo_ui_destroy_texture. */
typedef struct {
  DrawdoUiImage texture;
  uint32_t attachment;
  int width, height;
} DrawdoUiTarget;
bool drawdo_ui_render_to_texture(DrawdoUiTarget *, const DrawdoUiScene *, int width, int height, float scale);
/* Repaint a half-open rectangle of backing pixels (top-left origin).
 * Supply the complete scene. A new or resized target always paints in full. */
typedef struct { int left, top, right, bottom; } DrawdoUiPixelRect;
bool drawdo_ui_repaint_texture(DrawdoUiTarget *, const DrawdoUiScene *, int width, int height, float scale, DrawdoUiPixelRect);
void drawdo_ui_draw_texture(DrawdoUiCanvas, const DrawdoUiTarget *, DrawdoUiRect);
void drawdo_ui_destroy_texture(DrawdoUiTarget *);
bool drawdo_ui_gpu_open(void);
void drawdo_ui_gpu_close(void);
void drawdo_ui_text_begin(void);
/* One non-nesting scope between finishing the display list and submitting
 * it. Submit all temporary labels to offscreen targets before ending it. */
size_t drawdo_ui_text_begin_temporary(void);
void drawdo_ui_text_end_temporary(size_t retained);
bool drawdo_ui_text(DrawdoUiLabel *, const char *, float font, float scale, float width, float height);
bool drawdo_ui_text_face(DrawdoUiLabel *, const char *, float, float, float, float, bool alternate);
/* Keep wrapping, glyph metrics and label size at layout_scale. Only the
 * backing texture is reduced to the target pixels per logical point. */
bool drawdo_ui_text_scaled(DrawdoUiLabel *, const char *, float font, float layout_scale, float width,
                    float height, bool alternate, float target_scale);
void drawdo_ui_draw_label(DrawdoUiCanvas, DrawdoUiLabel, float x, float y, uint32_t tint);
/* Call inside the display pass. The caller opens and closes that pass. */
bool drawdo_ui_render_to_screen(DrawdoUiScene *, float pixel_width, float pixel_height, float scale);

#include "drawdo_ui_font.h"
bool drawdo_ui_text_styled(DrawdoUiLabel *, const char *, DrawdoUiFont, float scale, float width, float height);
#endif
