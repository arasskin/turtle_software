#include "datafriend_common.h"
#include "datafriend_borrow.h"
#include "datafriend_queries.h"

// The catalog is Datafriend's projection of query.size. Only demanded queries
// have a Rule. Each one owns stable callback storage, even as the catalog changes.
enum { MAX_TERMS = 32 };
typedef struct {
  unsigned attr;
  int subject, variable;
  bool project;
  DatafriendSlice literal;
} DatafriendInternalTerm;
typedef DatafriendSavedQuery DatafriendRule;
struct DatafriendSavedQuery {
  DatafriendQueries *owner;
  unsigned id, count, term[MAX_TERMS], consumers, holds;
  const char *error;
  DatafriendRule *queuedNext, **queuedAt;
  DatafriendWatch *members, *watch;
  DatafriendInternalTerm *plan;
  unsigned planSize;
};
static unsigned datafriend_ref_value(const ContainersMap *m, unsigned id) {
  ContainersPair *entry = containers_map_get(m, id);
  return entry ? (unsigned)entry->value : 0;
}
static bool datafriend_set_ref(ContainersMap *m, unsigned id, unsigned value) {
  if (value)
    return containers_map_put(m, id, value);
  containers_map_erase(m, id);
  return true;
}
typedef struct DatafriendConsumer DatafriendConsumer;
struct DatafriendConsumer {
  DatafriendQueries *owner;
  unsigned attr, descriptor;
  bool keep, reset;
  ContainersMap targets, changed;
  DatafriendWatch *refs;
};
struct DatafriendQueries {
  DatafriendDatabase *ns;
  DatafriendQueriesChanged changed;
  void *context;
  DatafriendWatch *catalog, *consumerTypes;
  ContainersMap consumers;
  size_t liveCount;
  uint64_t membershipRevision, bindingRevision;
  bool typesChanged, demandChanged, catalogReset;
  // Count dangling links too, so a restored definition recovers its consumers.
  ContainersMap demand, touched;
  ContainersMap rules;
  DatafriendRule *pending;
};

