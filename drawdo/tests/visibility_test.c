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
  df_value v;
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
  CHECK(z ? drawdo_range_sorted(&cursor, v, direction, z, &sorted)
          : drawdo_range_begin(&cursor, v, direction));
  uint32_t id;
  while (drawdo_range_next(&cursor, &id)) {
    float p = position(v, id, attr);
    ui_rect box = attr == page_x  ? (ui_rect){p, 0, 100, 100}
                  : attr == ink_y ? (ui_rect){20, p, 70, 5}
                                  : (ui_rect){0, p, 100, 30};
    if (!drawdo_intersects(c, box))
      continue;
    CHECK(t->n < 16);
    t->at[t->n] = drawdo_global(c, (ui_point){box.x, box.y});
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
  CHECK(drawdo_project_range(&r, rows, screen, UI_BY_Y, 30));
  CHECK(drawdo_project_range(&strokes, ink, screen, UI_BY_Y, 5));
  trace t = {0};
  CHECK(record(r, screen, UI_FORWARD, row_y, 0, &t));
  CHECK(record(strokes, screen, UI_FORWARD, ink_y, 0, &t));
  expect(&t, (uint32_t[]){6, 5, 3}, 3);
  ui_pointer finger = {0};
  ui_pointer_event down = {UI_POINTER_DOWN, 12, {40, 12}, 1};
  ui_hit_query q = {.point = down.point};
  CHECK(!drawdo_dispatch_pointer(&finger, down, 6, &q));
  CHECK(drawdo_hit(screen, (ui_rect){20, position(strokes->result, 3, ink_y), 70, 5}, down.point));
  CHECK(drawdo_offer_hit(&q, 3, 1, 1));
  CHECK(drawdo_hit(screen, (ui_rect){0, position(r->result, 6, row_y), 100, 30}, down.point));
  CHECK(drawdo_offer_hit(&q, 6, 2, 5));
  CHECK(!drawdo_offer_hit(&q, 5, 2, 5) && !q.tied);
  CHECK(q.winner.id == 6 && q.winner.height == 5 && drawdo_dispatch_pointer(&finger, down, 6, &q));
  CHECK(!drawdo_dispatch_pointer(&finger, down, 6, &q));
  df_watch_remove(s, &r);
  ui_pointer_event move = {UI_POINTER_MOVE, 12, {40, 80}, 1.1};
  CHECK(drawdo_dispatch_pointer(&finger, move, 6, NULL));
  CHECK(q.winner.id == 6 && finger.active && finger.dragged && finger.last.y == 80);
  ui_pointer_event up = {UI_POINTER_UP, 13, {0}, 1.2};
  CHECK(!drawdo_dispatch_pointer(&finger, up, 6, NULL));
  up.id = 12;
  CHECK(drawdo_dispatch_pointer(&finger, up, 6, NULL) && !finger.active);
  q = (ui_hit_query){.point = down.point};
  CHECK(drawdo_offer_hit(&q, 3, 1, 1) && drawdo_dispatch_pointer(&finger, down, 6, &q));
  df_watch_remove(s, &strokes);
  ui_pointer_event cancel = {UI_POINTER_CANCEL, 12, {0}, 1.3};
  CHECK(drawdo_dispatch_pointer(&finger, cancel, 6, NULL) && !finger.active);
}
static void linked_test(df_store *store) {
  const uint32_t link = DF_TRANSIENT | 5;
  df_watch *watch = source(store, link);
  df_entities ids = {0};
  df_edit edit = {0};
  CHECK(watch && drawdo_linked_entities(watch->result, link, &ids) && !ids.count);
  CHECK(df_set(&edit, 40, link, df_entity(0)) &&
        df_set(&edit, 10, link, df_entity(40)) &&
        df_set(&edit, 30, link, df_entity(10)) && df_edit_apply(store, &edit) == DF_OK);
  CHECK(drawdo_linked_entities(watch->result, link, &ids) && ids.count == 3 &&
        !memcmp(ids.data, (uint32_t[]){40,10,30}, 3 * sizeof(uint32_t)));
  // One fork, one detached row and a cycle must still terminate and visit each row once.
  CHECK(df_set(&edit, 20, link, df_entity(40)) &&
        df_set(&edit, 50, link, df_entity(99)) &&
        df_set(&edit, 60, link, df_entity(70)) &&
        df_set(&edit, 70, link, df_entity(60)) && df_edit_apply(store, &edit) == DF_OK);
  CHECK(drawdo_linked_entities(watch->result, link, &ids) && ids.count == 7 &&
        !memcmp(ids.data, (uint32_t[]){40,10,30,20,50,60,70}, 7 * sizeof(uint32_t)));
  df_entities_free(&ids);
  df_edit_free(&edit);
  df_watch_remove(store, &watch);
}
static const ui_button_fields buttons = {
  DF_TRANSIENT|201, DF_TRANSIENT|202, DF_TRANSIENT|203, DF_TRANSIENT|204, DF_TRANSIENT|205,
  DF_TRANSIENT|206, DF_TRANSIENT|207, DF_TRANSIENT|208, DF_TRANSIENT|209, DF_TRANSIENT|210
};
static unsigned pointer(df_store *s, unsigned row, ui_pointer_phase phase, unsigned over) {
  df_edit e = {0};
  unsigned hit = drawdo_button_input(s, &e, &buttons, row, phase, over);
  CHECK(!e.failed && df_edit_apply(s, &e) == DF_OK);
  df_edit_free(&e);
  return hit;
}
static void bind_button(df_store *s, ui_button_spec b) {
  df_edit e = {0};
  drawdo_set_button_spec(&e, &buttons, 110, b);
  CHECK(!e.failed && df_edit_apply(s, &e) == DF_OK);
  df_edit_free(&e);
}
static void button_test(df_store *s) {
  ui_button_spec b = {"Stop", 7, 42, 5000000000LL, true};
  bind_button(s, b);
  CHECK(!pointer(s, 1, UI_POINTER_DOWN, 110));
  CHECK(!pointer(s, 2, UI_POINTER_UP, 110));
  CHECK(!pointer(s, 1, UI_POINTER_MOVE, 0));
  CHECK(drawdo_button_number(s, 1, buttons.capture) == 110);
  b.label = "Stop listening";
  bind_button(s, b);
  CHECK(pointer(s, 1, UI_POINTER_UP, 110) == 110);
  CHECK(!pointer(s, 1, UI_POINTER_UP, 110));
  for (unsigned i=0; i<4; ++i) {
    CHECK(!pointer(s, 1, UI_POINTER_DOWN, 110));
    ui_button_spec changed = b;
    if (i==0) changed.action++;
    if (i==1) changed.target++;
    if (i==2) changed.revision++;
    if (i==3) changed.enabled = false;
    bind_button(s, changed);
    CHECK(!pointer(s, 1, UI_POINTER_UP, 110));
    CHECK(!drawdo_button_number(s, 1, buttons.capture));
    bind_button(s, b);
  }
  b.enabled = false;
  bind_button(s, b);
  CHECK(!pointer(s, 1, UI_POINTER_DOWN, 110) && !drawdo_button_number(s, 1, buttons.capture));
  b.enabled = true;
  bind_button(s, b);
  CHECK(!pointer(s, 1, UI_POINTER_UP, 110));
  CHECK(!pointer(s, 1, UI_POINTER_DOWN, 110));
  CHECK(!pointer(s, 1, UI_POINTER_UP, 111));
  CHECK(!pointer(s, 1, UI_POINTER_DOWN, 110));
  CHECK(!pointer(s, 1, UI_POINTER_CANCEL, 110));
  CHECK(!pointer(s, 1, UI_POINTER_UP, 110));
}
static void component_test(df_store *s) {
  const uint32_t a = DF_TRANSIENT | 100;
  ui_component_fields f = {a, a+1, a+2, a+3, a+4, a+5, a+6, a+7, a+8};
  df_edit e = {0};
  df_value raw;
  drawdo_place_component(&e, &f, 101, (ui_rect){12, 8, 44, 44}, true, "Run");
  CHECK(df_edit_apply(s, &e) == DF_OK && df_store_get(s, 101, f.x, &raw) == DF_OK);
  drawdo_place_component(&e, &f, 101, (ui_rect){0}, false, NULL);
  CHECK(df_edit_apply(s, &e) == DF_OK && df_store_get(s, 101, f.x, &raw) == DF_ABSENT);
  drawdo_place_component(&e, &f, 101, (ui_rect){20, 8, 44, 44}, true, NULL);
  CHECK(df_edit_apply(s, &e) == DF_OK && !strcmp(df_store_text_z(s, 101, f.label), "Run"));
  df_edit_free(&e);
  uint32_t capture = 0;
  CHECK(!drawdo_component_press(&capture, UI_POINTER_DOWN, 101) && capture == 101);
  CHECK(!drawdo_component_press(&capture, UI_POINTER_UP, 102) && !capture);
  CHECK(!drawdo_component_press(&capture, UI_POINTER_DOWN, 101));
  CHECK(!drawdo_component_press(&capture, UI_POINTER_CANCEL, 101) && !capture);
  CHECK(!drawdo_component_press(&capture, UI_POINTER_UP, 101));
  CHECK(!drawdo_component_press(&capture, UI_POINTER_DOWN, 101));
  CHECK(drawdo_component_press(&capture, UI_POINTER_UP, 101) == 101 && !capture);
}
static void control_test(df_store *s) {
  ui_rect r={10,20,300,32};
  ui_rect left=drawdo_row(r,4,2,0), right=drawdo_row(r,4,2,1);
  CHECK(left.w==148 && right.x==162 && right.h==32);
  ui_rect top=drawdo_column(r,2,2,0), bottom=drawdo_column(r,2,2,1);
  CHECK(top.h==15 && bottom.y==37 && bottom.w==300);
  left=drawdo_split(r,.25f,4,0);
  right=drawdo_split(r,.25f,4,1);
  CHECK(left.w==74 && right.x==88 && right.w==222);
  CHECK(drawdo_center(r,100,12).x==110 && drawdo_inset(r,3).h==26);
  CHECK(!drawdo_row(r,4,0,0).w && !drawdo_row(r,4,2,2).h);
  CHECK(!drawdo_column(r,4,0,0).h && !drawdo_split(r,.25f,4,2).w);
  CHECK(drawdo_row(r,4,1,0).w==r.w && drawdo_column(r,4,1,0).h==r.h);
  CHECK(!drawdo_row(r,320,2,0).w && !drawdo_row(r,320,2,1).w);

  enum { id=120, row=99 };
  df_match m[UI_BUTTON_FIELDS];
  df_watch *all=df_watch_query(s,drawdo_query_controls(m),(df_closure){0});
  df_watch *only=df_watch_query(s,drawdo_query_buttons(m),(df_closure){0});
  df_watch *hits=df_watch_query(s,drawdo_query_interactive(m),(df_closure){0});
  df_watch *click=df_watch_query(s,drawdo_query_activation(m,id),(df_closure){0});
  CHECK(all && only && hits && click);
  df_edit e={0};
  drawdo_set_button(&e,id,(ui_button){.bounds=r,.label="Play",.enabled=true,.background=33});
  drawdo_place_component(&e,&ui_components,121,r,false,"Title");
  CHECK(df_edit_apply(s,&e)==DF_OK);
  CHECK(drawdo_visible(all->result,121) && !drawdo_visible(only->result,121));
  CHECK(drawdo_interactive(hits->result,id) && !drawdo_visible(hits->result,121));
  ui_button b=drawdo_get_button(only->result,id);
  CHECK(b.bounds.w==300 && b.action==id && b.enabled && b.background==33);
  CHECK(!b.activated && !b.pressed && !b.hovered && !strcmp(b.label,"Play"));
  drawdo_set_label(&e,id,"Resume");
  drawdo_set_pressed(&e,id,true);
  drawdo_set_hovered(&e,id,true);
  drawdo_set_capture(&e,s,row,id);
  drawdo_set_interactive(&e,id,false);
  CHECK(df_edit_apply(s,&e)==DF_OK && drawdo_captured(s,row)==id);
  b=drawdo_get_button(only->result,id);
  CHECK(!strcmp(b.label,"Resume") && b.enabled && b.hovered && b.pressed && b.background==33);
  CHECK(!drawdo_visible(hits->result,id) && drawdo_visible(all->result,id));
  drawdo_set_activated(&e,id,5000000000LL);
  drawdo_set_activated(&e,121,12);
  drawdo_set_visible(&e,id,false);
  CHECK(df_edit_apply(s,&e)==DF_OK && !drawdo_visible(only->result,id));
  CHECK(df_view_size(click->result)==1 && drawdo_activated(click->result,id)==5000000000LL);
  drawdo_set_visible(&e,id,true);
  drawdo_set_interactive(&e,id,true);
  drawdo_set_enabled(&e,id,false);
  CHECK(df_edit_apply(s,&e)==DF_OK && drawdo_visible(hits->result,id));
  CHECK(!drawdo_interact_button(s,&e,row,UI_POINTER_UP,id,101));
  CHECK(df_edit_apply(s,&e)==DF_OK && !drawdo_captured(s,row));
  CHECK(!drawdo_pressed(only->result,id) && !drawdo_hovered(only->result,id));
  CHECK(drawdo_activated(only->result,id)==5000000000LL && !drawdo_enabled(only->result,id));
  drawdo_set_enabled(&e,id,true);
  CHECK(df_edit_apply(s,&e)==DF_OK);
  CHECK(!drawdo_interact_button(s,&e,row,UI_POINTER_DOWN,id,102));
  CHECK(df_edit_apply(s,&e)==DF_OK && drawdo_pressed(only->result,id));
  drawdo_set_label(&e,id,"Start");
  CHECK(df_edit_apply(s,&e)==DF_OK && drawdo_pressed(only->result,id));
  CHECK(drawdo_interact_button(s,&e,row,UI_POINTER_UP,id,103)==id);
  CHECK(df_edit_apply(s,&e)==DF_OK && drawdo_activated(click->result,id)==103);
  CHECK(!drawdo_pressed(only->result,id) && drawdo_hovered(only->result,id));
  df_edit_free(&e);
  df_watch_remove(s,&all);
  df_watch_remove(s,&only);
  df_watch_remove(s,&hits);
  df_watch_remove(s,&click);
}
/* The offscreen scene needs label metrics but no window or GPU. */
static const char *painted;
bool drawdo_text(ui_label *out, const char *text, float font, float scale, float w, float h) {
  CHECK(text && font>0 && scale>0 && w>0 && h>0);
  painted=text;
  *out=(ui_label){.view=1,.w=w,.h=font,.content_width=w};
  return true;
}
static void value_controls_test(df_store *s) {
  enum { row=151, sound=152, gain=153, search=154 };
  df_match m[UI_CONTROL_FIELDS];
  df_watch *controls=df_watch_query(s,drawdo_query_controls(m),(df_closure){0});
  CHECK(controls);
  df_edit e={0};
  ui_toggle t={.bounds={5,5,40,22},.enabled=true};
  ui_slider g={.bounds={10,40,100,22},.min=-10,.max=30,.enabled=true};
  ui_input q={.bounds={5,80,150,30},.placeholder="Search",.enabled=true};
  drawdo_set_checked(&e,sound,true);
  drawdo_set_value(&e,gain,25);
  drawdo_set_toggle(&e,sound,t);
  drawdo_set_slider(&e,gain,g);
  drawdo_set_input(&e,search,q);
  CHECK(df_edit_apply(s,&e)==DF_OK);
  CHECK(drawdo_get_toggle(controls->result,sound).checked);
  CHECK(drawdo_get_slider(controls->result,gain).value==25);
  ui_input_style style={.fill=1,.ink=2,.placeholder=3,.font=13,.scale=2,.padding=4};
  ui_scene scene={0};
  ui_canvas c=drawdo_begin_scene(&scene,(ui_rect){0,0,300,160});
  drawdo_draw_input(c,drawdo_get_input(controls->result,search),style);
  CHECK(painted && !strcmp(painted,"Search"));
  CHECK(drawdo_interact_input(&e,controls->result,search,"café"));
  q.bounds.w=190;
  drawdo_set_input(&e,search,q);
  CHECK(df_edit_apply(s,&e)==DF_OK);
  CHECK(!drawdo_interact_input(&e,controls->result,search,"café"));
  CHECK(!drawdo_interact_input(&e,controls->result,0,"lost focus"));
  ui_input got=drawdo_get_input(controls->result,search);
  CHECK(got.bounds.w==190 && !strcmp(got.text,"café"));
  drawdo_draw_input(c,got,style);
  CHECK(!strcmp(painted,"café"));
  drawdo_set_enabled(&e,search,false);
  CHECK(df_edit_apply(s,&e)==DF_OK && !drawdo_interact_input(&e,controls->result,search,"disabled"));

  for (int cancel=1;cancel>=0;--cancel) {
    drawdo_interact_button(s,&e,row,UI_POINTER_DOWN,sound,4);
    CHECK(df_edit_apply(s,&e)==DF_OK);
    drawdo_set_toggle(&e,sound,t);
    CHECK(df_edit_apply(s,&e)==DF_OK && drawdo_pressed(controls->result,sound));
    if (cancel) {
      drawdo_interact_button(s,&e,row,UI_POINTER_CANCEL,0,5);
      CHECK(df_edit_apply(s,&e)==DF_OK);
    }
    uint32_t activated=drawdo_interact_button(s,&e,row,UI_POINTER_UP,sound,6);
    CHECK(drawdo_interact_toggle(&e,controls->result,activated)==!cancel);
    CHECK(df_edit_apply(s,&e)==DF_OK && drawdo_get_toggle(controls->result,sound).checked==cancel);
  }
  drawdo_interact_button(s,&e,row,UI_POINTER_DOWN,gain,7);
  CHECK(drawdo_interact_slider(s,&e,row,controls->result,gain,UI_POINTER_DOWN,gain,60));
  CHECK(df_edit_apply(s,&e)==DF_OK && drawdo_get_slider(controls->result,gain).value==10);
  g.bounds.w=130;
  drawdo_set_slider(&e,gain,g);
  CHECK(df_edit_apply(s,&e)==DF_OK && drawdo_captured(s,row)==gain);
  CHECK(drawdo_get_slider(controls->result,gain).value==10 && drawdo_pressed(controls->result,gain));
  drawdo_interact_button(s,&e,row,UI_POINTER_MOVE,0,8);
  CHECK(drawdo_interact_slider(s,&e,row,controls->result,gain,UI_POINTER_MOVE,0,220));
  CHECK(df_edit_apply(s,&e)==DF_OK && drawdo_get_slider(controls->result,gain).value==30);
  drawdo_interact_button(s,&e,row,UI_POINTER_UP,0,9);
  CHECK(drawdo_interact_slider(s,&e,row,controls->result,gain,UI_POINTER_UP,0,-34));
  CHECK(df_edit_apply(s,&e)==DF_OK && !drawdo_captured(s,row));
  CHECK(drawdo_get_slider(controls->result,gain).value==-10);
  CHECK(!drawdo_interact_slider(s,&e,row,controls->result,gain,UI_POINTER_MOVE,gain,50));
  drawdo_set_enabled(&e,gain,false);
  CHECK(df_edit_apply(s,&e)==DF_OK);
  drawdo_interact_button(s,&e,row,UI_POINTER_DOWN,gain,10);
  CHECK(!drawdo_interact_slider(s,&e,row,controls->result,gain,UI_POINTER_DOWN,gain,70));
  CHECK(df_edit_apply(s,&e)==DF_OK && !drawdo_captured(s,row));
  ui_track_style track={1,2,3};
  size_t n=scene.count;
  drawdo_draw_slider(c,drawdo_get_slider(controls->result,gain),track);
  CHECK(scene.count>n);
  n=scene.count;
  drawdo_draw_toggle(c,drawdo_get_toggle(controls->result,sound),track);
  CHECK(scene.count>n && !scene.failed);
  drawdo_free_scene(&scene);
  g.max=g.min;
  drawdo_set_slider(&e,gain,g);
  CHECK(df_edit_apply(s,&e)==DF_ERROR);
  CHECK(drawdo_get_slider(controls->result,gain).max==30);
  df_watch_remove(s,&controls);
  df_edit_free(&e);
}

