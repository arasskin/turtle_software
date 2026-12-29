#ifndef DATAFRIEND_SPACES_H
#define DATAFRIEND_SPACES_H
#include "db.h"

/* An attribute's ID is its entire key. A store name is only needed for an
 * explicitly joined read. Local policy belongs to the attribute entity. */
typedef struct df_attribute {
  uint32_t id;
  df_attribute_type type;
  df_lifetime lifetime;
  df_distribution distribution;
  const char *store;
  df_cardinality cardinality; /* Defaults to one on a new declaration. */
} df_attribute;

static inline uint32_t df_attribute_key(const df_attribute *attribute) {
  if (!attribute || attribute->id < DF_FIRST_ATTRIBUTE || attribute->type < df_boolean ||
      attribute->type > df_reference ||
      (attribute->cardinality && attribute->cardinality != df_one && attribute->cardinality != df_many) ||
      (attribute->cardinality == df_many && attribute->type != df_integer_value && attribute->type != df_reference) ||
      (attribute->store && (!*attribute->store || attribute->lifetime || attribute->distribution)) ||
      (attribute->lifetime && attribute->lifetime != df_persistent && attribute->lifetime != df_session && attribute->lifetime != df_instance) ||
      (attribute->distribution && attribute->distribution != df_local && attribute->distribution != df_published))
    return 0;
  return attribute->id;
}
/* A declaration is also a normal edit. Include initial facts in the same
 * edit to avoid publishing data before the policy has been installed. */
static inline bool df_declare_attribute(df_edit *e, const df_attribute *f) {
  if (!df_attribute_key(f) || f->store) {
    e->failed = true;
    return false;
  }
  return df_set(e, f->id, DF_ATTRIBUTE_LIFETIME, df_int(f->lifetime ? f->lifetime : df_persistent)) &&
         df_set(e, f->id, DF_ATTRIBUTE_DISTRIBUTION, df_int(f->distribution ? f->distribution : df_local)) &&
         df_set(e, f->id, DF_ATTRIBUTE_TYPE, df_int(f->type)) &&
         (!f->cardinality || df_set(e, f->id, DF_ATTRIBUTE_CARDINALITY, df_int(f->cardinality)));
}
static inline bool df_attribute_accepts(const df_attribute *f, df_value v) {
  return df_value_type(v) == f->type && (f->cardinality == df_many || df_value_count(v) == 1);
}
/* Checked operations validate the attribute declaration before staging a
 * write or exposing a result. Numeric operations still enforce store policy. */
static inline uint32_t df_checked_write_key(df_edit *edit, const df_attribute *a, df_value value) {
  uint32_t key = df_attribute_key(a);
  if (!key || a->store || (!df_is_empty(value) && !df_attribute_accepts(a, value))) {
    if (edit) edit->failed = true;
    return 0;
  }
  return key;
}
static inline bool df_set_checked(df_edit *edit, uint32_t entity, const df_attribute *a, df_value value) {
  uint32_t key = df_checked_write_key(edit, a, value);
  return key && df_set(edit, entity, key, value);
}
static inline bool df_unset_checked(df_edit *edit, uint32_t entity, const df_attribute *a) {
  uint32_t key = df_checked_write_key(edit, a, df_empty());
  return key && df_unset(edit, entity, key);
}
static inline bool df_producer_set_checked(df_producer producer, uint32_t entity, const df_attribute *a,
                                           df_value value) {
  uint32_t key = df_checked_write_key(producer._edit, a, value);
  return key && df_producer_set(producer, entity, key, value);
}

static inline df_status df_checked_read_result(const df_attribute *a, df_status status, df_value *out) {
  if (status == DF_OK && !df_attribute_accepts(a, *out)) {
    *out = (df_value){0};
    return DF_ERROR;
  }
  return status;
}
static inline df_status df_view_get_checked(df_view *view, uint32_t entity, const df_attribute *a, df_value *out) {
  uint32_t key = df_attribute_key(a);
  if (!key || !out) return DF_ERROR;
  return df_checked_read_result(a, df_view_get(view, entity, key, out), out);
}
static inline df_status df_store_get_checked(df_store *store, uint32_t entity, const df_attribute *a, df_value *out) {
  uint32_t key = df_attribute_key(a);
  if (!key || !out) return DF_ERROR;
  return df_checked_read_result(a, df_store_get(store, entity, key, out), out);
}
static inline df_status df_store_get_fresh_checked(df_store *store, uint32_t entity, const df_attribute *a,
                                                    df_value *out) {
  uint32_t key = df_attribute_key(a);
  if (!key || !out) return DF_ERROR;
  return df_checked_read_result(a, df_store_get_fresh(store, entity, key, out), out);
}
#endif