static unsigned datafriend_link_at(DatafriendView *v, unsigned id, unsigned a) {
  unsigned ref = 0;
  DatafriendValue s;
  if (v && datafriend_view_get(v, id, a, &s) == DF_OK)
    datafriend_value_entity(s, &ref);
  return ref;
}
static int datafriend_number_at(DatafriendView *v, unsigned id, unsigned a) {
  DatafriendValue s;
  int64_t n;
  return datafriend_view_get(v, id, a, &s) == DF_OK && datafriend_value_int(s, &n) == DF_OK && n >= 0 &&
                 n <= 2147483647
             ? (int)n
             : -1;
}
static unsigned datafriend_code_at(DatafriendView *v, unsigned id) {
  DatafriendValue s;
  int64_t n;
  if (datafriend_view_get(v, id, DF_SAVED_FIELD_CODE, &s) != DF_OK || datafriend_value_int(s, &n) != DF_OK ||
      n <= 0 || n >= 3221225472LL || !datafriend_view_text_z(v, id, DF_SAVED_FIELD_TITLE) ||
      !datafriend_view_text_z(v, id, DF_SAVED_FIELD_TYPE))
    return 0;
  return (unsigned)n;
}
static bool datafriend_bool_at(DatafriendView *v, unsigned id, unsigned a, bool *out) {
  DatafriendValue s;
  return v && datafriend_view_get(v, id, a, &s) == DF_OK && datafriend_value_bool(s, out) == DF_OK;
}
static bool datafriend_has_rule(DatafriendQueries *lib, unsigned id) {
  DatafriendValue raw;
  return id && datafriend_view_get(lib->catalog->result, id, DF_SAVED_QUERY_SIZE, &raw) == DF_OK;
}
static DatafriendRule *datafriend_rule_for(DatafriendQueries *lib, unsigned id) {
  ContainersPair *entry = containers_map_get(&lib->rules, id);
  return entry ? (DatafriendRule *)entry->value : NULL;
}
DatafriendView *datafriend_saved_query_result(const DatafriendSavedQuery *q) {
  return q && q->watch ? q->watch->result : NULL;
}
const char *datafriend_saved_query_error(const DatafriendSavedQuery *q) { return q ? q->error : NULL; }
DatafriendView *datafriend_queries_view(DatafriendQueries *lib, unsigned id) {
  return lib ? datafriend_saved_query_result(datafriend_rule_for(lib, id)) : NULL;
}
static void datafriend_result_changed(void *ctx, DatafriendView *v) {
  (void)v;
  DatafriendRule *q = ctx;
  DatafriendQueries *lib = q->owner;
  if (lib->changed)
    lib->changed(lib->context, q->id);
}
static void datafriend_release_plan(DatafriendDatabase *ns, DatafriendRule *q) {
  DatafriendQueries *lib = q->owner;
  if (q->watch) {
    datafriend_watch_remove(ns, &q->watch);
    lib->liveCount--;
    if (lib->changed)
      lib->changed(lib->context, q->id);
  }
  free(q->plan);
  q->plan = NULL;
  q->planSize = 0;
}
// A single edit can change several joined views. Enqueue a definition once.
// Its back link also lets a consumer disappear in the same edit without
// leaving a queued pointer to a retired subscription.
static void datafriend_dequeue_rule(DatafriendRule *q) {
  if (!q->queuedAt)
    return;
  *q->queuedAt = q->queuedNext;
  if (q->queuedNext)
    q->queuedNext->queuedAt = q->queuedAt;
  q->queuedAt = NULL;
  q->queuedNext = NULL;
}
static void datafriend_drop_definition(DatafriendDatabase *ns, DatafriendRule *q) {
  datafriend_dequeue_rule(q);
  datafriend_release_plan(ns, q);
  datafriend_watch_remove(ns, &q->members);
  free(q);
}
static void datafriend_definition_changed(void *ctx, DatafriendView *v) {
  (void)v;
  DatafriendRule *q = ctx;
  DatafriendQueries *lib = q->owner;
  if (q->queuedAt)
    return;
  q->queuedNext = lib->pending;
  q->queuedAt = &lib->pending;
  if (lib->pending)
    lib->pending->queuedAt = &q->queuedNext;
  lib->pending = q;
}
static DatafriendQuerySpec datafriend_definition_spec(unsigned id, DatafriendMatch fields[10]) {
  // Only membership is required. Even malformed clauses remain visible.
  DatafriendMatch terms[] = {{datafriend_var(0), DF_SAVED_CLAUSE_QUERY, datafriend_entity(id), true},
                      {datafriend_var(0), DF_SAVED_CLAUSE_INDEX, datafriend_var(1), DF_PULL},
                      {datafriend_var(0), DF_SAVED_SUBJECT_VAR, datafriend_var(2), DF_PULL},
                      {datafriend_var(0), DF_SAVED_CLAUSE_FIELD, datafriend_var(3), DF_PULL},
                      {datafriend_var(0), DF_SAVED_PROJECTED, datafriend_var(4), DF_PULL},
                      {datafriend_var(0), DF_SAVED_VALUE_VAR, datafriend_var(5), DF_PULL},
                      {datafriend_var(0), DF_SAVED_LITERAL, datafriend_var(6), DF_PULL},
                      {datafriend_var(3), DF_SAVED_FIELD_CODE, datafriend_var(7), DF_PULL},
                      {datafriend_var(3), DF_SAVED_FIELD_TYPE, datafriend_var(8), DF_PULL},
                      {datafriend_var(3), DF_SAVED_FIELD_TITLE, datafriend_var(9), DF_PULL}};
  memcpy(fields, terms, sizeof terms);
  return (DatafriendQuerySpec){fields, sizeof terms / sizeof *terms, false};
}
static DatafriendRule *datafriend_require_rule(DatafriendQueries *lib, unsigned id) {
  DatafriendDatabase *ns = lib->ns;
  DatafriendRule *q = datafriend_rule_for(lib, id);
  if (q)
    return q;
  q = DATAFRIEND_CALLOC(1, sizeof *q);
  if (!q)
    return NULL;
  q->owner = lib;
  q->id = id;
  DatafriendMatch fields[10];
  q->members =
      datafriend_watch_query(ns, datafriend_definition_spec(id, fields), (DatafriendClosure){datafriend_definition_changed, q});
  if (!q->members || !containers_map_put(&lib->rules, id, (uintptr_t)q)) {
    datafriend_drop_definition(ns, q);
    return NULL;
  }
  return q;
}
static unsigned datafriend_declared_size(DatafriendView *v, unsigned id) {
  int n = datafriend_number_at(v, id, DF_SAVED_QUERY_SIZE);
  return n > 0 && n <= MAX_TERMS ? (unsigned)n : 0;
}
// The same decoder handles a live joined definition or a one-shot snapshot.
// Iterate the membership facts only. Pulled fields may share the same view.
static const char *datafriend_read_terms(DatafriendRule *q, DatafriendView *sizes, DatafriendView *members, DatafriendInternalTerm *out) {
  q->count = datafriend_declared_size(sizes, q->id);
  memset(q->term, 0, sizeof q->term);
  if (!q->count)
    return "Expected 1–32 clauses";
  bool any = false;
  const char *error = NULL;
  for (size_t j = 0; j < datafriend_view_size(members); j++) {
    uint64_t k = 0;
    if (!datafriend_view_at(members, j, &k) || (unsigned)k != DF_SAVED_CLAUSE_QUERY)
      continue;
    unsigned id = k >> 32;
    DatafriendValue raw, literal;
    bool var = datafriend_view_get(members, id, DF_SAVED_VALUE_VAR, &raw) == DF_OK;
    bool fixed = datafriend_view_get(members, id, DF_SAVED_LITERAL, &literal) == DF_OK;
    if (!var && !fixed) {
      error = "Incomplete clause or attribute";
      continue;
    }
    DatafriendView *v = members;
    int pos = datafriend_number_at(v, id, DF_SAVED_CLAUSE_INDEX);
    if (pos < 0 || (unsigned)pos >= q->count) {
      error = "Invalid clause position";
      continue;
    }
    if (q->term[pos]) {
      error = "Duplicate clause position";
      continue;
    }
    q->term[pos] = id;
    if (fixed && var) {
      error = "Choose a variable or a constant";
      continue;
    }
    unsigned field = datafriend_link_at(v, id, DF_SAVED_CLAUSE_FIELD);
    unsigned code = field ? datafriend_code_at(v, field) : 0;
    if (!code) {
      error = "Unknown attribute";
      continue;
    }
    DatafriendInternalTerm *t = &out[pos];
    t->attr = (unsigned)code;
    t->subject = datafriend_number_at(v, id, DF_SAVED_SUBJECT_VAR);
    t->variable = var ? datafriend_number_at(v, id, DF_SAVED_VALUE_VAR) : -1;
    t->literal = fixed ? datafriend_borrow_encoded(literal) : (DatafriendSlice){0};
    if (t->subject < 0 || t->subject >= 64 || (var && (t->variable < 0 || t->variable >= 64)))
      error = "Invalid variable";
    if (!datafriend_bool_at(v, id, DF_SAVED_PROJECTED, &t->project)) {
      error = "Missing projection flag";
      continue;
    }
    any |= t->project;
  }
  if (error)
    return error;
  for (unsigned i = 0; i < q->count; i++)
    if (!q->term[i])
      return "Missing clause";
  return any ? NULL : "No projected facts";
}
static bool datafriend_same_plan(DatafriendRule *q, DatafriendInternalTerm *terms) {
  if (!q->watch || q->count != q->planSize)
    return false;
  for (unsigned i = 0; i < q->count; i++) {
    DatafriendInternalTerm *a = &q->plan[i], *b = &terms[i];
    if (a->attr != b->attr || a->subject != b->subject || a->variable != b->variable ||
        a->project != b->project || a->literal.size != b->literal.size ||
        (a->literal.size && memcmp(a->literal.data, b->literal.data, a->literal.size)))
      return false;
  }
  return true;
}
static void datafriend_build_matches(DatafriendMatch *m, DatafriendInternalTerm *terms, unsigned count) {
  for (unsigned i = 0; i < count; i++) {
    DatafriendInternalTerm *t = &terms[i];
    DatafriendValue rhs = t->variable < 0 ? datafriend_encoded(t->literal.data, t->literal.size)
                                        : datafriend_var(t->variable);
    m[i] = (DatafriendMatch){datafriend_var(t->subject), t->attr, rhs, t->project};
  }
}
// Executable plans own their encoded constant bytes. Compare exactly, including
// value tags, so unrelated edits never discard a working subscription.
static const char *datafriend_compile_rule(DatafriendDatabase *ns, DatafriendRule *q, DatafriendInternalTerm *terms) {
  size_t bytes = q->count * sizeof(DatafriendInternalTerm);
  for (unsigned i = 0; i < q->count; i++) {
    if (terms[i].literal.size > (size_t)-1 - bytes)
      return "Constant too large";
    bytes += terms[i].literal.size;
  }
  DatafriendInternalTerm *plan = DATAFRIEND_MALLOC(bytes);
  if (!plan)
    return "Unable to allocate query plan";
  unsigned char *data = (unsigned char *)(plan + q->count);
  DatafriendMatch m[MAX_TERMS];
  for (unsigned i = 0; i < q->count; i++) {
    DatafriendInternalTerm *t = &plan[i];
    *t = terms[i];
    if (t->variable < 0) {
      memcpy(data, t->literal.data, t->literal.size);
      t->literal.data = data;
      data += t->literal.size;
    }
  }
  datafriend_build_matches(m, plan, q->count);
  q->watch =
      datafriend_watch_query(ns, (DatafriendQuerySpec){m, q->count, false}, (DatafriendClosure){datafriend_result_changed, q});
  if (!q->watch) {
    free(plan);
    return "Unable to watch query";
  }
  q->plan = plan;
  q->planSize = q->count;
  q->owner->liveCount++;
  return NULL;
}
static void datafriend_reconcile(DatafriendDatabase *ns, DatafriendRule *q) {
  DatafriendQueries *lib = q->owner;
  DatafriendInternalTerm terms[MAX_TERMS];
  q->error = datafriend_read_terms(q, lib->catalog->result, q->members->result, terms);
  if (q->error) {
    datafriend_release_plan(ns, q);
    return;
  }
  if (datafriend_same_plan(q, terms))
    return;
  datafriend_release_plan(ns, q);
  q->error = datafriend_compile_rule(ns, q, terms);
}
// Coalesce owners until sync. The final target can differ from every
// intermediate notification in this propagation pass.
static void datafriend_reference_notice(void *ctx, DatafriendView *v) {
  DatafriendConsumer *c = ctx;
  c->owner->demandChanged = true;
  if (c->reset)
    return;
  DatafriendChanges changes;
  if (!datafriend_view_changes(v, &changes) || changes.reset) {
    c->reset = true;
    return;
  }
  uint32_t id;
  while (datafriend_changes_next_entity(&changes, &id)) {
    if (!containers_map_put(&c->changed, id, 1)) {
      c->reset = true;
      break;
    }
  }
}
static void datafriend_catalog_notice(void *ctx, DatafriendView *v) {
  DatafriendQueries *lib = ctx;
  DatafriendChanges changes;
  if (!lib->catalog || !datafriend_view_changes(v, &changes) || changes.reset) {
    ++lib->membershipRevision;
    lib->catalogReset = lib->demandChanged = true;
    for (size_t i = 0; i < lib->rules.size; i++)
      datafriend_definition_changed((DatafriendRule *)lib->rules.items[i].value, v);
    return;
  }
  if (changes.membership)
    ++lib->membershipRevision;
  uint32_t id;
  while (datafriend_changes_next_entity(&changes, &id)) {
    DatafriendRule *q = datafriend_rule_for(lib, id);
    if (q)
      datafriend_definition_changed(q, v);
    if (changes.membership && containers_map_get(&lib->demand, id)) {
      lib->demandChanged = true;
      if (!containers_map_put(&lib->touched, id, 1))
        lib->catalogReset = true;
    }
  }
}
static void datafriend_flag_changed(void *ctx, DatafriendView *v) {
  (void)v;
  *(bool *)ctx = true;
}
static DatafriendConsumer *datafriend_consumer_for(DatafriendQueries *lib, unsigned attr) {
  ContainersPair *entry = containers_map_get(&lib->consumers, attr);
  return entry ? (DatafriendConsumer *)entry->value : NULL;
}
// Accumulate demand before opening or closing watches. A handoff between
// two owners in one edit must keep the existing plan and result alive.
static bool datafriend_change_demand(DatafriendQueries *lib, unsigned id, int delta) {
  if (!id)
    return true;
  unsigned n = datafriend_ref_value(&lib->demand, id);
  if ((delta < 0 && !n) || (delta > 0 && n == (unsigned)-1))
    return false;
  if (!datafriend_set_ref(&lib->touched, id, 1))
    return false;
  return datafriend_set_ref(&lib->demand, id, delta > 0 ? n + 1 : n - 1);
}
static bool datafriend_forget_targets(DatafriendConsumer *c) {
  DatafriendQueries *lib = c->owner;
  for (size_t i = 0; i < c->targets.size; i++) {
    unsigned target = c->targets.items[i].value;
    if (target && !datafriend_change_demand(lib, target, -1))
      return false;
  }
  containers_map_free(&c->targets);
  return true;
}
static void datafriend_free_consumer(DatafriendDatabase *ns, DatafriendConsumer *c) {
  datafriend_watch_remove(ns, &c->refs);
  containers_map_free(&c->targets);
  containers_map_free(&c->changed);
  free(c);
}
// A descriptor typed "query" declares a consumer attribute. Each fact of
// that attribute referencing an existing definition is one unit of demand.
static bool datafriend_sync_types(DatafriendQueries *lib) {
  DatafriendDatabase *ns = lib->ns;
  lib->typesChanged = false;
  lib->demandChanged = true;
  for (size_t i = 0; i < lib->consumers.size; i++)
    ((DatafriendConsumer *)lib->consumers.items[i].value)->keep = false;
  DatafriendView *v = lib->consumerTypes->result;
  for (size_t i = 0; i < datafriend_view_size(v); i++) {
    uint64_t k = 0;
    if (!datafriend_view_at(v, i, &k))
      continue;
    DatafriendValue s;
    int64_t code;
    if (datafriend_view_get(v, k >> 32, DF_SAVED_FIELD_CODE, &s) != DF_OK ||
        datafriend_value_int(s, &code) != DF_OK || code <= 0 || code >= 3221225472LL)
      continue;
    unsigned attr = (unsigned)code;
    DatafriendConsumer *c = datafriend_consumer_for(lib, attr);
    if (!c) {
      c = DATAFRIEND_MALLOC(sizeof *c);
      if (!c)
        return false;
      *c = (DatafriendConsumer){.owner = lib, .attr = attr, .reset = true};
      // A single-attribute watch makes a reference edit local to its owner.
      // Catalog membership is already watched independently.
      DatafriendMatch ref = {datafriend_var(0), attr, datafriend_var(1), true};
      c->refs =
          datafriend_watch_query(ns, (DatafriendQuerySpec){&ref, 1, false}, (DatafriendClosure){datafriend_reference_notice, c});
      if (!c->refs || !containers_map_put(&lib->consumers, attr, (uintptr_t)c)) {
        datafriend_free_consumer(ns, c);
        return false;
      }
    }
    c->descriptor = k >> 32;
    c->keep = true;
  }
  for (size_t i = 0; i < lib->consumers.size;) {
    DatafriendConsumer *c = (DatafriendConsumer *)lib->consumers.items[i].value;
    if (c->keep) {
      i++;
      continue;
    }
    if (!datafriend_forget_targets(c))
      return false;
    containers_map_erase(&lib->consumers, c->attr);
    datafriend_free_consumer(ns, c);
  }
  return true;
}
unsigned datafriend_queries_binding(DatafriendQueries *lib, unsigned id, unsigned attr) {
  if (!lib)
    return 0;
  DatafriendConsumer *c = datafriend_consumer_for(lib, attr);
  unsigned target = c ? datafriend_ref_value(&c->targets, id) : 0;
  return datafriend_has_rule(lib, target) ? target : 0;
}
static bool datafriend_sync_reference(DatafriendConsumer *c, unsigned from) {
  DatafriendQueries *lib = c->owner;
  unsigned before = datafriend_ref_value(&c->targets, from);
  unsigned after = datafriend_link_at(c->refs->result, from, c->attr);
  if (before == after)
    return true;
  if (!datafriend_change_demand(lib, after, 1) || !datafriend_change_demand(lib, before, -1) ||
      !datafriend_set_ref(&c->targets, from, after))
    return false;
  return true;
}
static void datafriend_retire_rule(DatafriendRule *q) {
  if (q->consumers || q->holds)
    return;
  DatafriendQueries *lib = q->owner;
  containers_map_erase(&lib->rules, q->id);
  datafriend_drop_definition(lib->ns, q);
}
static bool datafriend_sync_demand(DatafriendQueries *lib) {
  for (size_t j = 0; j < lib->consumers.size; j++) {
    DatafriendConsumer *c = (DatafriendConsumer *)lib->consumers.items[j].value;
    if (c->reset) {
      if (!datafriend_forget_targets(c))
        return false;
      DatafriendView *v = c->refs->result;
      for (size_t i = 0; i < datafriend_view_size(v); i++) {
        uint64_t k = 0;
        if (!datafriend_view_at(v, i, &k) || !datafriend_sync_reference(c, k >> 32))
          return false;
      }
      c->reset = false;
    } else {
      for (size_t i = 0; i < c->changed.size; i++) {
        ContainersPair e = c->changed.items[i];
        if (!datafriend_sync_reference(c, e.key))
          return false;
      }
    }
    if (c->changed.size)
      containers_map_clear(&c->changed);
  }
  if (lib->catalogReset) {
    for (size_t i = 0; i < lib->rules.size; i++) {
      DatafriendRule *q = (DatafriendRule *)lib->rules.items[i].value;
      if (q->consumers && !datafriend_set_ref(&lib->touched, q->id, 1))
        return false;
    }
    for (size_t i = 0; i < lib->demand.size; i++) {
      ContainersPair e = lib->demand.items[i];
      if (!containers_map_put(&lib->touched, e.key, 1))
        return false;
    }
    lib->catalogReset = false;
  }
  for (size_t i = 0; i < lib->touched.size; i++) {
    ContainersPair e = lib->touched.items[i];
    unsigned count = datafriend_ref_value(&lib->demand, e.key);
    if (count && !datafriend_has_rule(lib, e.key))
      count = 0;
    DatafriendRule *q = count ? datafriend_require_rule(lib, e.key) : datafriend_rule_for(lib, e.key);
    if (!q && count)
      return false;
    if (q) {
      q->consumers = count;
      datafriend_retire_rule(q);
    }
  }
  containers_map_clear(&lib->touched);
  lib->demandChanged = false;
  lib->bindingRevision++;
  return true;
}
bool datafriend_queries_sync(DatafriendQueries *lib) {
  if (!lib)
    return false;
  DatafriendDatabase *ns = lib->ns;
  if ((lib->typesChanged && !datafriend_sync_types(lib)) || (lib->demandChanged && !datafriend_sync_demand(lib))) {
    // An allocation failure may have interrupted a count update. Rebuild
    // from current views on retry, including owners that disappeared.
    lib->typesChanged = lib->demandChanged = lib->catalogReset = true;
    containers_map_free(&lib->demand);
    containers_map_free(&lib->touched);
    for (size_t j = 0; j < lib->consumers.size; j++) {
      DatafriendConsumer *c = (DatafriendConsumer *)lib->consumers.items[j].value;
      containers_map_free(&c->targets);
      c->reset = true;
    }
    return false;
  }
  while (lib->pending) {
    DatafriendRule *q = lib->pending;
    datafriend_dequeue_rule(q);
    datafriend_reconcile(ns, q);
  }
  return true;
}

