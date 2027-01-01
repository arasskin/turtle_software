#include "drawdo_ui.h"
#include "drawdo_ui_gpu.h"
#include "drawdo_ui_raster.h"
#include "drawdo_ui_text_cache.h"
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
static bool make_label(void *ctx, DrawdoUiCacheResource *r) {
  r->width = 200;
  r->height = 60;
  r->view = *(uint32_t *)ctx;
  return true;
}
static void test_text_resolution(void) {
  DrawdoUiTextCache cache;
  drawdo_ui_cache_init(&cache, 16384, 8, NULL);
  uint32_t first = 1, second = 2;
  DrawdoUiCacheResource *full =
      drawdo_ui_cache_insert(&cache, "Wrap me", 20, 1, 200, 600, 12000, make_label, &first);
  DrawdoUiCacheResource *mini =
      drawdo_ui_cache_insert(&cache, "Wrap me", 20, .25f, 200, 600, 750, make_label, &second);
  CHECK(full && mini && full->view == first && mini->view == second);
  CHECK(full->width == mini->width && full->height == mini->height);
  CHECK(cache.bytes == 12750 && cache.count == 2);
  drawdo_ui_cache_end_frame(&cache);
  CHECK(drawdo_ui_cache_find(&cache, "Wrap me", 20, .25f, 200, 600) == mini && cache.pinned_bytes == 750);
  CHECK(drawdo_ui_cache_find(&cache, "Wrap me", 20, 1, 200, 600) == full);
  CHECK(!drawdo_ui_cache_find(&cache, "Wrap me", 20, .5f, 200, 600));
  drawdo_ui_cache_clear(&cache);
}
static void test_temporary_labels(void) {
  DrawdoUiTextCache cache;
  drawdo_ui_cache_init(&cache, 100, 2, NULL);
  uint32_t id = 1;
  DrawdoUiCacheResource *held = drawdo_ui_cache_insert(&cache, "held", 20, 1, 200, 600, 50, make_label, &id);
  CHECK(held);
  for (char letter = 'A'; letter <= 'E'; letter++) {
    char name[] = {letter, 0};
    size_t pins = drawdo_ui_cache_begin_temporary(&cache);
    CHECK(drawdo_ui_cache_insert(&cache, name, 20, 1, 200, 600, 50, make_label, &id));
    CHECK(drawdo_ui_cache_find(&cache, "held", 20, 1, 200, 600) == held);
    drawdo_ui_cache_end_temporary(&cache, pins);
    CHECK(cache.pinned_count == 1 && cache.pinned_bytes == 50);
    CHECK(!drawdo_ui_cache_insert(&cache, "oversize", 20, 1, 200, 600, 51, make_label, &id));
  }
  drawdo_ui_cache_clear(&cache);
}
static void test_text_masks(void) {
  uint8_t mono[] = {0, 0, 0, 0, 127, 0, 127, 127, 255, 0, 255, 255};
  DrawdoUiTextBitmap b = {3, 1, 3, 1, mono, sizeof mono, 3, true};
  drawdo_ui_text_compact(&b);
  CHECK(!b.color && b.size == 3 && mono[0] == 0 && mono[1] == 127 && mono[2] == 255);
  drawdo_ui_text_compact(&b);
  CHECK(b.size == 3 && mono[1] == 127);
  uint8_t mixed[] = {64, 0, 64, 64, 255, 255, 255, 255};
  b = (DrawdoUiTextBitmap){2, 1, 2, 1, mixed, sizeof mixed, 2, true};
  drawdo_ui_text_compact(&b);
  CHECK(b.color && b.size == sizeof mixed && mixed[1] == 0 && mixed[5] == 255);

  DrawdoUiScene s = {0};
  DrawdoUiCanvas c = drawdo_ui_begin_scene(&s, (DrawdoUiRect){0, 0, 400, 800});
  DrawdoUiLabel l = {1, 50, 30, 47, false};
  drawdo_ui_draw_label(c, l, 10, 10, 0xff000080);
  drawdo_ui_draw_label(c, l, 10, 40, 0x00ff00ff);
  CHECK(s.length == 1 && s.count == 12);
  CHECK(s.vertices[0].extent == 1 && s.vertices[0].rgba == 0x80000080);
  CHECK(s.vertices[6].rgba == 0xff00ff00);
  l.view = 2;
  l.color = true;
  drawdo_ui_draw_label(c, l, 10, 70, 0xffffffff);
  drawdo_ui_draw_sprite(c, 3, (DrawdoUiRect){0, 0, 16, 16}, (DrawdoUiRect){0, 0, 1, 1}, 0xffffffff);
  CHECK(s.vertices[12].extent == 2 && s.vertices[18].extent == 0);
  drawdo_ui_free_scene(&s);
}
static void test_pixel_alignment(void) {
  DrawdoUiScene scene = {0}, other = {0};
  DrawdoUiRect viewport = {0, 0, 900, 600};
  DrawdoUiLabel label = {.view = 7, .w = 19.5f, .h = 15};
  DrawdoUiCanvas root = drawdo_ui_begin_scene_scaled(&scene, viewport, 2);
  DrawdoUiCanvas c = drawdo_ui_transform(drawdo_ui_clip(root, (DrawdoUiRect){1, 2, 80, 60}), .375f, -3.375f, 1, 0);
  DrawdoUiCanvas single = drawdo_ui_begin_scene_scaled(&other, viewport, 1);
  CHECK(c.pixel_scale == 2 && single.pixel_scale == 1);
  /* Snapping before translation or using the latest scene's scale is wrong. */
  drawdo_ui_draw_label(c, label, 12.875f, 2.75f, 0xffffffff);
  CHECK(scene.count == 6 && scene.length == 1 && scene.batches[0].texture == 7);
  DrawdoUiRect clip = scene.batches[0].clip;
  CHECK(clip.x == 1 && clip.y == 2 && clip.w == 80 && clip.h == 60);
  CHECK(scene.vertices[0].x == 13.5f && scene.vertices[0].y == -.5f);
  CHECK(scene.vertices[2].x == 33 && scene.vertices[2].y == 14.5f);
  CHECK(scene.vertices[2].u == 1 && scene.vertices[2].v == 1);
  drawdo_ui_draw_label(single, label, 13.25f, -.625f, 0xffffffff);
  CHECK(other.vertices[0].x == 13 && other.vertices[0].y == -1);

  for (int rotate = 0; rotate <= 1; rotate++) {
    DrawdoUiCanvas t = drawdo_ui_transform(c, 0, 0, rotate ? 1 : 1.5f, rotate ? .4f : 0);
    DrawdoUiPoint origin = drawdo_ui_global(t, (DrawdoUiPoint){12.875f, 2.75f});
    size_t first = scene.count;
    drawdo_ui_draw_label(t, label, 12.875f, 2.75f, 0xffffffff);
    CHECK(scene.vertices[first].x == origin.x && scene.vertices[first].y == origin.y);
  }
  DrawdoUiCanvas legacy = drawdo_ui_begin_scene(&other, viewport);
  drawdo_ui_draw_label(legacy, label, 13.25f, -.625f, 0xffffffff);
  CHECK(other.vertices[0].x == 13.25f && other.vertices[0].y == -.625f);
  DrawdoUiCanvas fractional = drawdo_ui_begin_scene_scaled(&other, viewport, 1.5f);
  drawdo_ui_draw_label(fractional, label, 1, 1, 0xffffffff);
  CHECK(other.vertices[0].x == 2 / 1.5f && other.vertices[0].y == 2 / 1.5f);
  CHECK(drawdo_ui_begin_scene_scaled(&other, viewport, NAN).pixel_scale == 1);
  DrawdoUiRect left = drawdo_ui_pixel_bounds((DrawdoUiRect){0, 0, 334.2890625f, 600}, 2);
  DrawdoUiRect right = drawdo_ui_pixel_bounds((DrawdoUiRect){334.2890625f, 0, 565.7109375f, 600}, 2);
  CHECK(left.w == 334.5f && left.w == right.x && right.x + right.w == 900);
  drawdo_ui_free_scene(&other);
  drawdo_ui_free_scene(&scene);
}
static void test_translucent_stroke(void) {
  DrawdoUiScene scene = {0};
  DrawdoUiCanvas c = drawdo_ui_begin_scene(&scene, (DrawdoUiRect){0, 0, 100, 100});
  DrawdoUiStroke stroke = {.point = {10, 10}, .radius = 1.5f};
  uint32_t ink = 0x000000d1;
  drawdo_ui_stroke_to(c, &stroke, (DrawdoUiPoint){20, 10}, 1.4f, ink);
  drawdo_ui_stroke_to(c, &stroke, (DrawdoUiPoint){20, 10}, 1.4f, ink);
  drawdo_ui_stroke_to(c, &stroke, (DrawdoUiPoint){30, 12}, 1.3f, ink);
  drawdo_ui_stroke_end(c, &stroke, ink);
  CHECK(scene.count == 24); // Two spans and just the two outer half-caps.
  DrawdoUiVertex *v = scene.vertices;
  CHECK(v[7].x == v[12].x && v[7].y == v[12].y);
  CHECK(v[8].x == v[17].x && v[8].y == v[17].y);
  for (size_t i = 0; i < scene.count; i++)
    CHECK(v[i].rgba == 0xd1000000);
  drawdo_ui_free_scene(&scene);
}
int main(void) {
  test_pixel_alignment();
  test_translucent_stroke();
  test_text_resolution();
  test_temporary_labels();
  test_text_masks();
  DrawdoUiScene s = {0};
  DrawdoUiCanvas root = drawdo_ui_begin_scene(&s, (DrawdoUiRect){0, 0, 400, 800});
  DrawdoUiCanvas list = drawdo_ui_clip(drawdo_ui_transform(root, 25, 50, 2, 0), (DrawdoUiRect){0, 0, 80, 80});
  DrawdoUiCanvas item = drawdo_ui_transform(list, 30, 40, 1.3f, .4f);
  DrawdoUiPoint p = {9, 11}, q = drawdo_ui_global(item, p), local = drawdo_ui_local(item, q);
  CHECK(hypotf(local.x - p.x, local.y - p.y) < .001f);
  CHECK(drawdo_ui_hit(item, (DrawdoUiRect){0, 0, 20, 20}, q));
  CHECK(!drawdo_ui_hit(item, (DrawdoUiRect){0, 0, 1000, 1000}, (DrawdoUiPoint){300, 300}));
  CHECK(list.clip.w == 160 && root.clip.w == 400);
  drawdo_ui_draw_rect(root, (DrawdoUiRect){0, 0, 20, 20}, 0xff000080);
  CHECK(s.vertices[0].rgba == 0x80000080);
  DrawdoUiPoint path[] = {{0, 0}, {0, 0}, {1, 1}, {3, 4}};
  drawdo_ui_draw_path(root, path, 4, 3, 0xff0000ff);
  CHECK(s.count == 24 && s.length == 1);
  drawdo_ui_draw_sprite(item, 7, (DrawdoUiRect){9, 11, 12, 12}, (DrawdoUiRect){.5f, 0, .5f, 1}, 0xffffffff);
  CHECK(s.vertices[24].x == q.x && s.vertices[24].u == .5f);
  drawdo_ui_draw_sprite(item, 7, (DrawdoUiRect){1, 2, 3, 4}, (DrawdoUiRect){0, 0, 1, 1}, 0xffffffff);
  CHECK(s.length == 2 && s.batches[1].count == 12);
  drawdo_ui_draw_dot(root, p, 10, 0x080808ff);
  CHECK(s.length == 3 && s.batches[2].first == 36);
  for (int i = 0; i < 5000; i++)
    drawdo_ui_draw_line(list, p, q, 1, 0xff);
  CHECK(!s.failed && s.count == 30042);
  for (size_t i = 0; i < s.count; i++)
    CHECK(isfinite(s.vertices[i].x) && isfinite(s.vertices[i].y));
  drawdo_ui_free_scene(&s);
  DrawdoUiPointer finger = {0};
  CHECK(drawdo_ui_down(&finger, 1, p, 0) && !drawdo_ui_down(&finger, 2, q, .01));
  CHECK(!drawdo_ui_move(&finger, 2, q, .02, 5) && !drawdo_ui_up(&finger, 2, .02));
  CHECK(drawdo_ui_move(&finger, 1, q, .05, 5) && finger.dragged);
  CHECK(drawdo_ui_move(&finger, 1, p, .10, 5) && finger.dragged);
  CHECK(drawdo_ui_up(&finger, 1, .30) && !finger.velocity);
  DrawdoUiScroll a = {0, 1500, 900}, b = a;
  for (int i = 0; i < 30; i++) {
    drawdo_ui_step(&a, 1.f / 60);
    drawdo_ui_step(&b, 1.f / 120);
    drawdo_ui_step(&b, 1.f / 120);
  }
  CHECK(fabsf(a.offset - b.offset) < .01f && a.offset > 200);
  drawdo_ui_scroll_to(&a, 1000);
  CHECK(a.offset == a.limit && a.velocity == 0);
  return 0;
}
