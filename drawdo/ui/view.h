#ifndef DRAWDO_VIEW_H
#define DRAWDO_VIEW_H
#include "datafriend/db.h"
#include "datafriend/core.h"
#include <math.h>

/* For single-subject views. The query binds the entity, so the reader only
 * supplies the attribute. For multi-entity views use df_view_get directly. */
static inline df_value drawdo_view_value(df_view *view, uint32_t attribute) {
  uint64_t key;
  df_value value = {0};
  if (view && df_view_at(view, 0, &key))
    df_view_get(view, (uint32_t)(key >> 32), attribute, &value);
  return value;
}
static inline int64_t drawdo_view_int(df_view *view, uint32_t attribute) {
  int64_t n = 0;
  df_value_int(drawdo_view_value(view, attribute), &n);
  return n;
}
static inline double drawdo_view_real(df_view *view, uint32_t attribute) {
  double n;
  return df_value_real(drawdo_view_value(view, attribute), &n) == DF_OK && isfinite(n) ? n : 0;
}
static inline bool drawdo_view_bool(df_view *view, uint32_t attribute) {
  bool value = false;
  df_value_bool(drawdo_view_value(view, attribute), &value);
  return value;
}
/* Borrowed until the next mutation or release of the view. */
static inline const char *drawdo_view_text(df_view *view, uint32_t attribute) {
  const char *text = df_value_text_z(drawdo_view_value(view, attribute));
  return text ? text : "";
}
#endif
