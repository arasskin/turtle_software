#ifndef DRAWDO_UI_H
#define DRAWDO_UI_H
#include "drawdo_ui_ids.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One retained display list. A canvas is a cheap, scoped value in logical points.
 * Colors are 0xRRGGBBAA. The application owns state and decides when to rebuild. */
typedef struct {
  float x, y;
} DrawdoUiPoint;
typedef struct {
  float x, y, w, h;
} DrawdoUiRect;
typedef struct DrawdoUiScene DrawdoUiScene;
typedef struct {
  DrawdoUiScene *scene;
  DrawdoUiRect clip;
  float a, b, x, y, opacity;
  float pixel_scale; /* Backing pixels per scene point, independent of zoom. */
} DrawdoUiCanvas;
typedef struct {
  float x, y, u, v;
  uint32_t rgba;
  float extent;
} DrawdoUiVertex;
typedef struct {
  size_t first, count;
  DrawdoUiRect clip;
  uint32_t texture;
} DrawdoUiBatch;
struct DrawdoUiScene {
  DrawdoUiVertex *vertices;
  DrawdoUiBatch *batches;
  size_t count, capacity, length, batch_capacity;
  bool failed, dirty;
};
DrawdoUiCanvas drawdo_ui_begin_scene(DrawdoUiScene *, DrawdoUiRect viewport);
/* Supply the render target's scale to align untransformed text after translation.
 * The two-argument entry point leaves placement fractional for unknown targets. */
DrawdoUiCanvas drawdo_ui_begin_scene_scaled(DrawdoUiScene *, DrawdoUiRect viewport, float pixel_scale);
float drawdo_ui_pixel_align(float value, float pixel_scale);
DrawdoUiRect drawdo_ui_pixel_bounds(DrawdoUiRect, float pixel_scale);
void drawdo_ui_free_scene(DrawdoUiScene *);
DrawdoUiCanvas drawdo_ui_transform(DrawdoUiCanvas, float x, float y, float scale, float radians);
DrawdoUiCanvas drawdo_ui_clip(DrawdoUiCanvas, DrawdoUiRect local); /* axis-aligned screen scissor */
DrawdoUiPoint drawdo_ui_global(DrawdoUiCanvas, DrawdoUiPoint);
DrawdoUiPoint drawdo_ui_local(DrawdoUiCanvas, DrawdoUiPoint);
bool drawdo_ui_hit(DrawdoUiCanvas, DrawdoUiRect local, DrawdoUiPoint global);
void drawdo_ui_draw_rect(DrawdoUiCanvas, DrawdoUiRect, uint32_t);
void drawdo_ui_draw_gradient(DrawdoUiCanvas, DrawdoUiRect, uint32_t top, uint32_t bottom);
void drawdo_ui_draw_convex(DrawdoUiCanvas, const DrawdoUiPoint *, size_t, uint32_t);
void drawdo_ui_draw_dot(DrawdoUiCanvas, DrawdoUiPoint, float radius, uint32_t);
void drawdo_ui_draw_line(DrawdoUiCanvas, DrawdoUiPoint, DrawdoUiPoint, float width, uint32_t);
/* Start with a point and radius. Adjacent spans share an edge for translucent ink. */
typedef struct {
  DrawdoUiPoint point;
  float radius;
  DrawdoUiPoint direction;
} DrawdoUiStroke;
void drawdo_ui_stroke_to(DrawdoUiCanvas, DrawdoUiStroke *, DrawdoUiPoint, float radius, uint32_t);
void drawdo_ui_stroke_end(DrawdoUiCanvas, const DrawdoUiStroke *, uint32_t);
void drawdo_ui_draw_path(DrawdoUiCanvas, const DrawdoUiPoint *, size_t, float width, uint32_t);
void drawdo_ui_draw_sprite(DrawdoUiCanvas, uint32_t texture_view, DrawdoUiRect destination, DrawdoUiRect uv,
                    uint32_t tint);

typedef struct {
  uintptr_t id;
  DrawdoUiPoint start, last;
  float velocity;
  double began, moved;
  bool active, dragged;
} DrawdoUiPointer;
/* Capture one pointer through release. A second finger cannot steal it. */
bool drawdo_ui_down(DrawdoUiPointer *, uintptr_t id, DrawdoUiPoint, double now);
bool drawdo_ui_move(DrawdoUiPointer *, uintptr_t id, DrawdoUiPoint, double now, float slop);
bool drawdo_ui_up(DrawdoUiPointer *, uintptr_t id, double now);
typedef struct {
  float offset, velocity, limit;
} DrawdoUiScroll;
void drawdo_ui_scroll_to(DrawdoUiScroll *, float offset);
bool drawdo_ui_step(DrawdoUiScroll *, float seconds);
#endif
