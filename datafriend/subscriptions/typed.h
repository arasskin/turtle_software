#ifndef DATAFRIEND_TYPED_QUERY_H
#define DATAFRIEND_TYPED_QUERY_H
#include "datafriend/spaces.h"

typedef df_attribute Attribute;

/* Terms end at the first empty field. Variable numbers are shared across
 * terms. Reusing a variable across stores requires explicit opt-in. */
typedef struct {
  const Attribute *field;
  df_value subject, value;
  unsigned projection;
} Term;
// In .where, 1..64 are variables shared within a query. Zero selects a
// literal, including false, numeric zero and entity zero.
typedef struct {
  struct { unsigned variable, entity; } subject;
  const Attribute *field;
  struct {
    unsigned variable, entity;
    int64_t integer;
    double real;
    bool boolean;
    const char *text;
    df_slice bytes;
  } value;
  bool filter, optional;
} QueryPattern;
typedef struct df_typed_query {
  unsigned id;
  Term terms[32]; // Ordinary values are constants. Use df_var to bind.
  bool join_stores;
  // Alternative to terms. All listed fields are required and projected
  // from the same entity (including entity zero), in declaration order.
  unsigned entity;
  const Attribute *fields[32];
  QueryPattern where[32];
} Query;

static inline const Attribute *df_query_field_at(const Query *q, unsigned i) {
  if (q->fields[0]) return q->fields[i];
  return q->where[0].field ? q->where[i].field : q->terms[i].field;
}
static inline const char *df_query_pattern_error(const QueryPattern *p) {
  if (p->filter && p->optional)
    return "A query pattern cannot be both a filter and optional";
  if (p->subject.variable > 64 || p->value.variable > 64)
    return "Query pattern variables must be in the range 1 to 64";
  if (p->subject.variable && p->subject.entity)
    return "Use a subject variable or a fixed entity";
  if (p->optional && !p->value.variable)
    return "An optional field requires an output variable";
  df_attribute_type type = p->value.variable ? 0 : p->field->type;
  if ((type != df_boolean && p->value.boolean) ||
      (type != df_integer_value && p->value.integer) ||
      (type != df_number && p->value.real) ||
      ((type == df_text_value) != (p->value.text != NULL)) ||
      (type != df_reference && p->value.entity) ||
      (type != df_binary && (p->value.bytes.data || p->value.bytes.size)) ||
      (p->value.bytes.size && !p->value.bytes.data))
    return "Expected a variable or a literal matching the attribute type";
  return NULL;
}
static inline df_value df_query_pattern_value(const QueryPattern *p) {
  if (p->value.variable) return df_var((int)p->value.variable - 1);
  switch (p->field->type) {
  case df_reference: return df_entity(p->value.entity);
  case df_integer_value: return df_int(p->value.integer);
  case df_boolean: return df_bool(p->value.boolean);
  case df_number: return df_real(p->value.real);
  case df_text_value: return df_string_z(p->value.text);
  case df_binary: return df_bytes_value(p->value.bytes.data, p->value.bytes.size);
  }
  return (df_value){0};
}
static inline Term df_query_term_at(const Query *q, unsigned i) {
  if (q->fields[0])
    return (Term){q->fields[i], df_entity(q->entity), df_var((int)i + 1), true};
  if (!q->where[0].field) return q->terms[i];
  const QueryPattern *p = &q->where[i];
  df_value subject = p->subject.variable ?
    df_var((int)p->subject.variable - 1) : df_entity(p->subject.entity);
  return (Term){p->field, subject, df_query_pattern_value(p),
                p->optional ? DF_PULL : !p->filter};
}

static inline bool df_same_store_name(const char *left, const char *right) {
  return left == right || (left && right && !strcmp(left, right));
}
static inline unsigned df_query_term_count(const Query *q) {
  unsigned n = 0;
  while (n < 32 && df_query_field_at(q, n)) n++;
  return n;
}
// Shared by native registration and hosts that validate declarations at link time.
static inline const char *df_typed_query_error(const Query *q) {
  bool compact = q->fields[0] != NULL;
  bool patterns = q->where[0].field != NULL;
  if (!compact && q->entity) return "Query entity requires fields";
  unsigned count = df_query_term_count(q);
  if (!count) return "Empty query";
  for (unsigned j = 0; j < 32; ++j) {
    unsigned forms = (q->fields[j] != NULL) + (q->terms[j].field != NULL) +
                     (q->where[j].field != NULL);
    if (forms > 1 || (forms && !df_query_field_at(q, j)))
      return "Choose one query form: fields, where or terms";
    if (j >= count) {
      if (df_query_field_at(q, j)) return "Query fields or terms must be contiguous";
      continue;
    }
    if (patterns) {
      const char *error = df_query_pattern_error(&q->where[j]);
      if (error) return error;
    }
    Term t = df_query_term_at(q, j);
    if (t.projection > DF_PULL) return "Invalid query projection";
    if (!df_attribute_key(t.field))
      return "Invalid attribute or type";
    int subject = df_var_index(t.subject), value = df_var_index(t.value);
    if (subject < -1 || value < -1)
      return "Query variables must be in the range 0 to 63";
    if ((subject == -1 && df_value_type(t.subject) != df_reference) ||
        (value == -1 && df_value_type(t.value) != t.field->type))
      return "Query constant has the wrong type";
    if (!q->join_stores && !df_same_store_name(df_query_field_at(q, 0)->store, t.field->store))
      return "Joining separate stores requires .join_stores = true";
    for (unsigned k = 0; k < j; ++k) {
      const Attribute *other = df_query_field_at(q, k);
      if (compact && other == t.field) return "Duplicate query field";
      if (other != t.field && df_attribute_key(other) == df_attribute_key(t.field))
        return "Ambiguous attribute key in joined result";
    }
  }
  return NULL;
}

typedef struct df_query_callback {
  unsigned id;
  const Query *query;
  void (*run)(df_store *workspace, df_view *result);
} Callback;

typedef struct {
  unsigned id, query;
  const char *name, *file;
} SubscriptionInfo;
enum { DF_SUBSCRIPTION_LIMIT = 128 };
#endif