DatafriendSavedQuery *datafriend_queries_acquire(DatafriendQueries *lib, unsigned id) {
  if (!lib || !datafriend_has_rule(lib, id))
    return NULL;
  DatafriendRule *q = datafriend_require_rule(lib, id);
  if (!q || q->holds == (unsigned)-1)
    return NULL;
  q->holds++;
  if (q->queuedAt) {
    datafriend_dequeue_rule(q);
    datafriend_reconcile(lib->ns, q);
  }
  return q;
}
void datafriend_saved_query_release(DatafriendSavedQuery **handle) {
  if (!handle || !*handle)
    return;
  DatafriendRule *q = *handle;
  *handle = NULL;
  q->holds--;
  datafriend_retire_rule(q);
}

bool datafriend_queries_close(DatafriendQueries **handle) {
  if (!handle || !*handle)
    return true;
  DatafriendQueries *lib = *handle;
  for (size_t i = 0; i < lib->rules.size; i++)
    if (((DatafriendRule *)lib->rules.items[i].value)->holds)
      return false;
  lib->changed = NULL;
  DatafriendDatabase *ns = lib->ns;
  for (size_t i = 0; i < lib->rules.size; i++)
    datafriend_drop_definition(ns, (DatafriendRule *)lib->rules.items[i].value);
  containers_map_free(&lib->rules);
  for (size_t i = 0; i < lib->consumers.size; i++)
    datafriend_free_consumer(ns, (DatafriendConsumer *)lib->consumers.items[i].value);
  containers_map_free(&lib->consumers);
  containers_map_free(&lib->demand);
  containers_map_free(&lib->touched);
  datafriend_watch_remove(ns, &lib->catalog);
  datafriend_watch_remove(ns, &lib->consumerTypes);
  free(lib);
  *handle = NULL;
  return true;
}
DatafriendQueries *datafriend_queries_open(DatafriendDatabase *ns, DatafriendQueriesChanged changed, void *context) {
  if (!ns)
    return NULL;
  DatafriendQueries *lib = DATAFRIEND_MALLOC(sizeof *lib);
  if (!lib)
    return NULL;
  *lib = (DatafriendQueries){.ns = ns, .changed = changed, .context = context};
  DatafriendMatch size = {datafriend_var(0), DF_SAVED_QUERY_SIZE, datafriend_var(1), true};
  lib->catalog =
      datafriend_watch_query(ns, (DatafriendQuerySpec){&size, 1, false}, (DatafriendClosure){datafriend_catalog_notice, lib});
  DatafriendMatch types[] = {{datafriend_var(0), DF_SAVED_FIELD_TYPE, datafriend_string_z("query"), false},
                      {datafriend_var(0), DF_SAVED_FIELD_CODE, datafriend_var(1), true}};
  lib->consumerTypes = datafriend_watch_query(ns, (DatafriendQuerySpec){types, 2, false},
                                      (DatafriendClosure){datafriend_flag_changed, &lib->typesChanged});
  lib->typesChanged = true;
  if (lib->catalog && lib->consumerTypes && datafriend_queries_sync(lib))
    return lib;
  datafriend_queries_close(&lib);
  return NULL;
}

