#ifndef DATAFRIEND_SPACES_H
#define DATAFRIEND_SPACES_H
#include "db.h"

/* The store owns the entity ID space. Within it there is one namespace
 * per (lifetime, distribution) pair. A store name selects another group
 * for a read, never for an implicit write. */
typedef enum { df_persistent = 1, df_transient } df_lifetime;
typedef enum { df_local = 1, df_published } df_distribution;
typedef struct df_space {
  df_lifetime lifetime;
  df_distribution distribution;
  const char *store;
} df_space;
typedef enum {
  df_boolean = 1, df_text_value, df_integer_value, df_number, df_binary, df_reference
} df_field_type;
typedef struct df_attribute {
  const df_space *space;
  uint32_t id;
  df_field_type type;
} df_attribute;

/* Keep the old physical keys so existing indexes, revisions, IPC,
 * saved queries and mixed edits continue to work without conversion. */
static inline uint32_t df_field_key(const df_attribute *field) {
  if (!field || !field->space || !field->id || field->id >= DF_LOCAL ||
      field->type < df_boolean || field->type > df_reference)
    return 0;
  const df_space *space = field->space;
  if (space->distribution != df_local && space->distribution != df_published)
    return 0;
  bool shared = space->distribution == df_published;
  if (space->lifetime == df_persistent)
    return field->id | (shared ? DF_SHARED : DF_LOCAL);
  if (space->lifetime == df_transient)
    return field->id | (shared ? DF_PRESENCE : DF_TRANSIENT);
  return 0;
}
static inline bool df_set_field(df_edit *e, uint32_t entity, const df_attribute *f, df_value v) {
  uint32_t k = df_field_key(f);
  if (!k || f->space->store || v.tag != f->type) {
    e->failed = true;
    return false;
  }
  return df_edit_set(e, entity, k, v);
}
static inline bool df_unset_field(df_edit *e, uint32_t entity, const df_attribute *f) {
  uint32_t k = df_field_key(f);
  if (!k || f->space->store) {
    e->failed = true;
    return false;
  }
  return df_edit_unset(e, entity, k);
}
static inline df_status df_get_field(df_view *v, uint32_t entity, const df_attribute *f, df_slice *out) {
  uint32_t k = df_field_key(f);
  if (!k || !out) return DF_ERROR;
  df_status status = df_view_get(v, entity, k, out);
  if (status == DF_OK && (!out->size || out->data[0] != f->type)) {
    *out = (df_slice){0};
    return DF_ERROR;
  }
  return status;
}
#endif
