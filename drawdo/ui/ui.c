#include "ui.h"
#include "gpu.h"
#include "containers/array.h"
#include <math.h>

ui_canvas drawdo_begin_scene(ui_scene *s, ui_rect viewport) {
  s->count = s->length = 0;
  s->failed = false;
  s->dirty = true;
  return (ui_canvas){.scene = s, .clip = viewport, .a = 1, .opacity = 1};
}
ui_canvas drawdo_begin_scene_scaled(ui_scene *s, ui_rect viewport, float pixel_scale) {
  ui_canvas c = drawdo_begin_scene(s, viewport);
  c.pixel_scale = pixel_scale > 0 && isfinite(pixel_scale) ? pixel_scale : 1;
  return c;
}
float drawdo_pixel_align(float value, float scale) {
  return scale > 0 && isfinite(scale) ? floorf(value * scale + .5f) / scale : value;
}
ui_rect drawdo_pixel_bounds(ui_rect r, float scale) {
  /* Align shared edges once, even for adjacent panes with fractional widths. */
  float x = drawdo_pixel_align(r.x, scale), y = drawdo_pixel_align(r.y, scale);
  return (ui_rect){x, y, drawdo_pixel_align(r.x + r.w, scale) - x,
                         drawdo_pixel_align(r.y + r.h, scale) - y};
}
void drawdo_free_scene(ui_scene *s) {
  free(s->vertices);
  free(s->batches);
  *s = (ui_scene){0};
}
ui_point drawdo_global(ui_canvas c, ui_point p) {
  return (ui_point){c.x + c.a * p.x - c.b * p.y, c.y + c.b * p.x + c.a * p.y};
}
ui_point drawdo_local(ui_canvas c, ui_point p) {
  float x = p.x - c.x, y = p.y - c.y, d = c.a * c.a + c.b * c.b;
  return (ui_point){(c.a * x + c.b * y) / d, (c.a * y - c.b * x) / d};
}
ui_canvas drawdo_transform(ui_canvas c, float x, float y, float scale, float angle) {
  ui_point p = drawdo_global(c, (ui_point){x, y});
  float a = scale * cosf(angle), b = scale * sinf(angle);
  return (ui_canvas){c.scene, c.clip, c.a * a - c.b * b, c.b * a + c.a * b, p.x, p.y,
                     c.opacity, c.pixel_scale};
}
ui_canvas drawdo_clip(ui_canvas c, ui_rect r) {
  ui_point center = drawdo_global(c, (ui_point){r.x + r.w / 2, r.y + r.h / 2});
  float w = (fabsf(c.a * r.w) + fabsf(c.b * r.h)) / 2;
  float h = (fabsf(c.a * r.h) + fabsf(c.b * r.w)) / 2;
  float x = fmaxf(c.clip.x, center.x - w), y = fmaxf(c.clip.y, center.y - h);
  float right = fminf(c.clip.x + c.clip.w, center.x + w);
  float bottom = fminf(c.clip.y + c.clip.h, center.y + h);
  c.clip = (ui_rect){x, y, fmaxf(0, right - x), fmaxf(0, bottom - y)};
  return c;
}
static bool contains(ui_rect r, ui_point p) {
  return p.x >= r.x && p.y >= r.y && p.x < r.x + r.w && p.y < r.y + r.h;
}
bool drawdo_hit(ui_canvas c, ui_rect r, ui_point p) {
  return (c.a || c.b) && contains(c.clip, p) && contains(r, drawdo_local(c, p));
}
static uint32_t packed(uint32_t c, float opacity) {
  uint32_t a = (unsigned)((c & 255) * fminf(1, opacity) + .5f);
  return ((((c >> 24) & 255) * a + 127) / 255) | (((((c >> 16) & 255) * a + 127) / 255) << 8) |
         (((((c >> 8) & 255) * a + 127) / 255) << 16) | (a << 24);
}
static ui_vertex *reserve(ui_canvas c, uint32_t view, size_t count) {
  ui_scene *s = c.scene;
  if (s->failed || c.clip.w <= 0 || c.clip.h <= 0 || c.opacity <= 0)
    return NULL;
  if (count > SIZE_MAX - s->count)
    goto failed;
  if (!ct_array_reserve(&s->vertices, &s->capacity, s->count + count, sizeof(ui_vertex)))
    goto failed;
  ui_batch *batch = s->length ? &s->batches[s->length - 1] : NULL;
  if (!batch || batch->texture != view || memcmp(&batch->clip, &c.clip, sizeof(c.clip))) {
    if (!ct_array_reserve(&s->batches, &s->batch_capacity, s->length + 1, sizeof(ui_batch)))
      goto failed;
    batch = &s->batches[s->length++];
    *batch = (ui_batch){s->count, 0, c.clip, view};
  }
  batch->count += count;
  s->count += count;
  return s->vertices + s->count - count;
failed:
  s->failed = true;
  return NULL;
}
static void quad(ui_canvas c, ui_rect r, ui_rect uv, uint32_t top, uint32_t bottom, uint32_t view,
                 float extent) {
  if (r.w <= 0 || r.h <= 0)
    return;
  ui_vertex *out = reserve(c, view, 6);
  if (!out)
    return;
  uint32_t a = packed(top, c.opacity), b = top == bottom ? a : packed(bottom, c.opacity);
  ui_vertex corners[4];
  for (int i = 0; i < 4; ++i) {
    float x = i & 1, y = i >> 1;
    ui_point p = drawdo_global(c, (ui_point){r.x + x * r.w, r.y + y * r.h});
    corners[i] = (ui_vertex){p.x, p.y, uv.x + x * uv.w, uv.y + y * uv.h, i < 2 ? a : b, extent};
  }
  const int order[] = {0, 1, 3, 0, 3, 2};
  for (int i = 0; i < 6; ++i)
    out[i] = corners[order[i]];
}
void drawdo_draw_convex(ui_canvas c, const ui_point *p, size_t n, uint32_t color) {
  if (n < 3)
    return;
  if (n - 2 > SIZE_MAX / 3) {
    c.scene->failed = true;
    return;
  }
  ui_vertex *out = reserve(c, 0, 3 * (n - 2));
  if (!out)
    return;
  uint32_t rgba = packed(color, c.opacity);
  for (size_t i = 0; i < n; i++) {
    ui_point v = drawdo_global(c, p[i]);
    if (i > 2) {
      out[0] = out[-3];
      out[1] = out[-1];
      out += 2;
    }
    *out++ = (ui_vertex){v.x, v.y, 0, 0, rgba, -1};
  }
}
void drawdo_draw_gradient(ui_canvas c, ui_rect r, uint32_t top, uint32_t bottom) {
  quad(c, r, (ui_rect){0}, top, bottom, 0, -1);
}
void drawdo_draw_rect(ui_canvas c, ui_rect r, uint32_t color) {
  quad(c, r, (ui_rect){0}, color, color, 0, -1);
}
void drawdo_draw_dot(ui_canvas c, ui_point p, float radius, uint32_t color) {
  float pad = radius * 1.5f;
  quad(c, (ui_rect){p.x - pad, p.y - pad, 2 * pad, 2 * pad}, (ui_rect){-1.5f, -1.5f, 3, 3}, color,
       color, 0, 0);
}
void drawdo_draw_sprite(ui_canvas c, uint32_t view, ui_rect r, ui_rect uv, uint32_t color) {
  if (view)
    quad(c, r, uv, color, color, view, 0);
}
void drawdo_draw_label(ui_canvas c, ui_label l, float x, float y, uint32_t tint) {
  if (!l.view)
    return;
  /* The clip is already in scene coordinates. Snap the origin after scrolling,
   * leaving the raster size, UVs and any deliberate zoom or rotation alone. */
  if (c.pixel_scale > 0 && c.a == 1 && c.b == 0) {
    x = drawdo_pixel_align(c.x + x, c.pixel_scale);
    y = drawdo_pixel_align(c.y + y, c.pixel_scale);
    c.x = c.y = 0;
  }
  /* Textured quads use the shape extent attribute as the shader mode. */
  quad(c, (ui_rect){x, y, l.w, l.h}, (ui_rect){0, 0, 1, 1}, tint, tint, l.view, l.color ? 2 : 1);
}
void drawdo_draw_line(ui_canvas c, ui_point p, ui_point q, float width, uint32_t color) {
  float dx = q.x - p.x, dy = q.y - p.y, len = hypotf(dx, dy);
  if (width <= 0)
    return;
  if (len < .001f) {
    drawdo_draw_dot(c, p, width / 2, color);
    return;
  }
  ui_point origin = drawdo_global(c, p);
  ui_canvas line = {
      c.scene,  c.clip,   (c.a * dx - c.b * dy) / len, (c.b * dx + c.a * dy) / len, origin.x,
      origin.y, c.opacity, c.pixel_scale};
  float pad = width * .75f, extent = len / width;
  quad(line, (ui_rect){-pad, -pad, len + 2 * pad, 2 * pad},
       (ui_rect){-extent - 1.5f, -1.5f, 2 * extent + 3, 3}, color, color, 0, extent);
}
static void cap(ui_canvas c, ui_stroke s, float side, uint32_t color) {
  float pad = 1.5f * s.radius, x = side < 0 ? -1.5f : 0;
  ui_canvas end = drawdo_transform(c, s.point.x, s.point.y, 1, atan2f(s.direction.y, s.direction.x));
  quad(end, (ui_rect){x * s.radius, -pad, pad, 2 * pad}, (ui_rect){x, -1.5f, 1.5f, 3},
       color, color, 0, 0);
}
void drawdo_stroke_to(ui_canvas c, ui_stroke *s, ui_point p, float radius, uint32_t color) {
  float dx = p.x - s->point.x, dy = p.y - s->point.y, len = hypotf(dx, dy);
  if (len < .001f)
    return;
  ui_stroke next = {p, radius, {dx / len, dy / len}};
  bool first = !s->direction.x && !s->direction.y;
  // A reversal starts a second pass over the ink instead of twisting the strip.
  if (first || dx * s->direction.x + dy * s->direction.y <= 0) {
    if (!first)
      cap(c, *s, 1, color);
    s->direction = next.direction;
    cap(c, *s, -1, color);
  }
  ui_vertex *out = reserve(c, 0, 6);
  if (out) {
    uint32_t rgba = packed(color, c.opacity);
    ui_vertex edges[4];
    for (int i = 0; i < 4; ++i) {
      ui_stroke end = i < 2 ? *s : next;
      float v = (i & 1) ? 1.5f : -1.5f;
      ui_point q = {end.point.x - v * end.radius * end.direction.y,
                    end.point.y + v * end.radius * end.direction.x};
      q = drawdo_global(c, q);
      // Zero longitudinal distance keeps the shape shader's antialiasing on the sides.
      edges[i] = (ui_vertex){q.x, q.y, 0, v, rgba, 0};
    }
    const int order[] = {0, 2, 3, 0, 3, 1};
    for (int i = 0; i < 6; ++i)
      out[i] = edges[order[i]];
  }
  *s = next;
}
void drawdo_stroke_end(ui_canvas c, const ui_stroke *s, uint32_t color) {
  if (s->direction.x || s->direction.y)
    cap(c, *s, 1, color);
  else
    drawdo_draw_dot(c, s->point, s->radius, color);
}
void drawdo_draw_path(ui_canvas c, const ui_point *points, size_t n, float width, uint32_t color) {
  if (n == 1)
    drawdo_draw_dot(c, points[0], width / 2, color);
  for (size_t i = 1; i < n; ++i)
    drawdo_draw_line(c, points[i - 1], points[i], width, color);
}
bool drawdo_down(ui_pointer *p, uintptr_t id, ui_point at, double now) {
  if (p->active)
    return false;
  *p = (ui_pointer){id, at, at, 0, now, now, true, false};
  return true;
}
bool drawdo_move(ui_pointer *p, uintptr_t id, ui_point at, double now, float slop) {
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
bool drawdo_up(ui_pointer *p, uintptr_t id, double now) {
  if (!p->active || id != p->id)
    return false;
  if (now - p->moved > .08)
    p->velocity = 0;
  p->active = false;
  return true;
}
void drawdo_scroll_to(ui_scroll *s, float y) {
  s->offset = fmaxf(0, fminf(s->limit, y));
  if (s->offset != y)
    s->velocity = 0;
}
bool drawdo_step(ui_scroll *s, float seconds) {
  if (fabsf(s->velocity) < 5) {
    s->velocity = 0;
    return false;
  }
  float decay = expf(-5 * seconds);
  drawdo_scroll_to(s, s->offset + s->velocity * (1 - decay) / 5);
  s->velocity *= decay;
  return true;
}
