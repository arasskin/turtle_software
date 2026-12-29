#ifndef DATAFRIEND_SPACES_H
#define DATAFRIEND_SPACES_H
#include "db.h"

/* A field's ID is its entire key. A store name is only needed for an
 * explicitly joined read. Local policy belongs to the attribute entity. */
typedef struct df_attribute {
  uint32_t id;
  df_field_type type;
  df_lifetime lifetime;
  df_distribution distribution;
  const char *store;
  df_cardinality cardinality; /* Defaults to one on a new declaration. */
} df_attribute;

static inline uint32_t df_field_key(const df_attribute *field) {
  if (!field || !field->id || field->type < df_boolean || field->type > df_reference ||
      (field->cardinality && field->cardinality != df_one && field->cardinality != df_many) ||
      (field->cardinality == df_many && field->type != df_integer_value && field->type != df_reference) ||
      (field->store && (!*field->store || field->lifetime || field->distribution)) ||
      (field->lifetime && field->lifetime != df_persistent && field->lifetime != df_transient) ||
      (field->distribution && field->distribution != df_local && field->distribution != df_published))
    return 0;
  return field->id;
}
/* A declaration is also a normal edit. Include initial facts in the same
 * edit to avoid publishing data before the policy has been installed. */
static inline bool df_declare_attribute(df_edit *e, const df_attribute *f) {
  if (!df_field_key(f) || f->store) {
    e->failed = true;
    return false;
  }
  return df_edit_set(e, f->id, DF_ATTRIBUTE_LIFETIME, df_int(f->lifetime ? f->lifetime : df_persistent)) &&
         df_edit_set(e, f->id, DF_ATTRIBUTE_DISTRIBUTION, df_int(f->distribution ? f->distribution : df_local)) &&
         df_edit_set(e, f->id, DF_ATTRIBUTE_TYPE, df_int(f->type)) &&
         (!f->cardinality || df_edit_set(e, f->id, DF_ATTRIBUTE_CARDINALITY, df_int(f->cardinality)));
}
static inline bool df_field_accepts(const df_attribute *f, df_value v) {
  return df_value_type(v) == f->type && (f->cardinality == df_many || df_value_count(v) == 1);
}
static inline bool df_set_field(df_edit *e, uint32_t entity, const df_attribute *f, df_value v) {
  uint32_t k = df_field_key(f);
  if (!k || f->store || (!df_is_empty(v) && !df_field_accepts(f, v))) {
    e->failed = true;
    return false;
  }
  return df_edit_set(e, entity, k, v);
}
static inline bool df_unset_field(df_edit *e, uint32_t entity, const df_attribute *f) {
  uint32_t k = df_field_key(f);
  if (!k || f->store) {
    e->failed = true;
    return false;
  }
  return df_edit_unset(e, entity, k);
}
static inline df_status df_get_field(df_view *v, uint32_t entity, const df_attribute *f, df_value *out) {
  uint32_t k = df_field_key(f);
  if (!k || !out) return DF_ERROR;
  df_status status = df_view_get(v, entity, k, out);
  if (status == DF_OK && !df_field_accepts(f, *out)) {
    *out = (df_value){0};
    return DF_ERROR;
  }
  return status;
}
#ifdef DATAFRIEND_LEGACY_SLICES
static inline df_status df_slice_field(df_view *view, uint32_t id, const df_attribute *f, df_slice *out) {
  if (!out) return DF_ERROR;
  df_value v = {0};
  df_status status = df_get_field(view, id, f, &v);
  *out = df_borrow_encoded(v);
  return status;
}
#define df_get_field(s,i,a,p) _Generic((p), df_slice *: df_slice_field, default: df_get_field)(s,i,a,p)
#endif
#endif