void datafriend_queries_catalog(DatafriendQueries *lib, DatafriendQueryCatalog *out) {
  if (!out)
    return;
  *out = (DatafriendQueryCatalog){0};
  if (!lib)
    return;
  out->definitions = lib->catalog->result;
  out->active = lib->rules.size;
  out->live = lib->liveCount;
  out->membership_revision = lib->membershipRevision;
  out->binding_revision = lib->bindingRevision;
}
unsigned datafriend_queries_active_at(DatafriendQueries *lib, size_t index) {
  return lib && index < lib->rules.size ? (unsigned)lib->rules.items[index].key : 0;
}
bool datafriend_queries_inspect(DatafriendQueries *lib, unsigned id, DatafriendQueryInfo *out) {
  if (!out)
    return false;
  *out = (DatafriendQueryInfo){0};
  DatafriendRule *q = lib ? datafriend_rule_for(lib, id) : NULL;
  if (!q)
    return false;
  out->error = q->error;
  out->clauses = q->term;
  out->count = q->count;
  out->consumers = q->consumers;
  for (unsigned i = 0; i < q->planSize; i++) {
    out->attributes[i] = q->plan[i].attr;
    if (q->plan[i].project)
      out->projected |= UINT32_C(1) << i;
  }
  return true;
}
DatafriendView *datafriend_queries_references_at(DatafriendQueries *lib, size_t index, unsigned *attribute,
                                  unsigned *descriptor) {
  if (!lib || index >= lib->consumers.size)
    return NULL;
  DatafriendConsumer *c = (DatafriendConsumer *)lib->consumers.items[index].value;
  if (attribute)
    *attribute = c->attr;
  if (descriptor)
    *descriptor = c->descriptor;
  return c->refs->result;
}

DatafriendStatus datafriend_queries_once(DatafriendQueries *lib, unsigned id, DatafriendView **out) {
  if (!out)
    return DF_ERROR;
  *out = NULL;
  if (!lib)
    return DF_ERROR;
  if (!datafriend_has_rule(lib, id))
    return DF_ABSENT;
  DatafriendMatch fields[10];
  DatafriendView *members = datafriend_query_once(lib->ns, datafriend_definition_spec(id, fields));
  if (!members)
    return DF_ERROR;
  DatafriendRule q = {.id = id};
  DatafriendInternalTerm terms[MAX_TERMS];
  DatafriendStatus status = DF_ABSENT;
  if (!datafriend_read_terms(&q, lib->catalog->result, members, terms)) {
    // The constants borrow encoded bytes from members through execution.
    DatafriendMatch m[MAX_TERMS];
    datafriend_build_matches(m, terms, q.count);
    *out = datafriend_query_once(lib->ns, (DatafriendQuerySpec){m, q.count, false});
    status = *out ? DF_OK : DF_ERROR;
  }
  datafriend_view_release(members);
  return status;
}
