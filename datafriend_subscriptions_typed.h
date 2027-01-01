#ifndef DATAFRIEND_SUBSCRIPTIONS_TYPED_H
#define DATAFRIEND_SUBSCRIPTIONS_TYPED_H
#include "datafriend_spaces.h"

typedef DatafriendAttribute DatafriendSubscriptionsAttribute;

/* Terms end at the first empty field. Variable numbers are shared across
 * terms. Reusing a variable across namespaces requires explicit opt-in. */
typedef struct {
  const DatafriendSubscriptionsAttribute *field;
  DatafriendValue subject, value;
  unsigned projection;
} DatafriendSubscriptionsTerm;
// In .where, 1..64 are variables shared within a query. Zero selects a
// literal, including false, numeric zero and entity zero.
typedef struct {
  struct { unsigned variable, entity; } subject;
  const DatafriendSubscriptionsAttribute *field;
  struct {
    unsigned variable, entity;
    int64_t integer;
    double real;
    bool boolean;
    const char *text;
    DatafriendSlice bytes;
  } value;
  bool filter, optional;
} DatafriendSubscriptionsQueryPattern;
typedef struct DatafriendSubscriptionsTypedQuery {
  unsigned id;
  DatafriendSubscriptionsTerm terms[32]; // Ordinary values are constants. Use datafriend_var to bind.
  bool join_databases;
  // Alternative to terms. All listed fields are required and projected
  // from the same entity (including entity zero), in declaration order.
  unsigned entity;
  const DatafriendSubscriptionsAttribute *fields[32];
  DatafriendSubscriptionsQueryPattern where[32];
} DatafriendSubscriptionsQuery;

static inline const DatafriendSubscriptionsAttribute *datafriend_subscriptions_query_field_at(const DatafriendSubscriptionsQuery *q, unsigned i) {
  if (q->fields[0]) return q->fields[i];
  return q->where[0].field ? q->where[i].field : q->terms[i].field;
}
static inline const char *datafriend_subscriptions_query_pattern_error(const DatafriendSubscriptionsQueryPattern *p) {
  if (p->filter && p->optional)
    return "A query pattern cannot be both a filter and optional";
  if (p->subject.variable > 64 || p->value.variable > 64)
    return "Query pattern variables must be in the range 1 to 64";
  if (p->subject.variable && p->subject.entity)
    return "Use a subject variable or a fixed entity";
  if (p->optional && !p->value.variable)
    return "An optional field requires an output variable";
  DatafriendAttributeType type = p->value.variable ? 0 : p->field->type;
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
static inline DatafriendValue datafriend_subscriptions_query_pattern_value(const DatafriendSubscriptionsQueryPattern *p) {
  if (p->value.variable) return datafriend_var((int)p->value.variable - 1);
  switch (p->field->type) {
  case df_reference: return datafriend_entity(p->value.entity);
  case df_integer_value: return datafriend_int(p->value.integer);
  case df_boolean: return datafriend_bool(p->value.boolean);
  case df_number: return datafriend_real(p->value.real);
  case df_text_value: return datafriend_string_z(p->value.text);
  case df_binary: return datafriend_bytes_value(p->value.bytes.data, p->value.bytes.size);
  }
  return (DatafriendValue){0};
}
static inline DatafriendSubscriptionsTerm datafriend_subscriptions_query_term_at(const DatafriendSubscriptionsQuery *q, unsigned i) {
  if (q->fields[0])
    return (DatafriendSubscriptionsTerm){q->fields[i], datafriend_entity(q->entity), datafriend_var((int)i + 1), true};
  if (!q->where[0].field) return q->terms[i];
  const DatafriendSubscriptionsQueryPattern *p = &q->where[i];
  DatafriendValue subject = p->subject.variable ?
    datafriend_var((int)p->subject.variable - 1) : datafriend_entity(p->subject.entity);
  return (DatafriendSubscriptionsTerm){p->field, subject, datafriend_subscriptions_query_pattern_value(p),
                p->optional ? DF_PULL : !p->filter};
}

static inline bool datafriend_subscriptions_same_database_name(const char *left, const char *right) {
  return left == right || (left && right && !strcmp(left, right));
}
static inline unsigned datafriend_subscriptions_query_term_count(const DatafriendSubscriptionsQuery *q) {
  unsigned n = 0;
  while (n < 32 && datafriend_subscriptions_query_field_at(q, n)) n++;
  return n;
}
// Shared by native registration and hosts that validate declarations at link time.
static inline const char *datafriend_subscriptions_typed_query_error(const DatafriendSubscriptionsQuery *q) {
  bool compact = q->fields[0] != NULL;
  bool patterns = q->where[0].field != NULL;
  if (!compact && q->entity) return "Query entity requires fields";
  unsigned count = datafriend_subscriptions_query_term_count(q);
  if (!count) return "Empty query";
  for (unsigned j = 0; j < 32; ++j) {
    unsigned forms = (q->fields[j] != NULL) + (q->terms[j].field != NULL) +
                     (q->where[j].field != NULL);
    if (forms > 1 || (forms && !datafriend_subscriptions_query_field_at(q, j)))
      return "Choose one query form: fields, where or terms";
    if (j >= count) {
      if (datafriend_subscriptions_query_field_at(q, j)) return "Query fields or terms must be contiguous";
      continue;
    }
    if (patterns) {
      const char *error = datafriend_subscriptions_query_pattern_error(&q->where[j]);
      if (error) return error;
    }
    DatafriendSubscriptionsTerm t = datafriend_subscriptions_query_term_at(q, j);
    if (t.projection > DF_PULL) return "Invalid query projection";
    if (!datafriend_attribute_key(t.field))
      return "Invalid attribute or type";
    int subject = datafriend_var_index(t.subject), value = datafriend_var_index(t.value);
    if (subject < -1 || value < -1)
      return "Query variables must be in the range 0 to 63";
    if ((subject == -1 && datafriend_value_type(t.subject) != df_reference) ||
        (value == -1 && datafriend_value_type(t.value) != t.field->type))
      return "Query constant has the wrong type";
    if (!q->join_databases && !datafriend_subscriptions_same_database_name(datafriend_subscriptions_query_field_at(q, 0)->database_name, t.field->database_name))
      return "Joining separate namespaces requires .join_databases = true";
    for (unsigned k = 0; k < j; ++k) {
      const DatafriendSubscriptionsAttribute *other = datafriend_subscriptions_query_field_at(q, k);
      if (compact && other == t.field) return "Duplicate query field";
      if (other != t.field && datafriend_attribute_key(other) == datafriend_attribute_key(t.field))
        return "Ambiguous attribute key in joined result";
    }
  }
  return NULL;
}

typedef struct DatafriendSubscriptionsQueryCallback {
  unsigned id;
  const DatafriendSubscriptionsQuery *query;
  void (*run)(DatafriendDatabase *workspace, DatafriendView *result);
} DatafriendSubscriptionsCallback;

typedef struct {
  unsigned id, query;
  const char *name, *file;
} DatafriendSubscriptionsInfo;
enum { DF_SUBSCRIPTION_LIMIT = 128 };
#endif
