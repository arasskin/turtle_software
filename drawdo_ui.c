#include "drawdo_ui.h"
#include "drawdo_ui_gpu.h"
#include "containers_array.h"
#include <math.h>

DrawdoUiCanvas drawdo_ui_begin_scene(DrawdoUiScene *s, DrawdoUiRect viewport) {
  s->count = s->length = 0;
  s->failed = false;
  s->dirty = true;
  return (DrawdoUiCanvas){.scene = s, .clip = viewport, .a = 1, .opacity = 1};
}
DrawdoUiCanvas drawdo_ui_begin_scene_scaled(DrawdoUiScene *s, DrawdoUiRect viewport, float pixel_scale) {
  DrawdoUiCanvas c = drawdo_ui_begin_scene(s, viewport);
  c.pixel_scale = pixel_scale > 0 && isfinite(pixel_scale) ? pixel_scale : 1;
  return c;
}
float drawdo_ui_pixel_align(float value, float scale) {
  return scale > 0 && isfinite(scale) ? floorf(value * scale + .5f) / scale : value;
}
DrawdoUiRect drawdo_ui_pixel_bounds(DrawdoUiRect r, float scale) {
  /* Align shared edges once, even for adjacent panes with fractional widths. */
  float x = drawdo_ui_pixel_align(r.x, scale), y = drawdo_ui_pixel_align(r.y, scale);
  return (DrawdoUiRect){x, y, drawdo_ui_pixel_align(r.x + r.w, scale) - x,
                         drawdo_ui_pixel_align(r.y + r.h, scale) - y};
}
void drawdo_ui_free_scene(DrawdoUiScene *s) {
  free(s->vertices);
  free(s->batches);
  *s = (DrawdoUiScene){0};
}
DrawdoUiPoint drawdo_ui_global(DrawdoUiCanvas c, DrawdoUiPoint p) {
  return (DrawdoUiPoint){c.x + c.a * p.x - c.b * p.y, c.y + c.b * p.x + c.a * p.y};
}
DrawdoUiPoint drawdo_ui_local(DrawdoUiCanvas c, DrawdoUiPoint p) {
  float x = p.x - c.x, y = p.y - c.y, d = c.a * c.a + c.b * c.b;
  return (DrawdoUiPoint){(c.a * x + c.b * y) / d, (c.a * y - c.b * x) / d};
}
DrawdoUiCanvas drawdo_ui_transform(DrawdoUiCanvas c, float x, float y, float scale, float angle) {
  DrawdoUiPoint p = drawdo_ui_global(c, (DrawdoUiPoint){x, y});
  float a = scale * cosf(angle), b = scale * sinf(angle);
  return (DrawdoUiCanvas){c.scene, c.clip, c.a * a - c.b * b, c.b * a + c.a * b, p.x, p.y,
                     c.opacity, c.pixel_scale};
}
DrawdoUiCanvas drawdo_ui_clip(DrawdoUiCanvas c, DrawdoUiRect r) {
  DrawdoUiPoint center = drawdo_ui_global(c, (DrawdoUiPoint){r.x + r.w / 2, r.y + r.h / 2});
  float w = (fabsf(c.a * r.w) + fabsf(c.b * r.h)) / 2;
  float h = (fabsf(c.a * r.h) + fabsf(c.b * r.w)) / 2;
  float x = fmaxf(c.clip.x, center.x - w), y = fmaxf(c.clip.y, center.y - h);
  float right = fminf(c.clip.x + c.clip.w, center.x + w);
  float bottom = fminf(c.clip.y + c.clip.h, center.y + h);
  c.clip = (DrawdoUiRect){x, y, fmaxf(0, right - x), fmaxf(0, bottom - y)};
  return c;
}
static bool drawdo_ui_contains(DrawdoUiRect r, DrawdoUiPoint p) {
  return p.x >= r.x && p.y >= r.y && p.x < r.x + r.w && p.y < r.y + r.h;
}
bool drawdo_ui_hit(DrawdoUiCanvas c, DrawdoUiRect r, DrawdoUiPoint p) {
  return (c.a || c.b) && drawdo_ui_contains(c.clip, p) && drawdo_ui_contains(r, drawdo_ui_local(c, p));
}
static uint32_t drawdo_ui_packed(uint32_t c, float opacity) {
  uint32_t a = (unsigned)((c & 255) * fminf(1, opacity) + .5f);
  return ((((c >> 24) & 255) * a + 127) / 255) | (((((c >> 16) & 255) * a + 127) / 255) << 8) |
         (((((c >> 8) & 255) * a + 127) / 255) << 16) | (a << 24);
}
static DrawdoUiVertex *drawdo_ui_reserve(DrawdoUiCanvas c, uint32_t view, size_t count) {
  DrawdoUiScene *s = c.scene;
  if (s->failed || c.clip.w <= 0 || c.clip.h <= 0 || c.opacity <= 0)
    return NULL;
  if (count > SIZE_MAX - s->count)
    goto failed;
  if (!containers_array_reserve(&s->vertices, &s->capacity, s->count + count, sizeof(DrawdoUiVertex)))
    goto failed;
  DrawdoUiBatch *batch = s->length ? &s->batches[s->length - 1] : NULL;
  if (!batch || batch->texture != view || memcmp(&batch->clip, &c.clip, sizeof(c.clip))) {
    if (!containers_array_reserve(&s->batches, &s->batch_capacity, s->length + 1, sizeof(DrawdoUiBatch)))
      goto failed;
    batch = &s->batches[s->length++];
    *batch = (DrawdoUiBatch){s->count, 0, c.clip, view};
  }
  batch->count += count;
  s->count += count;
  return s->vertices + s->count - count;
failed:
  s->failed = true;
  return NULL;
}
static void drawdo_ui_quad(DrawdoUiCanvas c, DrawdoUiRect r, DrawdoUiRect uv, uint32_t top, uint32_t bottom, uint32_t view,
                 float extent) {
  if (r.w <= 0 || r.h <= 0)
    return;
  DrawdoUiVertex *out = drawdo_ui_reserve(c, view, 6);
  if (!out)
    return;
  uint32_t a = drawdo_ui_packed(top, c.opacity), b = top == bottom ? a : drawdo_ui_packed(bottom, c.opacity);
  DrawdoUiVertex corners[4];
  for (int i = 0; i < 4; ++i) {
    float x = i & 1, y = i >> 1;
    DrawdoUiPoint p = drawdo_ui_global(c, (DrawdoUiPoint){r.x + x * r.w, r.y + y * r.h});
    corners[i] = (DrawdoUiVertex){p.x, p.y, uv.x + x * uv.w, uv.y + y * uv.h, i < 2 ? a : b, extent};
  }
  const int order[] = {0, 1, 3, 0, 3, 2};
  for (int i = 0; i < 6; ++i)
    out[i] = corners[order[i]];
}
void drawdo_ui_draw_convex(DrawdoUiCanvas c, const DrawdoUiPoint *p, size_t n, uint32_t color) {
  if (n < 3)
    return;
  if (n - 2 > SIZE_MAX / 3) {
    c.scene->failed = true;
    return;
  }
  DrawdoUiVertex *out = drawdo_ui_reserve(c, 0, 3 * (n - 2));
  if (!out)
    return;
  uint32_t rgba = drawdo_ui_packed(color, c.opacity);
  for (size_t i = 0; i < n; i++) {
    DrawdoUiPoint v = drawdo_ui_global(c, p[i]);
    if (i > 2) {
      out[0] = out[-3];
      out[1] = out[-1];
      out += 2;
    }
    *out++ = (DrawdoUiVertex){v.x, v.y, 0, 0, rgba, -1};
  }
}
void drawdo_ui_draw_gradient(DrawdoUiCanvas c, DrawdoUiRect r, uint32_t top, uint32_t bottom) {
  drawdo_ui_quad(c, r, (DrawdoUiRect){0}, top, bottom, 0, -1);
}
void drawdo_ui_draw_rect(DrawdoUiCanvas c, DrawdoUiRect r, uint32_t color) {
  drawdo_ui_quad(c, r, (DrawdoUiRect){0}, color, color, 0, -1);
}
void drawdo_ui_draw_dot(DrawdoUiCanvas c, DrawdoUiPoint p, float radius, uint32_t color) {
  float pad = radius * 1.5f;
  drawdo_ui_quad(c, (DrawdoUiRect){p.x - pad, p.y - pad, 2 * pad, 2 * pad}, (DrawdoUiRect){-1.5f, -1.5f, 3, 3}, color,
       color, 0, 0);
}
void drawdo_ui_draw_sprite(DrawdoUiCanvas c, uint32_t view, DrawdoUiRect r, DrawdoUiRect uv, uint32_t color) {
  if (view)
    drawdo_ui_quad(c, r, uv, color, color, view, 0);
}
void drawdo_ui_draw_label(DrawdoUiCanvas c, DrawdoUiLabel l, float x, float y, uint32_t tint) {
  if (!l.view)
    return;
  /* The clip is already in scene coordinates. Snap the origin after scrolling,
   * leaving the raster size, UVs and any deliberate zoom or rotation alone. */
  if (c.pixel_scale > 0 && c.a == 1 && c.b == 0) {
    x = drawdo_ui_pixel_align(c.x + x, c.pixel_scale);
    y = drawdo_ui_pixel_align(c.y + y, c.pixel_scale);
    c.x = c.y = 0;
  }
  /* Textured quads use the shape extent attribute as the shader mode. */
  drawdo_ui_quad(c, (DrawdoUiRect){x, y, l.w, l.h}, (DrawdoUiRect){0, 0, 1, 1}, tint, tint, l.view, l.color ? 2 : 1);
}
void drawdo_ui_draw_line(DrawdoUiCanvas c, DrawdoUiPoint p, DrawdoUiPoint q, float width, uint32_t color) {
  float dx = q.x - p.x, dy = q.y - p.y, len = hypotf(dx, dy);
  if (width <= 0)
    return;
  if (len < .001f) {
    drawdo_ui_draw_dot(c, p, width / 2, color);
    return;
  }
  DrawdoUiPoint origin = drawdo_ui_global(c, p);
  DrawdoUiCanvas line = {
      c.scene,  c.clip,   (c.a * dx - c.b * dy) / len, (c.b * dx + c.a * dy) / len, origin.x,
      origin.y, c.opacity, c.pixel_scale};
  float pad = width * .75f, extent = len / width;
  drawdo_ui_quad(line, (DrawdoUiRect){-pad, -pad, len + 2 * pad, 2 * pad},
       (DrawdoUiRect){-extent - 1.5f, -1.5f, 2 * extent + 3, 3}, color, color, 0, extent);
}
static void drawdo_ui_cap(DrawdoUiCanvas c, DrawdoUiStroke s, float side, uint32_t color) {
  float pad = 1.5f * s.radius, x = side < 0 ? -1.5f : 0;
  DrawdoUiCanvas end = drawdo_ui_transform(c, s.point.x, s.point.y, 1, atan2f(s.direction.y, s.direction.x));
  drawdo_ui_quad(end, (DrawdoUiRect){x * s.radius, -pad, pad, 2 * pad}, (DrawdoUiRect){x, -1.5f, 1.5f, 3},
       color, color, 0, 0);
}
void drawdo_ui_stroke_to(DrawdoUiCanvas c, DrawdoUiStroke *s, DrawdoUiPoint p, float radius, uint32_t color) {
  float dx = p.x - s->point.x, dy = p.y - s->point.y, len = hypotf(dx, dy);
  if (len < .001f)
    return;
  DrawdoUiStroke next = {p, radius, {dx / len, dy / len}};
  bool first = !s->direction.x && !s->direction.y;
  // A reversal starts a second pass over the ink instead of twisting the strip.
  if (first || dx * s->direction.x + dy * s->direction.y <= 0) {
    if (!first)
      drawdo_ui_cap(c, *s, 1, color);
    s->direction = next.direction;
    drawdo_ui_cap(c, *s, -1, color);
  }
  DrawdoUiVertex *out = drawdo_ui_reserve(c, 0, 6);
  if (out) {
    uint32_t rgba = drawdo_ui_packed(color, c.opacity);
    DrawdoUiVertex edges[4];
    for (int i = 0; i < 4; ++i) {
      DrawdoUiStroke end = i < 2 ? *s : next;
      float v = (i & 1) ? 1.5f : -1.5f;
      DrawdoUiPoint q = {end.point.x - v * end.radius * end.direction.y,
                    end.point.y + v * end.radius * end.direction.x};
      q = drawdo_ui_global(c, q);
      // Zero longitudinal distance keeps the shape shader's antialiasing on the sides.
      edges[i] = (DrawdoUiVertex){q.x, q.y, 0, v, rgba, 0};
    }
    const int order[] = {0, 2, 3, 0, 3, 1};
    for (int i = 0; i < 6; ++i)
      out[i] = edges[order[i]];
  }
  *s = next;
}
void drawdo_ui_stroke_end(DrawdoUiCanvas c, const DrawdoUiStroke *s, uint32_t color) {
  if (s->direction.x || s->direction.y)
    drawdo_ui_cap(c, *s, 1, color);
  else
    drawdo_ui_draw_dot(c, s->point, s->radius, color);
}
void drawdo_ui_draw_path(DrawdoUiCanvas c, const DrawdoUiPoint *points, size_t n, float width, uint32_t color) {
  if (n == 1)
    drawdo_ui_draw_dot(c, points[0], width / 2, color);
  for (size_t i = 1; i < n; ++i)
    drawdo_ui_draw_line(c, points[i - 1], points[i], width, color);
}
bool drawdo_ui_down(DrawdoUiPointer *p, uintptr_t id, DrawdoUiPoint at, double now) {
  if (p->active)
    return false;
  *p = (DrawdoUiPointer){id, at, at, 0, now, now, true, false};
  return true;
}
bool drawdo_ui_move(DrawdoUiPointer *p, uintptr_t id, DrawdoUiPoint at, double now, float slop) {
  if (!p->active || id != p->id)
    return false;
  float dt = (float)(now - p->moved);
  if (dt > 0 && at.y != p->last.y) {
    float speed = (p->last.y - at.y) / dt;
    p->velocity += (speed - p->velocity) * (1 - expf(-dt * 35));
  }
  if (at.y != p->last.y)
    p->moved = now;
  p->last = at;
  if (hypotf(at.x - p->start.x, at.y - p->start.y) > slop)
    p->dragged = true;
  return true;
}
bool drawdo_ui_up(DrawdoUiPointer *p, uintptr_t id, double now) {
  if (!p->active || id != p->id)
    return false;
  if (now - p->moved > .08)
    p->velocity = 0;
  p->active = false;
  return true;
}
void drawdo_ui_scroll_to(DrawdoUiScroll *s, float y) {
  s->offset = fmaxf(0, fminf(s->limit, y));
  if (s->offset != y)
    s->velocity = 0;
}
bool drawdo_ui_step(DrawdoUiScroll *s, float seconds) {
  if (fabsf(s->velocity) < 5) {
    s->velocity = 0;
    return false;
  }
  float decay = expf(-5 * seconds);
  drawdo_ui_scroll_to(s, s->offset + s->velocity * (1 - decay) / 5);
  s->velocity *= decay;
  return true;
}
