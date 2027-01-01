#ifndef DATAFRIEND_SPACES_H
#define DATAFRIEND_SPACES_H
#include "datafriend_db.h"

/* An attribute's ID is its entire key. A namespace name is only needed for an
 * explicitly joined read. Local policy belongs to the attribute entity. */
typedef struct DatafriendAttribute {
  uint32_t id;
  DatafriendAttributeType type;
  DatafriendLifetime lifetime;
  DatafriendDistribution distribution;
  const char *database_name;
  DatafriendCardinality cardinality; /* Defaults to one on a new declaration. */
} DatafriendAttribute;

static inline uint32_t datafriend_attribute_key(const DatafriendAttribute *attribute) {
  if (!attribute || attribute->id < DF_FIRST_ATTRIBUTE || attribute->type < df_boolean ||
      attribute->type > df_reference ||
      (attribute->cardinality && attribute->cardinality != df_one && attribute->cardinality != df_many) ||
      (attribute->cardinality == df_many && attribute->type != df_integer_value && attribute->type != df_reference) ||
      (attribute->database_name && (!*attribute->database_name || attribute->lifetime || attribute->distribution)) ||
      (attribute->lifetime && attribute->lifetime != df_persistent && attribute->lifetime != df_session && attribute->lifetime != df_instance) ||
      (attribute->distribution && attribute->distribution != df_local && attribute->distribution != df_published))
    return 0;
  return attribute->id;
}
/* Ensure installs defaults once. Existing lifetime and distribution are
 * user-editable. A type or cardinality mismatch invalidates the whole edit.
 * The returned entity is provisional until the edit commits. */
#ifdef __cplusplus
extern "C" {
#endif
DF_API uint32_t datafriend_ensure_attribute(DatafriendEdit *edit, DatafriendDatabase *ns, DatafriendAttribute attribute);
DF_API bool datafriend_ensure_schema(DatafriendEdit *edit, DatafriendDatabase *ns, const DatafriendAttribute *schema, size_t count);
#ifdef __cplusplus
}
#endif

static inline bool datafriend_attribute_accepts(const DatafriendAttribute *f, DatafriendValue v) {
  return datafriend_value_type(v) == f->type && (f->cardinality == df_many || datafriend_value_count(v) == 1);
}
/* Checked operations validate the attribute declaration before staging a
 * write or exposing a result. Numeric operations still enforce namespace policy. */
static inline uint32_t datafriend_checked_write_key(DatafriendEdit *edit, const DatafriendAttribute *a, DatafriendValue value) {
  uint32_t key = datafriend_attribute_key(a);
  if (!key || a->database_name || (!datafriend_is_empty(value) && !datafriend_attribute_accepts(a, value))) {
    if (edit) edit->failed = true;
    return 0;
  }
  return key;
}
static inline bool datafriend_set_checked(DatafriendEdit *edit, uint32_t entity, const DatafriendAttribute *a, DatafriendValue value) {
  uint32_t key = datafriend_checked_write_key(edit, a, value);
  return key && datafriend_set(edit, entity, key, value);
}
static inline bool datafriend_unset_checked(DatafriendEdit *edit, uint32_t entity, const DatafriendAttribute *a) {
  uint32_t key = datafriend_checked_write_key(edit, a, datafriend_empty());
  return key && datafriend_unset(edit, entity, key);
}
static inline bool datafriend_producer_set_checked(DatafriendProducer producer, uint32_t entity, const DatafriendAttribute *a,
                                           DatafriendValue value) {
  uint32_t key = datafriend_checked_write_key(producer._edit, a, value);
  return key && datafriend_producer_set(producer, entity, key, value);
}

static inline DatafriendStatus datafriend_checked_read_result(const DatafriendAttribute *a, DatafriendStatus status, DatafriendValue *out) {
  if (status == DF_OK && !datafriend_attribute_accepts(a, *out)) {
    *out = (DatafriendValue){0};
    return DF_ERROR;
  }
  return status;
}
static inline DatafriendStatus datafriend_view_get_checked(DatafriendView *view, uint32_t entity, const DatafriendAttribute *a, DatafriendValue *out) {
  uint32_t key = datafriend_attribute_key(a);
  if (!key || !out) return DF_ERROR;
  return datafriend_checked_read_result(a, datafriend_view_get(view, entity, key, out), out);
}
static inline DatafriendStatus datafriend_get_checked(DatafriendDatabase *ns, uint32_t entity, const DatafriendAttribute *a, DatafriendValue *out) {
  uint32_t key = datafriend_attribute_key(a);
  if (!key || !out) return DF_ERROR;
  return datafriend_checked_read_result(a, datafriend_get(ns, entity, key, out), out);
}
static inline DatafriendStatus datafriend_get_fresh_checked(DatafriendDatabase *ns, uint32_t entity, const DatafriendAttribute *a,
                                                    DatafriendValue *out) {
  uint32_t key = datafriend_attribute_key(a);
  if (!key || !out) return DF_ERROR;
  return datafriend_checked_read_result(a, datafriend_get_fresh(ns, entity, key, out), out);
}
#endif
