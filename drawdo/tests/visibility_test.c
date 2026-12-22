#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "ui/components.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(x)                                                                                   \
  do {                                                                                             \
    if (!(x)) {                                                                                    \
      fprintf(stderr, "%d: %s\n", __LINE__, #x);                                                   \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)

static const uint32_t page_x = DF_TRANSIENT | 1, row_y = DF_TRANSIENT | 2, ink_y = DF_TRANSIENT | 3;
static df_watch *source(df_store *store, uint32_t a) {
  df_match column = {df_var(0), a, df_var(1), true};
  return df_watch_query(store, (df_query_spec){&column, 1, false}, (df_closure){0});
}
static double position(df_view *view, uint32_t id, uint32_t a) {
  df_slice v;
  double n;
  CHECK(df_view_get(view, id, a, &v) == DF_OK && df_value_real(v, &n) == DF_OK);
  return n;
}
typedef struct {
  uint32_t ids[16];
  ui_point at[16];
  ui_rect clips[16];
  size_t n;
} trace;
static bool record(df_watch *window, ui_canvas c, ui_direction direction, uint32_t attr, uint32_t z,
                   trace *t) {
  if (!window)
    return true;
  ui_range_cursor cursor;
  df_entities sorted = {0};
  df_view *v = window->result;
  CHECK(z ? ui_range_sorted(&cursor, v, direction, z, &sorted)
          : ui_range_begin(&cursor, v, direction));
  uint32_t id;
  while (ui_range_next(&cursor, &id)) {
    float p = position(v, id, attr);
    ui_rect box = attr == page_x  ? (ui_rect){p, 0, 100, 100}
                  : attr == ink_y ? (ui_rect){20, p, 70, 5}
                                  : (ui_rect){0, p, 100, 30};
    if (!ui_intersects(c, box))
      continue;
    CHECK(t->n < 16);
    t->at[t->n] = ui_global(c, (ui_point){box.x, box.y});
    t->clips[t->n] = c.clip;
    t->ids[t->n++] = id;
  }
  df_entities_free(&sorted);
  return true;
}
static void expect(trace *t, const uint32_t *ids, size_t n) {
  CHECK(t->n == n && !memcmp(t->ids, ids, n * sizeof(*ids)));
  t->n = 0;
}
static void dispatch_test(df_store *s, df_index *rows, df_index *ink, ui_canvas screen) {
  df_watch *r = NULL, *strokes = NULL;
  CHECK(ui_project_range(&r, rows, screen, UI_BY_Y, 30));
  CHECK(ui_project_range(&strokes, ink, screen, UI_BY_Y, 5));
  trace t = {0};
  CHECK(record(r, screen, UI_FORWARD, row_y, 0, &t));
  CHECK(record(strokes, screen, UI_FORWARD, ink_y, 0, &t));
  expect(&t, (uint32_t[]){6, 5, 3}, 3);
  ui_pointer finger = {0};
  ui_pointer_event down = {UI_POINTER_DOWN, 12, {40, 12}, 1};
  ui_hit_query q = {.point = down.point};
  CHECK(!ui_dispatch_pointer(&finger, down, 6, &q));
  CHECK(ui_hit(screen, (ui_rect){20, position(strokes->result, 3, ink_y), 70, 5}, down.point));
  CHECK(ui_offer_hit(&q, 3, 1, 1));
  CHECK(ui_hit(screen, (ui_rect){0, position(r->result, 6, row_y), 100, 30}, down.point));
  CHECK(ui_offer_hit(&q, 6, 2, 5));
  CHECK(!ui_offer_hit(&q, 5, 2, 5) && !q.tied);
  CHECK(q.winner.id == 6 && q.winner.height == 5 && ui_dispatch_pointer(&finger, down, 6, &q));
  CHECK(!ui_dispatch_pointer(&finger, down, 6, &q));
  df_watch_remove(s, &r);
  ui_pointer_event move = {UI_POINTER_MOVE, 12, {40, 80}, 1.1};
  CHECK(ui_dispatch_pointer(&finger, move, 6, NULL));
  CHECK(q.winner.id == 6 && finger.active && finger.dragged && finger.last.y == 80);
  ui_pointer_event up = {UI_POINTER_UP, 13, {0}, 1.2};
  CHECK(!ui_dispatch_pointer(&finger, up, 6, NULL));
  up.id = 12;
  CHECK(ui_dispatch_pointer(&finger, up, 6, NULL) && !finger.active);
  q = (ui_hit_query){.point = down.point};
  CHECK(ui_offer_hit(&q, 3, 1, 1) && ui_dispatch_pointer(&finger, down, 6, &q));
  df_watch_remove(s, &strokes);
  ui_pointer_event cancel = {UI_POINTER_CANCEL, 12, {0}, 1.3};
  CHECK(ui_dispatch_pointer(&finger, cancel, 6, NULL) && !finger.active);
}
static void linked_test(df_store *store) {
  const uint32_t link = DF_TRANSIENT | 5;
  df_watch *watch = source(store, link);
  df_entities ids = {0};
  df_edit edit = {0};
  CHECK(watch && ui_linked_entities(watch->result, link, &ids) && !ids.count);
  CHECK(df_edit_set(&edit, 40, link, df_entity(0)) &&
        df_edit_set(&edit, 10, link, df_entity(40)) &&
        df_edit_set(&edit, 30, link, df_entity(10)) && df_edit_apply(store, &edit) == DF_OK);
  CHECK(ui_linked_entities(watch->result, link, &ids) && ids.count == 3 &&
        !memcmp(ids.data, (uint32_t[]){40,10,30}, 3 * sizeof(uint32_t)));
  // One fork, one detached row and a cycle must still terminate and visit each row once.
  CHECK(df_edit_set(&edit, 20, link, df_entity(40)) &&
        df_edit_set(&edit, 50, link, df_entity(99)) &&
        df_edit_set(&edit, 60, link, df_entity(70)) &&
        df_edit_set(&edit, 70, link, df_entity(60)) && df_edit_apply(store, &edit) == DF_OK);
  CHECK(ui_linked_entities(watch->result, link, &ids) && ids.count == 7 &&
        !memcmp(ids.data, (uint32_t[]){40,10,30,20,50,60,70}, 7 * sizeof(uint32_t)));
  df_entities_free(&ids);
  df_edit_free(&edit);
  df_watch_remove(store, &watch);
}
static void component_test(df_store *s) {
  const uint32_t a = DF_TRANSIENT | 100;
  ui_component_fields f = {a, a+1, a+2, a+3, a+4, a+5, a+6, a+7, a+8};
  df_edit e = {0};
  df_slice raw;
  ui_place_component(&e, &f, 101, (ui_rect){12, 8, 44, 44}, true, "Run");
  CHECK(df_edit_apply(s, &e) == DF_OK && df_store_get(s, 101, f.x, &raw) == DF_OK);
  ui_place_component(&e, &f, 101, (ui_rect){0}, false, NULL);
  CHECK(df_edit_apply(s, &e) == DF_OK && df_store_get(s, 101, f.x, &raw) == DF_ABSENT);
  ui_place_component(&e, &f, 101, (ui_rect){20, 8, 44, 44}, true, NULL);
  CHECK(df_edit_apply(s, &e) == DF_OK && !strcmp(df_store_text_z(s, 101, f.label), "Run"));
  df_edit_free(&e);
  uint32_t capture = 0;
  CHECK(!ui_component_press(&capture, UI_POINTER_DOWN, 101) && capture == 101);
  CHECK(!ui_component_press(&capture, UI_POINTER_UP, 102) && !capture);
  CHECK(!ui_component_press(&capture, UI_POINTER_DOWN, 101));
  CHECK(!ui_component_press(&capture, UI_POINTER_CANCEL, 101) && !capture);
  CHECK(!ui_component_press(&capture, UI_POINTER_UP, 101));
  CHECK(!ui_component_press(&capture, UI_POINTER_DOWN, 101));
  CHECK(ui_component_press(&capture, UI_POINTER_UP, 101) == 101 && !capture);
}
int main(void) {
  char path[] = "/tmp/drawdo-walk-XXXXXX";
  CHECK(mkdtemp(path));
  df_buffer error = {0};
  df_store *s = df_store_open_scoped(&(df_options){path, "walk", DF_BUFFERED, 1 << 24}, &error);
  CHECK(s);
  linked_test(s);
  component_test(s);
  df_edit e = {0};
  CHECK(df_edit_set(&e, 9, page_x, df_real(0)) && df_edit_set(&e, 8, page_x, df_real(100)));
  CHECK(df_edit_set(&e, 6, row_y, df_real(0)) && df_edit_set(&e, 5, row_y, df_real(70)));
  CHECK(df_edit_set(&e, 4, row_y, df_real(100)) && df_edit_set(&e, 7, row_y, df_real(250)));
  CHECK(df_edit_set(&e, 3, ink_y, df_real(10)) && df_edit_apply(s, &e) == DF_OK);
  df_watch *x = source(s, page_x), *y = source(s, row_y), *z = source(s, ink_y);
  CHECK(x && y && z);
  df_index *by_x = df_order(x->result, page_x), *by_y = df_order(y->result, row_y),
           *by_ink = df_order(z->result, ink_y);
  df_watch *pages = NULL, *rows = NULL, *strokes = NULL, *mini = NULL;
  ui_scene scene = {0};
  ui_canvas screen = ui_begin_scene(&scene, (ui_rect){0, 0, 100, 100});
  dispatch_test(s, by_y, by_ink, screen);
  trace t = {0};
  CHECK(ui_project_range(&pages, by_x, screen, UI_BY_X, 100) &&
        record(pages, screen, UI_FORWARD, page_x, 0, &t));
  expect(&t, (uint32_t[]){9}, 1);
  CHECK(ui_project_range(&rows, by_y, screen, UI_BY_Y, 30) &&
        record(rows, screen, UI_FORWARD, row_y, 0, &t));
  CHECK(ui_project_range(&strokes, by_ink, screen, UI_BY_Y, 5) &&
        record(strokes, screen, UI_FORWARD, ink_y, 0, &t));
  expect(&t, (uint32_t[]){6, 5, 3}, 3);
  CHECK(!mini && df_store_watch_count(s) == 6);
  uint64_t first = rows->id;
  ui_canvas mid = ui_transform(screen, -50, 0, 1, 0);
  CHECK(ui_project_range(&pages, by_x, mid, UI_BY_X, 100) &&
        record(pages, mid, UI_FORWARD, page_x, 0, &t));
  expect(&t, (uint32_t[]){9, 8}, 2);
  ui_canvas left = ui_clip(mid, (ui_rect){0, 0, 100, 100});
  ui_canvas right = ui_transform(ui_clip(mid, (ui_rect){100, 0, 100, 100}), 100, -50, .5f, 0);
  CHECK(ui_project_range(&rows, by_y, left, UI_BY_Y, 30) &&
        record(rows, left, UI_FORWARD, row_y, 0, &t));
  CHECK(ui_project_range(&strokes, by_ink, left, UI_BY_Y, 5) &&
        record(strokes, left, UI_FORWARD, ink_y, 0, &t));
  CHECK(ui_project_range(&mini, by_y, right, UI_BY_Y, 30) &&
        record(mini, right, UI_FORWARD, row_y, 0, &t));
  CHECK(t.clips[0].w == 50 && t.clips[3].x == 50 && t.clips[3].w == 50);
  CHECK(t.at[0].x == -50 && t.at[3].x == 50 && t.at[4].y == 75);
  expect(&t, (uint32_t[]){6, 5, 3, 4, 7}, 5);
  ui_canvas scrolled = ui_transform(left, 0, -15, 1, 0);
  CHECK(record(rows, left, UI_REVERSE, row_y, 0, &t));
  CHECK(t.at[1].y == 0 && t.clips[1].w == 50);
  expect(&t, (uint32_t[]){5, 6}, 2);
  CHECK(ui_project_range(&rows, by_y, scrolled, UI_BY_Y, 30) &&
        record(rows, scrolled, UI_FORWARD, row_y, 0, &t));
  CHECK(t.at[0].y == -15);
  expect(&t, (uint32_t[]){6, 5, 4}, 3);
  CHECK(rows->id == first && df_store_watch_count(s) == 7);
  uint64_t second = mini->id;
  df_watch_remove(s, &pages);
  df_watch_remove(s, &rows);
  df_watch_remove(s, &strokes);
  CHECK(!pages && !rows && !strokes && mini->id == second);
  CHECK(record(mini, right, UI_REVERSE, row_y, 0, &t));
  expect(&t, (uint32_t[]){7, 4}, 2);
  CHECK(df_store_watch_count(s) == 4);
  CHECK(df_edit_set(&e, 6, row_y, df_real(130)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(ui_project_range(&rows, by_y, scrolled, UI_BY_Y, 30) &&
        record(rows, scrolled, UI_FORWARD, row_y, 0, &t));
  CHECK(record(mini, right, UI_FORWARD, row_y, 0, &t));
  expect(&t, (uint32_t[]){5, 4, 4, 6, 7}, 5);
  CHECK(rows->id != first && mini->id == second);
  df_watch_remove(s, &rows);
  df_watch_remove(s, &mini);
  CHECK(record(rows, left, UI_REVERSE, row_y, 0, &t) && !t.n);
  // Sorting is local to this range. A Z edit affects both directions
  // without changing its spatial range or the underlying index order.
  const uint32_t z_attr = DF_TRANSIENT | 4;
  CHECK(df_edit_set(&e, 6, z_attr, df_int(2)) && df_edit_set(&e, 5, z_attr, df_int(3)) &&
        df_edit_set(&e, 4, z_attr, df_int(1)) && df_edit_apply(s, &e) == DF_OK);
  df_match pair[] = {{df_var(0), row_y, df_var(1), true}, {df_var(0), z_attr, df_var(2), true}};
  df_watch *ordered = df_watch_query(s, (df_query_spec){pair, 2, false}, (df_closure){0});
  CHECK(ordered);
  df_watch *art = NULL;
  df_index *by_art = df_order(ordered->result, row_y);
  ui_canvas shifted = ui_transform(screen, 0, -65, 1, 0);
  CHECK(ui_project_range(&art, by_art, shifted, UI_BY_Y, 30) &&
        record(art, shifted, UI_FORWARD, row_y, z_attr, &t));
  expect(&t, (uint32_t[]){4, 6, 5}, 3);
  CHECK(ui_project_range(&art, by_art, shifted, UI_BY_Y, 30) &&
        record(art, shifted, UI_REVERSE, row_y, z_attr, &t));
  expect(&t, (uint32_t[]){5, 6, 4}, 3);
  CHECK(df_edit_set(&e, 5, z_attr, df_int(1)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(record(art, shifted, UI_REVERSE, row_y, z_attr, &t));
  expect(&t, (uint32_t[]){6, 5, 4}, 3);
  CHECK(ui_project_range(&art, by_art, shifted, UI_BY_Y, 30) &&
        record(art, shifted, UI_FORWARD, row_y, z_attr, &t));
  expect(&t, (uint32_t[]){4, 5, 6}, 3);
  const uint32_t *ids;
  size_t n;
  CHECK(df_range_ids(art->result, &ids, &n) == DF_OK && n == 3 && ids[0] == 5);
  df_watch_remove(s, &art);
  df_watch_remove(s, &ordered);
  CHECK(df_store_watch_count(s) == 3);
  df_watch_remove(s, &x);
  df_watch_remove(s, &y);
  df_watch_remove(s, &z);
  df_edit_free(&e);
  CHECK(df_store_close(s, &error) == DF_OK);
  const char *names[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (size_t i = 0; i < 3; ++i) {
    char file[256];
    snprintf(file, sizeof(file), "%s/%s", path, names[i]);
    unlink(file);
  }
  CHECK(!rmdir(path));
  return 0;
}
