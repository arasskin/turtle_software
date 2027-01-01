#ifndef DRAWDO_UI_SETTINGS_H
#define DRAWDO_UI_SETTINGS_H
#include "drawdo_ui_ids.h"
#include "datafriend_spaces.h"
#include <math.h>

// A setting describes one editable fact. Its default is never inserted by a read.
typedef struct {
  int64_t integer;
  double real;
  bool boolean;
  const char *text;
} DrawdoUiSettingValue;

typedef struct {
  unsigned element;
  const DatafriendAttribute *attribute;
  DrawdoUiSettingValue initial;
  bool bounded;
  DrawdoUiSettingValue min, max;
} DrawdoUiSettingArgs;

static inline bool drawdo_ui_setting_accepts(const DrawdoUiSettingArgs *b, DrawdoUiSettingValue v) {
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

static inline bool drawdo_ui_setting_valid(const DrawdoUiSettingArgs *b) {
  if (!b || !datafriend_attribute_key(b->attribute) || b->attribute->database_name ||
      !drawdo_ui_setting_accepts(b,b->initial)) return false;
  if (b->bounded) return drawdo_ui_setting_accepts(b,b->min) && drawdo_ui_setting_accepts(b,b->max);
  return !b->min.integer && !b->min.real && !b->min.text && !b->min.boolean &&
         !b->max.integer && !b->max.real && !b->max.text && !b->max.boolean;
}

// Only namespace/view text is borrowed here. A stale override leaves the raw fact intact.
static inline DrawdoUiSettingValue drawdo_ui_setting_resolve(const DrawdoUiSettingArgs *b, DatafriendValue raw) {
  DrawdoUiSettingValue value = {0};
  switch (b->attribute->type) {
    case df_integer_value:
      if (datafriend_value_int(raw,&value.integer) != DF_OK) return b->initial;
      break;
    case df_number:
      if (datafriend_value_real(raw,&value.real) != DF_OK) return b->initial;
      break;
    case df_boolean:
      if (datafriend_value_bool(raw,&value.boolean) != DF_OK) return b->initial;
      break;
    case df_text_value:
      if (!datafriend_text_without_nul(raw)) return b->initial;
      value.text = datafriend_value_text_z(raw);
      break;
    default: return b->initial;
  }
  return drawdo_ui_setting_accepts(b,value) ? value : b->initial;
}

static inline bool drawdo_ui_setting_allows(const DrawdoUiSettingArgs *b, DatafriendValue raw) {
  if (!b || datafriend_value_type(raw) != b->attribute->type) return false;
  DrawdoUiSettingValue v = {0};
  switch (b->attribute->type) {
    case df_integer_value: if (datafriend_value_int(raw,&v.integer) != DF_OK) return false; break;
    case df_number: if (datafriend_value_real(raw,&v.real) != DF_OK) return false; break;
    case df_boolean: return !b->bounded;
    case df_text_value: return !b->bounded && datafriend_text_without_nul(raw);
    default: return false;
  }
  return drawdo_ui_setting_accepts(b,v);
}
#endif
