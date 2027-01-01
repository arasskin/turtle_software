#ifndef DRAWDO_UI_VIEW_H
#define DRAWDO_UI_VIEW_H
#include "datafriend_db.h"
#include "datafriend_core.h"
#include <math.h>

/* For single-subject views. The query binds the entity, so the reader only
 * supplies the attribute. For multi-entity views use datafriend_view_get directly. */
static inline DatafriendValue drawdo_ui_view_value(DatafriendView *view, uint32_t attribute) {
  uint64_t key;
  DatafriendValue value = {0};
  if (view && datafriend_view_at(view, 0, &key))
    datafriend_view_get(view, (uint32_t)(key >> 32), attribute, &value);
  return value;
}
static inline int64_t drawdo_ui_view_int(DatafriendView *view, uint32_t attribute) {
  int64_t n = 0;
  datafriend_value_int(drawdo_ui_view_value(view, attribute), &n);
  return n;
}
static inline double drawdo_ui_view_real(DatafriendView *view, uint32_t attribute) {
  double n;
  return datafriend_value_real(drawdo_ui_view_value(view, attribute), &n) == DF_OK && isfinite(n) ? n : 0;
}
static inline bool drawdo_ui_view_bool(DatafriendView *view, uint32_t attribute) {
  bool value = false;
  datafriend_value_bool(drawdo_ui_view_value(view, attribute), &value);
  return value;
}
/* Borrowed until the next mutation or release of the view. */
static inline const char *drawdo_ui_view_text(DatafriendView *view, uint32_t attribute) {
  const char *text = datafriend_value_text_z(drawdo_ui_view_value(view, attribute));
  return text ? text : "";
}
#endif