int main(void) {
  char path[] = "/tmp/drawdo-walk-XXXXXX";
  CHECK(mkdtemp(path));
  df_buffer error = {0};
  df_store *s = df_store_open_scoped(&(df_options){path, "walk", DF_BUFFERED, 1 << 24}, &error);
  CHECK(s);
  linked_test(s);
  component_test(s);
  button_test(s);
  control_test(s);
  value_controls_test(s);
  df_edit e = {0};
  CHECK(df_set(&e, 9, page_x, df_real(0)) && df_set(&e, 8, page_x, df_real(100)));
  CHECK(df_set(&e, 6, row_y, df_real(0)) && df_set(&e, 5, row_y, df_real(70)));
  CHECK(df_set(&e, 4, row_y, df_real(100)) && df_set(&e, 7, row_y, df_real(250)));
  CHECK(df_set(&e, 3, ink_y, df_real(10)) && df_edit_apply(s, &e) == DF_OK);
  df_watch *x = source(s, page_x), *y = source(s, row_y), *z = source(s, ink_y);
  CHECK(x && y && z);
  df_index *by_x = df_order(x->result, page_x), *by_y = df_order(y->result, row_y),
           *by_ink = df_order(z->result, ink_y);
  df_watch *pages = NULL, *rows = NULL, *strokes = NULL, *mini = NULL;
  ui_scene scene = {0};
  ui_canvas screen = drawdo_begin_scene(&scene, (ui_rect){0, 0, 100, 100});
  dispatch_test(s, by_y, by_ink, screen);
  trace t = {0};
  CHECK(drawdo_project_range(&pages, by_x, screen, UI_BY_X, 100) &&
        record(pages, screen, UI_FORWARD, page_x, 0, &t));
  expect(&t, (uint32_t[]){9}, 1);
  CHECK(drawdo_project_range(&rows, by_y, screen, UI_BY_Y, 30) &&
        record(rows, screen, UI_FORWARD, row_y, 0, &t));
  CHECK(drawdo_project_range(&strokes, by_ink, screen, UI_BY_Y, 5) &&
        record(strokes, screen, UI_FORWARD, ink_y, 0, &t));
  expect(&t, (uint32_t[]){6, 5, 3}, 3);
  CHECK(!mini && df_store_watch_count(s) == 6);
  uint64_t first = rows->id;
  ui_canvas mid = drawdo_transform(screen, -50, 0, 1, 0);
  CHECK(drawdo_project_range(&pages, by_x, mid, UI_BY_X, 100) &&
        record(pages, mid, UI_FORWARD, page_x, 0, &t));
  expect(&t, (uint32_t[]){9, 8}, 2);
  ui_canvas left = drawdo_clip(mid, (ui_rect){0, 0, 100, 100});
  ui_canvas right = drawdo_transform(drawdo_clip(mid, (ui_rect){100, 0, 100, 100}), 100, -50, .5f, 0);
  CHECK(drawdo_project_range(&rows, by_y, left, UI_BY_Y, 30) &&
        record(rows, left, UI_FORWARD, row_y, 0, &t));
  CHECK(drawdo_project_range(&strokes, by_ink, left, UI_BY_Y, 5) &&
        record(strokes, left, UI_FORWARD, ink_y, 0, &t));
  CHECK(drawdo_project_range(&mini, by_y, right, UI_BY_Y, 30) &&
        record(mini, right, UI_FORWARD, row_y, 0, &t));
  CHECK(t.clips[0].w == 50 && t.clips[3].x == 50 && t.clips[3].w == 50);
  CHECK(t.at[0].x == -50 && t.at[3].x == 50 && t.at[4].y == 75);
  expect(&t, (uint32_t[]){6, 5, 3, 4, 7}, 5);
  ui_canvas scrolled = drawdo_transform(left, 0, -15, 1, 0);
  CHECK(record(rows, left, UI_REVERSE, row_y, 0, &t));
  CHECK(t.at[1].y == 0 && t.clips[1].w == 50);
  expect(&t, (uint32_t[]){5, 6}, 2);
  CHECK(drawdo_project_range(&rows, by_y, scrolled, UI_BY_Y, 30) &&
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
  CHECK(df_set(&e, 6, row_y, df_real(130)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(drawdo_project_range(&rows, by_y, scrolled, UI_BY_Y, 30) &&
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
  CHECK(df_set(&e, 6, z_attr, df_int(2)) && df_set(&e, 5, z_attr, df_int(3)) &&
        df_set(&e, 4, z_attr, df_int(1)) && df_edit_apply(s, &e) == DF_OK);
  df_match pair[] = {{df_var(0), row_y, df_var(1), true}, {df_var(0), z_attr, df_var(2), true}};
  df_watch *ordered = df_watch_query(s, (df_query_spec){pair, 2, false}, (df_closure){0});
  CHECK(ordered);
  df_watch *art = NULL;
  df_index *by_art = df_order(ordered->result, row_y);
  ui_canvas shifted = drawdo_transform(screen, 0, -65, 1, 0);
  CHECK(drawdo_project_range(&art, by_art, shifted, UI_BY_Y, 30) &&
        record(art, shifted, UI_FORWARD, row_y, z_attr, &t));
  expect(&t, (uint32_t[]){4, 6, 5}, 3);
  CHECK(drawdo_project_range(&art, by_art, shifted, UI_BY_Y, 30) &&
        record(art, shifted, UI_REVERSE, row_y, z_attr, &t));
  expect(&t, (uint32_t[]){5, 6, 4}, 3);
  CHECK(df_set(&e, 5, z_attr, df_int(1)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(record(art, shifted, UI_REVERSE, row_y, z_attr, &t));
  expect(&t, (uint32_t[]){6, 5, 4}, 3);
  CHECK(drawdo_project_range(&art, by_art, shifted, UI_BY_Y, 30) &&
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
