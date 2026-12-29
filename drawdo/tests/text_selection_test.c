#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "ui/text_selection.h"
#include "datafriend/borrow.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void check_selection(df_store *s) {
  df_edit e = {0};
  df_match fields[UI_CONTROL_FIELDS];
  df_watch *labels = df_watch_query(s, drawdo_query_controls(fields), (df_closure){0});
  assert(labels);
  const unsigned ids[] = {10, 11};
  drawdo_set_selectable_text(&e, 10, (ui_rect){0, 0, 100, 20}, "Hi café");
  drawdo_set_selectable_text(&e, 11, (ui_rect){0, 20, 100, 20}, "there!");
  assert(df_edit_apply(s, &e) == DF_OK);
  assert(drawdo_interactive(labels->result, 10));

  ui_text_selection v = {0};
  ui_pointer_event p = {UI_POINTER_DOWN, 1, {10, 26}, 1};
  ui_text_hit hit = {5, {0, 5}, {0, 6}};
  assert(drawdo_get_text_action(v, p.phase, true, UI_TEXT_IGNORE) == UI_TEXT_SELECT);
  v = drawdo_get_text_gesture(v, p, 11, hit);
  assert(v.dragging && !drawdo_get_selected_labels(labels->result, ids, 2, v));
  p.phase = UI_POINTER_UP;
  p.point.y = 6;
  assert(drawdo_get_text_action(v, p.phase, false, UI_TEXT_IGNORE) == UI_TEXT_SELECT);
  v = drawdo_get_text_gesture(v, p, 10, (ui_text_hit){.offset=3});
  drawdo_set_text_selection(&e, 40, v);
  assert(df_edit_apply(s, &e) == DF_OK);
  v = drawdo_get_text_selection(s, 40);
  assert(!v.dragging && v.anchor.block == 11 && v.focus.block == 10);
  assert(!drawdo_get_text_selection(s, 41).anchor.block);
  assert(drawdo_get_text_action(v, UI_POINTER_CANCEL, false, UI_TEXT_IGNORE) == UI_TEXT_CLEAR);
  assert(drawdo_get_text_action(v, UI_POINTER_IDLE, false, UI_TEXT_COPY) == UI_TEXT_COPY);
  char *text = drawdo_get_selected_labels(labels->result, ids, 2, v);
  const char *expected = "café\nthere";
  assert(text && !strcmp(text, expected));

  const ui_copy_fields copy = {DF_TRANSIENT|201, DF_TRANSIENT|202, DF_TRANSIENT|203, DF_TRANSIENT|204, 42};
  drawdo_set_copy_request(&e, 1, &copy, 7, text, strlen(text));
  free(text);
  assert(df_edit_apply(s, &e) == DF_OK);
  df_value raw; df_slice bytes;
  assert(df_store_get(s, 1, copy.payload, &raw) == DF_OK && df_value_bytes(raw, &bytes) == DF_OK);
  assert(bytes.size == strlen(expected) && !memcmp(bytes.data, expected, bytes.size));
  assert(drawdo_button_number(s, 1, copy.request) == 42 && drawdo_button_number(s, 1, copy.serial) == 7);
  assert(drawdo_button_number(s, 1, copy.consumed) == 7);

  p = (ui_pointer_event){UI_POINTER_DOWN, 1, {10, 26}, 1.2};
  v = drawdo_get_text_gesture(v, p, 11, hit);
  assert(v.clicks == 2 && v.anchor.offset == 0 && v.focus.offset == 5);
  p.time = 1.4;
  v = drawdo_get_text_gesture(v, p, 11, hit);
  assert(v.clicks == 3 && v.focus.offset == 6);
  df_watch_remove(s, &labels);
  df_edit_free(&e);
}

int main(void) {
  char path[] = "/tmp/drawdo-selection-XXXXXX";
  assert(mkdtemp(path));
  df_buffer error = {0};
  df_store *s = df_store_open_scoped(&(df_options){path, "selection", DF_BUFFERED, 1 << 24}, &error);
  assert(s);
  check_selection(s);
  assert(df_store_close(s, &error) == DF_OK);
  const char *names[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (size_t i = 0; i < 3; i++) {
    char file[256];
    snprintf(file, sizeof file, "%s/%s", path, names[i]);
    unlink(file);
  }
  assert(!rmdir(path));
  return 0;
}
