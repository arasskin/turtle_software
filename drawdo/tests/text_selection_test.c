#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "drawdo_ui_text_selection.h"
#include "datafriend_borrow.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void check_selection(DatafriendDatabase *s) {
  DatafriendEdit e = {0};
  DatafriendMatch fields[UI_CONTROL_FIELDS];
  DatafriendWatch *labels = datafriend_watch_query(s, drawdo_ui_query_controls(fields), (DatafriendClosure){0});
  assert(labels);
  const unsigned ids[] = {10, 11};
  drawdo_ui_set_selectable_text(&e, 10, (DrawdoUiRect){0, 0, 100, 20}, "Hi café");
  drawdo_ui_set_selectable_text(&e, 11, (DrawdoUiRect){0, 20, 100, 20}, "there!");
  assert(datafriend_edit_apply(s, &e) == DF_OK);
  assert(drawdo_ui_interactive(labels->result, 10));

  DrawdoUiTextSelection v = {0};
  DrawdoUiPointerEvent p = {UI_POINTER_DOWN, 1, {10, 26}, 1};
  DrawdoUiTextHit hit = {5, {0, 5}, {0, 6}};
  assert(drawdo_ui_get_text_action(v, p.phase, true, UI_TEXT_IGNORE) == UI_TEXT_SELECT);
  v = drawdo_ui_get_text_gesture(v, p, 11, hit);
  assert(v.dragging && !drawdo_ui_get_selected_labels(labels->result, ids, 2, v));
  p.phase = UI_POINTER_UP;
  p.point.y = 6;
  assert(drawdo_ui_get_text_action(v, p.phase, false, UI_TEXT_IGNORE) == UI_TEXT_SELECT);
  v = drawdo_ui_get_text_gesture(v, p, 10, (DrawdoUiTextHit){.offset=3});
  drawdo_ui_set_text_selection(&e, 40, v);
  assert(datafriend_edit_apply(s, &e) == DF_OK);
  v = drawdo_ui_get_text_selection(s, 40);
  assert(!v.dragging && v.anchor.block == 11 && v.focus.block == 10);
  assert(!drawdo_ui_get_text_selection(s, 41).anchor.block);
  assert(drawdo_ui_get_text_action(v, UI_POINTER_CANCEL, false, UI_TEXT_IGNORE) == UI_TEXT_CLEAR);
  assert(drawdo_ui_get_text_action(v, UI_POINTER_IDLE, false, UI_TEXT_COPY) == UI_TEXT_COPY);
  char *text = drawdo_ui_get_selected_labels(labels->result, ids, 2, v);
  const char *expected = "café\nthere";
  assert(text && !strcmp(text, expected));

  const DrawdoUiCopyFields copy = {DF_TRANSIENT|201, DF_TRANSIENT|202, DF_TRANSIENT|203, DF_TRANSIENT|204, 42};
  drawdo_ui_set_copy_request(&e, 1, &copy, 7, text, strlen(text));
  free(text);
  assert(datafriend_edit_apply(s, &e) == DF_OK);
  DatafriendValue raw; DatafriendSlice bytes;
  assert(datafriend_get(s, 1, copy.payload, &raw) == DF_OK && datafriend_value_bytes(raw, &bytes) == DF_OK);
  assert(bytes.size == strlen(expected) && !memcmp(bytes.data, expected, bytes.size));
  assert(drawdo_ui_button_number(s, 1, copy.request) == 42 && drawdo_ui_button_number(s, 1, copy.serial) == 7);
  assert(drawdo_ui_button_number(s, 1, copy.consumed) == 7);

  p = (DrawdoUiPointerEvent){UI_POINTER_DOWN, 1, {10, 26}, 1.2};
  v = drawdo_ui_get_text_gesture(v, p, 11, hit);
  assert(v.clicks == 2 && v.anchor.offset == 0 && v.focus.offset == 5);
  p.time = 1.4;
  v = drawdo_ui_get_text_gesture(v, p, 11, hit);
  assert(v.clicks == 3 && v.focus.offset == 6);
  datafriend_watch_remove(s, &labels);
  datafriend_edit_free(&e);
}

int main(void) {
  char path[] = "/tmp/drawdo-selection-XXXXXX";
  assert(mkdtemp(path));
  DatafriendBuffer error = {0};
  DatafriendDatabase *s = datafriend_database_open_wire(&(DatafriendOptions){path, "selection", DF_BUFFERED, 1 << 24}, &error);
  assert(s);
  check_selection(s);
  assert(datafriend_database_close(s, &error) == DF_OK);
  const char *names[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (size_t i = 0; i < 3; i++) {
    char file[256];
    snprintf(file, sizeof file, "%s/%s", path, names[i]);
    unlink(file);
  }
  assert(!rmdir(path));
  return 0;
}
