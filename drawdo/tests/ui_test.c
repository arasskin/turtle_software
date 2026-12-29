#include "ui/ui.h"
#include "ui/gpu.h"
#include "ui/raster.h"
#include "ui/text_cache.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x)                                                                                   \
  do {                                                                                             \
    if (!(x)) {                                                                                    \
      fprintf(stderr, "%d: %s\n", __LINE__, #x);                                                   \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)
static bool make_label(void *ctx, cache_resource *r) {
  r->width = 200;
  r->height = 60;
  r->view = *(uint32_t *)ctx;
  return true;
}
static void test_text_resolution(void) {
  text_cache cache;
  drawdo_cache_init(&cache, 16384, 8, NULL);
  uint32_t first = 1, second = 2;
  cache_resource *full =
      drawdo_cache_insert(&cache, "Wrap me", 20, 1, 200, 600, 12000, make_label, &first);
  cache_resource *mini =
      drawdo_cache_insert(&cache, "Wrap me", 20, .25f, 200, 600, 750, make_label, &second);
  CHECK(full && mini && full->view == first && mini->view == second);
  CHECK(full->width == mini->width && full->height == mini->height);
  CHECK(cache.bytes == 12750 && cache.count == 2);
  drawdo_cache_end_frame(&cache);
  CHECK(drawdo_cache_find(&cache, "Wrap me", 20, .25f, 200, 600) == mini && cache.pinned_bytes == 750);
  CHECK(drawdo_cache_find(&cache, "Wrap me", 20, 1, 200, 600) == full);
  CHECK(!drawdo_cache_find(&cache, "Wrap me", 20, .5f, 200, 600));
  drawdo_cache_clear(&cache);
}
static void test_temporary_labels(void) {
  text_cache cache;
  drawdo_cache_init(&cache, 100, 2, NULL);
  uint32_t id = 1;
  cache_resource *held = drawdo_cache_insert(&cache, "held", 20, 1, 200, 600, 50, make_label, &id);
  CHECK(held);
  for (char letter = 'A'; letter <= 'E'; letter++) {
    char name[] = {letter, 0};
    size_t pins = drawdo_cache_begin_temporary(&cache);
    CHECK(drawdo_cache_insert(&cache, name, 20, 1, 200, 600, 50, make_label, &id));
    CHECK(drawdo_cache_find(&cache, "held", 20, 1, 200, 600) == held);
    drawdo_cache_end_temporary(&cache, pins);
    CHECK(cache.pinned_count == 1 && cache.pinned_bytes == 50);
    CHECK(!drawdo_cache_insert(&cache, "oversize", 20, 1, 200, 600, 51, make_label, &id));
  }
  drawdo_cache_clear(&cache);
}
static void test_text_masks(void) {
  uint8_t mono[] = {0, 0, 0, 0, 127, 0, 127, 127, 255, 0, 255, 255};
  text_bitmap b = {3, 1, 3, 1, mono, sizeof mono, 3, true};
  drawdo_text_compact(&b);
  CHECK(!b.color && b.size == 3 && mono[0] == 0 && mono[1] == 127 && mono[2] == 255);
  drawdo_text_compact(&b);
  CHECK(b.size == 3 && mono[1] == 127);
  uint8_t mixed[] = {64, 0, 64, 64, 255, 255, 255, 255};
  b = (text_bitmap){2, 1, 2, 1, mixed, sizeof mixed, 2, true};
  drawdo_text_compact(&b);
  CHECK(b.color && b.size == sizeof mixed && mixed[1] == 0 && mixed[5] == 255);

  ui_scene s = {0};
  ui_canvas c = drawdo_begin_scene(&s, (ui_rect){0, 0, 400, 800});
  ui_label l = {1, 50, 30, 47, false};
  drawdo_draw_label(c, l, 10, 10, 0xff000080);
  drawdo_draw_label(c, l, 10, 40, 0x00ff00ff);
  CHECK(s.length == 1 && s.count == 12);
  CHECK(s.vertices[0].extent == 1 && s.vertices[0].rgba == 0x80000080);
  CHECK(s.vertices[6].rgba == 0xff00ff00);
  l.view = 2;
  l.color = true;
  drawdo_draw_label(c, l, 10, 70, 0xffffffff);
  drawdo_draw_sprite(c, 3, (ui_rect){0, 0, 16, 16}, (ui_rect){0, 0, 1, 1}, 0xffffffff);
  CHECK(s.vertices[12].extent == 2 && s.vertices[18].extent == 0);
  drawdo_free_scene(&s);
}
static void test_pixel_alignment(void) {
  ui_scene scene = {0}, other = {0};
  ui_rect viewport = {0, 0, 900, 600};
  ui_label label = {.view = 7, .w = 19.5f, .h = 15};
  ui_canvas root = drawdo_begin_scene_scaled(&scene, viewport, 2);
  ui_canvas c = drawdo_transform(drawdo_clip(root, (ui_rect){1, 2, 80, 60}), .375f, -3.375f, 1, 0);
  ui_canvas single = drawdo_begin_scene_scaled(&other, viewport, 1);
  CHECK(c.pixel_scale == 2 && single.pixel_scale == 1);
  /* Snapping before translation or using the latest scene's scale is wrong. */
  drawdo_draw_label(c, label, 12.875f, 2.75f, 0xffffffff);
  CHECK(scene.count == 6 && scene.length == 1 && scene.batches[0].texture == 7);
  ui_rect clip = scene.batches[0].clip;
  CHECK(clip.x == 1 && clip.y == 2 && clip.w == 80 && clip.h == 60);
  CHECK(scene.vertices[0].x == 13.5f && scene.vertices[0].y == -.5f);
  CHECK(scene.vertices[2].x == 33 && scene.vertices[2].y == 14.5f);
  CHECK(scene.vertices[2].u == 1 && scene.vertices[2].v == 1);
  drawdo_draw_label(single, label, 13.25f, -.625f, 0xffffffff);
  CHECK(other.vertices[0].x == 13 && other.vertices[0].y == -1);

  for (int rotate = 0; rotate <= 1; rotate++) {
    ui_canvas t = drawdo_transform(c, 0, 0, rotate ? 1 : 1.5f, rotate ? .4f : 0);
    ui_point origin = drawdo_global(t, (ui_point){12.875f, 2.75f});
    size_t first = scene.count;
    drawdo_draw_label(t, label, 12.875f, 2.75f, 0xffffffff);
    CHECK(scene.vertices[first].x == origin.x && scene.vertices[first].y == origin.y);
  }
  ui_canvas legacy = drawdo_begin_scene(&other, viewport);
  drawdo_draw_label(legacy, label, 13.25f, -.625f, 0xffffffff);
  CHECK(other.vertices[0].x == 13.25f && other.vertices[0].y == -.625f);
  ui_canvas fractional = drawdo_begin_scene_scaled(&other, viewport, 1.5f);
  drawdo_draw_label(fractional, label, 1, 1, 0xffffffff);
  CHECK(other.vertices[0].x == 2 / 1.5f && other.vertices[0].y == 2 / 1.5f);
  CHECK(drawdo_begin_scene_scaled(&other, viewport, NAN).pixel_scale == 1);
  ui_rect left = drawdo_pixel_bounds((ui_rect){0, 0, 334.2890625f, 600}, 2);
  ui_rect right = drawdo_pixel_bounds((ui_rect){334.2890625f, 0, 565.7109375f, 600}, 2);
  CHECK(left.w == 334.5f && left.w == right.x && right.x + right.w == 900);
  drawdo_free_scene(&other);
  drawdo_free_scene(&scene);
}
static void test_translucent_stroke(void) {
  ui_scene scene = {0};
  ui_canvas c = drawdo_begin_scene(&scene, (ui_rect){0, 0, 100, 100});
  ui_stroke stroke = {.point = {10, 10}, .radius = 1.5f};
  uint32_t ink = 0x000000d1;
  drawdo_stroke_to(c, &stroke, (ui_point){20, 10}, 1.4f, ink);
  drawdo_stroke_to(c, &stroke, (ui_point){20, 10}, 1.4f, ink);
  drawdo_stroke_to(c, &stroke, (ui_point){30, 12}, 1.3f, ink);
  drawdo_stroke_end(c, &stroke, ink);
  CHECK(scene.count == 24); // Two spans and just the two outer half-caps.
  ui_vertex *v = scene.vertices;
  CHECK(v[7].x == v[12].x && v[7].y == v[12].y);
  CHECK(v[8].x == v[17].x && v[8].y == v[17].y);
  for (size_t i = 0; i < scene.count; i++)
    CHECK(v[i].rgba == 0xd1000000);
  drawdo_free_scene(&scene);
}
int main(void) {
  test_pixel_alignment();
  test_translucent_stroke();
  test_text_resolution();
  test_temporary_labels();
  test_text_masks();
  ui_scene s = {0};
  ui_canvas root = drawdo_begin_scene(&s, (ui_rect){0, 0, 400, 800});
  ui_canvas list = drawdo_clip(drawdo_transform(root, 25, 50, 2, 0), (ui_rect){0, 0, 80, 80});
  ui_canvas item = drawdo_transform(list, 30, 40, 1.3f, .4f);
  ui_point p = {9, 11}, q = drawdo_global(item, p), local = drawdo_local(item, q);
  CHECK(hypotf(local.x - p.x, local.y - p.y) < .001f);
  CHECK(drawdo_hit(item, (ui_rect){0, 0, 20, 20}, q));
  CHECK(!drawdo_hit(item, (ui_rect){0, 0, 1000, 1000}, (ui_point){300, 300}));
  CHECK(list.clip.w == 160 && root.clip.w == 400);
  drawdo_draw_rect(root, (ui_rect){0, 0, 20, 20}, 0xff000080);
  CHECK(s.vertices[0].rgba == 0x80000080);
  ui_point path[] = {{0, 0}, {0, 0}, {1, 1}, {3, 4}};
  drawdo_draw_path(root, path, 4, 3, 0xff0000ff);
  CHECK(s.count == 24 && s.length == 1);
  drawdo_draw_sprite(item, 7, (ui_rect){9, 11, 12, 12}, (ui_rect){.5f, 0, .5f, 1}, 0xffffffff);
  CHECK(s.vertices[24].x == q.x && s.vertices[24].u == .5f);
  drawdo_draw_sprite(item, 7, (ui_rect){1, 2, 3, 4}, (ui_rect){0, 0, 1, 1}, 0xffffffff);
  CHECK(s.length == 2 && s.batches[1].count == 12);
  drawdo_draw_dot(root, p, 10, 0x080808ff);
  CHECK(s.length == 3 && s.batches[2].first == 36);
  for (int i = 0; i < 5000; i++)
    drawdo_draw_line(list, p, q, 1, 0xff);
  CHECK(!s.failed && s.count == 30042);
  for (size_t i = 0; i < s.count; i++)
    CHECK(isfinite(s.vertices[i].x) && isfinite(s.vertices[i].y));
  drawdo_free_scene(&s);
  ui_pointer finger = {0};
  CHECK(drawdo_down(&finger, 1, p, 0) && !drawdo_down(&finger, 2, q, .01));
  CHECK(!drawdo_move(&finger, 2, q, .02, 5) && !drawdo_up(&finger, 2, .02));
  CHECK(drawdo_move(&finger, 1, q, .05, 5) && finger.dragged);
  CHECK(drawdo_move(&finger, 1, p, .10, 5) && finger.dragged);
  CHECK(drawdo_up(&finger, 1, .30) && !finger.velocity);
  ui_scroll a = {0, 1500, 900}, b = a;
  for (int i = 0; i < 30; i++) {
    drawdo_step(&a, 1.f / 60);
    drawdo_step(&b, 1.f / 120);
    drawdo_step(&b, 1.f / 120);
  }
  CHECK(fabsf(a.offset - b.offset) < .01f && a.offset > 200);
  drawdo_scroll_to(&a, 1000);
  CHECK(a.offset == a.limit && a.velocity == 0);
  return 0;
}
