#ifndef DATAFRIEND_LEGACY_H
#define DATAFRIEND_LEGACY_H
/* Source compatibility for saved native C programs. Select by the caller's
 * type, with no casts between the old span ABI and the new value ABI. */
#include "borrow.h"

static inline df_status df_slice_store_get(df_store *s, uint32_t id, uint32_t a, df_slice *out) {
  if (!out) return DF_ERROR;
  df_value v;
  df_status status = df_store_get(s, id, a, &v);
  *out = df_borrow_encoded(v);
  return status;
}
static inline df_status df_slice_view_get(df_view *view, uint32_t id, uint32_t a, df_slice *out) {
  if (!out) return DF_ERROR;
  df_value v;
  df_status status = df_view_get(view, id, a, &v);
  *out = df_borrow_encoded(v);
  return status;
}
static inline df_value df_slice_value(df_slice span) { return df_encoded(span.data, span.size); }
static inline df_value df_keep_value(df_value v) { return v; }
#define df_store_get(s,i,a,p) _Generic((p), df_slice *: df_slice_store_get, default: df_store_get)(s,i,a,p)
#define df_view_get(s,i,a,p) _Generic((p), df_slice *: df_slice_view_get, default: df_view_get)(s,i,a,p)
#define DF_INPUT(v) _Generic((v), df_slice: df_slice_value, default: df_keep_value)(v)
#define df_value_int(v,p) df_value_int(DF_INPUT(v),p)
#define df_value_bool(v,p) df_value_bool(DF_INPUT(v),p)
#define df_value_real(v,p) df_value_real(DF_INPUT(v),p)
#define df_value_entity(v,p) df_value_entity(DF_INPUT(v),p)
#define df_value_bytes(v,p) df_value_bytes(DF_INPUT(v),p)
#define df_value_text(v,p) df_value_text(DF_INPUT(v),p)
#endif
