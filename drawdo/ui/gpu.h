#ifndef DRAWDO_UI_GPU_H
#define DRAWDO_UI_GPU_H
#include "ui.h"
/* One Sokol context. Repaint the last scene each frame, rebuild only on change.
 * Textures returned by drawdo_text are pinned until the next drawdo_text_begin. */
typedef struct {
  uint32_t view;
  float w, h, content_width; /* Laid-out text can be narrower than the texture. */
  bool color;                /* Intrinsic glyph colors alongside tintable foreground. */
} ui_label;
typedef struct {
  uint32_t image, view;
} ui_image;
/* Upload premultiplied RGBA8 pixels. Keep the image alive while its scene is drawn. */
ui_image drawdo_upload(const uint8_t *pixels, int width, int height);
void drawdo_destroy_image(ui_image *);
/* drawdo_render_to_texture opens and closes an offscreen pass before the display
 * pass. Use drawdo_draw_texture to add the result to a scene. The caller owns
 * the target and releases it with drawdo_destroy_texture. */
typedef struct {
  ui_image texture;
  uint32_t attachment;
  int width, height;
} ui_target;
bool drawdo_render_to_texture(ui_target *, const ui_scene *, int width, int height, float scale);
/* Repaint a half-open rectangle of backing pixels (top-left origin).
 * Supply the complete scene. A new or resized target always paints in full. */
typedef struct { int left, top, right, bottom; } ui_pixel_rect;
bool drawdo_repaint_texture(ui_target *, const ui_scene *, int width, int height, float scale, ui_pixel_rect);
void drawdo_draw_texture(ui_canvas, const ui_target *, ui_rect);
void drawdo_destroy_texture(ui_target *);
bool drawdo_gpu_open(void);
void drawdo_gpu_close(void);
void drawdo_text_begin(void);
/* One non-nesting scope between finishing the display list and submitting
 * it. Submit all temporary labels to offscreen targets before ending it. */
size_t drawdo_text_begin_temporary(void);
void drawdo_text_end_temporary(size_t retained);
bool drawdo_text(ui_label *, const char *, float font, float scale, float width, float height);
bool drawdo_text_face(ui_label *, const char *, float, float, float, float, bool alternate);
/* Keep wrapping, glyph metrics and label size at layout_scale. Only the
 * backing texture is reduced to the target pixels per logical point. */
bool drawdo_text_scaled(ui_label *, const char *, float font, float layout_scale, float width,
                    float height, bool alternate, float target_scale);
void drawdo_draw_label(ui_canvas, ui_label, float x, float y, uint32_t tint);
/* Call inside the display pass. The caller opens and closes that pass. */
bool drawdo_render_to_screen(ui_scene *, float pixel_width, float pixel_height, float scale);

#include "font.h"
bool drawdo_text_styled(ui_label *, const char *, ui_font, float scale, float width, float height);
#endif
