#ifndef DRAWDO_UI_SETTINGS_H
#define DRAWDO_UI_SETTINGS_H
#include "ids.h"
#include "datafriend/spaces.h"
#include <math.h>

// A setting describes one editable fact. Its default is never inserted by a read.
typedef struct {
  int64_t integer;
  double real;
  bool boolean;
  const char *text;
} ui_setting_value;

typedef struct {
  unsigned element;
  const df_attribute *attribute;
  ui_setting_value initial;
  bool bounded;
  ui_setting_value min, max;
} ui_setting_args;

static inline bool drawdo_setting_accepts(const ui_setting_args *b, ui_setting_value v) {
  switch (b->attribute->type) {
    case df_integer_value:
      return !v.text && !v.real && !v.boolean &&
             (!b->bounded || (v.integer >= b->min.integer && v.integer <= b->max.integer));
    case df_number:
      return !v.text && !v.integer && !v.boolean && isfinite(v.real) &&
             (!b->bounded || (v.real >= b->min.real && v.real <= b->max.real));
    case df_boolean:
      return !b->bounded && !v.text && !v.real && !v.integer;
    case df_text_value:
      return !b->bounded && v.text && !v.real && !v.integer && !v.boolean;
    default: return false;
  }
}

static inline bool drawdo_setting_valid(const ui_setting_args *b) {
  if (!b || !df_attribute_key(b->attribute) || b->attribute->store ||
      !drawdo_setting_accepts(b,b->initial)) return false;
  if (b->bounded) return drawdo_setting_accepts(b,b->min) && drawdo_setting_accepts(b,b->max);
  return !b->min.integer && !b->min.real && !b->min.text && !b->min.boolean &&
         !b->max.integer && !b->max.real && !b->max.text && !b->max.boolean;
}

// Only store/view text is borrowed here. A stale override leaves the raw fact intact.
static inline ui_setting_value drawdo_setting_resolve(const ui_setting_args *b, df_value raw) {
  ui_setting_value value = {0};
  switch (b->attribute->type) {
    case df_integer_value:
      if (df_value_int(raw,&value.integer) != DF_OK) return b->initial;
      break;
    case df_number:
      if (df_value_real(raw,&value.real) != DF_OK) return b->initial;
      break;
    case df_boolean:
      if (df_value_bool(raw,&value.boolean) != DF_OK) return b->initial;
      break;
    case df_text_value:
      if (!df_text_without_nul(raw)) return b->initial;
      value.text = df_value_text_z(raw);
      break;
    default: return b->initial;
  }
  return drawdo_setting_accepts(b,value) ? value : b->initial;
}

static inline bool drawdo_setting_allows(const ui_setting_args *b, df_value raw) {
  if (!b || df_value_type(raw) != b->attribute->type) return false;
  ui_setting_value v = {0};
  switch (b->attribute->type) {
    case df_integer_value: if (df_value_int(raw,&v.integer) != DF_OK) return false; break;
    case df_number: if (df_value_real(raw,&v.real) != DF_OK) return false; break;
    case df_boolean: return !b->bounded;
    case df_text_value: return !b->bounded && df_text_without_nul(raw);
    default: return false;
  }
  return drawdo_setting_accepts(b,v);
}
#endif
