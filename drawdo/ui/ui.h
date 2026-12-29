#ifndef DRAWDO_UI_H
#define DRAWDO_UI_H
#include "ids.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One retained display list. A canvas is a cheap, scoped value in logical points.
 * Colors are 0xRRGGBBAA. The application owns state and decides when to rebuild. */
typedef struct {
  float x, y;
} ui_point;
typedef struct {
  float x, y, w, h;
} ui_rect;
typedef struct ui_scene ui_scene;
typedef struct {
  ui_scene *scene;
  ui_rect clip;
  float a, b, x, y, opacity;
  float pixel_scale; /* Backing pixels per scene point, independent of zoom. */
} ui_canvas;
typedef struct {
  float x, y, u, v;
  uint32_t rgba;
  float extent;
} ui_vertex;
typedef struct {
  size_t first, count;
  ui_rect clip;
  uint32_t texture;
} ui_batch;
struct ui_scene {
  ui_vertex *vertices;
  ui_batch *batches;
  size_t count, capacity, length, batch_capacity;
  bool failed, dirty;
};
ui_canvas drawdo_begin_scene(ui_scene *, ui_rect viewport);
/* Supply the render target's scale to align untransformed text after translation.
 * The two-argument entry point leaves placement fractional for unknown targets. */
ui_canvas drawdo_begin_scene_scaled(ui_scene *, ui_rect viewport, float pixel_scale);
float drawdo_pixel_align(float value, float pixel_scale);
ui_rect drawdo_pixel_bounds(ui_rect, float pixel_scale);
void drawdo_free_scene(ui_scene *);
ui_canvas drawdo_transform(ui_canvas, float x, float y, float scale, float radians);
ui_canvas drawdo_clip(ui_canvas, ui_rect local); /* axis-aligned screen scissor */
ui_point drawdo_global(ui_canvas, ui_point);
ui_point drawdo_local(ui_canvas, ui_point);
bool drawdo_hit(ui_canvas, ui_rect local, ui_point global);
void drawdo_draw_rect(ui_canvas, ui_rect, uint32_t);
void drawdo_draw_gradient(ui_canvas, ui_rect, uint32_t top, uint32_t bottom);
void drawdo_draw_convex(ui_canvas, const ui_point *, size_t, uint32_t);
void drawdo_draw_dot(ui_canvas, ui_point, float radius, uint32_t);
void drawdo_draw_line(ui_canvas, ui_point, ui_point, float width, uint32_t);
/* Start with a point and radius. Adjacent spans share an edge for translucent ink. */
typedef struct {
  ui_point point;
  float radius;
  ui_point direction;
} ui_stroke;
void drawdo_stroke_to(ui_canvas, ui_stroke *, ui_point, float radius, uint32_t);
void drawdo_stroke_end(ui_canvas, const ui_stroke *, uint32_t);
void drawdo_draw_path(ui_canvas, const ui_point *, size_t, float width, uint32_t);
void drawdo_draw_sprite(ui_canvas, uint32_t texture_view, ui_rect destination, ui_rect uv,
                    uint32_t tint);

typedef struct {
  uintptr_t id;
  ui_point start, last;
  float velocity;
  double began, moved;
  bool active, dragged;
} ui_pointer;
/* Capture one pointer through release. A second finger cannot steal it. */
bool drawdo_down(ui_pointer *, uintptr_t id, ui_point, double now);
bool drawdo_move(ui_pointer *, uintptr_t id, ui_point, double now, float slop);
bool drawdo_up(ui_pointer *, uintptr_t id, double now);
typedef struct {
  float offset, velocity, limit;
} ui_scroll;
void drawdo_scroll_to(ui_scroll *, float offset);
bool drawdo_step(ui_scroll *, float seconds);
#endif
