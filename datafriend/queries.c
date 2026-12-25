#include "common.h"
#include "borrow.h"
#include "queries.h"

// The catalog is Datafriend's projection of query.size. Only demanded queries
// have a Rule. Each one owns stable callback storage, even as the catalog changes.
enum { MAX_TERMS = 32 };
typedef struct {
  unsigned attr;
  int subject, variable;
  bool project;
  df_slice literal;
} Term;
typedef df_saved_query Rule;
struct df_saved_query {
  df_queries *owner;
  unsigned id, count, term[MAX_TERMS], consumers, holds;
  const char *error;
  Rule *queuedNext, **queuedAt;
  df_watch *members, *watch;
  Term *plan;
  unsigned planSize;
};
static unsigned refValue(const ct_map *m, unsigned id) {
  ct_pair *entry = ct_map_get(m, id);
  return entry ? (unsigned)entry->value : 0;
}
static bool setRef(ct_map *m, unsigned id, unsigned value) {
  if (value)
    return ct_map_put(m, id, value);
  ct_map_erase(m, id);
  return true;
}
typedef struct Consumer Consumer;
struct Consumer {
  df_queries *owner;
  unsigned attr, descriptor;
  bool keep, reset;
  ct_map targets, changed;
  df_watch *refs;
};
struct df_queries {
  df_store *store;
  df_queries_changed changed;
  void *context;
  df_watch *catalog, *consumerTypes;
  ct_map consumers;
  size_t liveCount;
  uint64_t membershipRevision, bindingRevision;
  bool typesChanged, demandChanged, catalogReset;
  // Count dangling links too, so a restored definition recovers its consumers.
  ct_map demand, touched;
  ct_map rules;
  Rule *pending;
};

static unsigned linkAt(df_view *v, unsigned id, unsigned a) {
  unsigned ref = 0;
  df_value s;
  if (v && df_view_get(v, id, a, &s) == DF_OK)
    df_value_entity(s, &ref);
  return ref;
}
static int numberAt(df_view *v, unsigned id, unsigned a) {
  df_value s;
  int64_t n;
  return df_view_get(v, id, a, &s) == DF_OK && df_value_int(s, &n) == DF_OK && n >= 0 &&
                 n <= 2147483647
             ? (int)n
             : -1;
}
static unsigned codeAt(df_view *v, unsigned id) {
  df_value s;
  int64_t n;
  if (df_view_get(v, id, DF_SAVED_FIELD_CODE, &s) != DF_OK || df_value_int(s, &n) != DF_OK ||
      n <= 0 || n >= 3221225472LL || !df_view_text_z(v, id, DF_SAVED_FIELD_TITLE) ||
      !df_view_text_z(v, id, DF_SAVED_FIELD_TYPE))
    return 0;
  return (unsigned)n;
}
static bool boolAt(df_view *v, unsigned id, unsigned a, bool *out) {
  df_value s;
  return v && df_view_get(v, id, a, &s) == DF_OK && df_value_bool(s, out) == DF_OK;
}
static bool hasRule(df_queries *lib, unsigned id) {
  df_value raw;
  return id && df_view_get(lib->catalog->result, id, DF_SAVED_QUERY_SIZE, &raw) == DF_OK;
}
static Rule *ruleFor(df_queries *lib, unsigned id) {
  ct_pair *entry = ct_map_get(&lib->rules, id);
  return entry ? (Rule *)entry->value : NULL;
}
df_view *df_saved_query_result(const df_saved_query *q) {
  return q && q->watch ? q->watch->result : NULL;
}
const char *df_saved_query_error(const df_saved_query *q) { return q ? q->error : NULL; }
df_view *df_queries_view(df_queries *lib, unsigned id) {
  return lib ? df_saved_query_result(ruleFor(lib, id)) : NULL;
}
static void resultChanged(void *ctx, df_view *v) {
  (void)v;
  Rule *q = ctx;
  df_queries *lib = q->owner;
  if (lib->changed)
    lib->changed(lib->context, q->id);
}
static void releasePlan(df_store *store, Rule *q) {
  df_queries *lib = q->owner;
  if (q->watch) {
    df_watch_remove(store, &q->watch);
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
static void dequeueRule(Rule *q) {
  if (!q->queuedAt)
    return;
  *q->queuedAt = q->queuedNext;
  if (q->queuedNext)
    q->queuedNext->queuedAt = q->queuedAt;
  q->queuedAt = NULL;
  q->queuedNext = NULL;
}
static void dropDefinition(df_store *store, Rule *q) {
  dequeueRule(q);
  releasePlan(store, q);
  df_watch_remove(store, &q->members);
  free(q);
}
static void definitionChanged(void *ctx, df_view *v) {
  (void)v;
  Rule *q = ctx;
  df_queries *lib = q->owner;
  if (q->queuedAt)
    return;
  q->queuedNext = lib->pending;
  q->queuedAt = &lib->pending;
  if (lib->pending)
    lib->pending->queuedAt = &q->queuedNext;
  lib->pending = q;
}
static df_query_spec definitionSpec(unsigned id, df_match fields[10]) {
  // Only membership is required. Even malformed clauses remain visible.
  df_match terms[] = {{df_var(0), DF_SAVED_CLAUSE_QUERY, df_id(id), true},
                      {df_var(0), DF_SAVED_CLAUSE_INDEX, df_var(1), DF_PULL},
                      {df_var(0), DF_SAVED_SUBJECT_VAR, df_var(2), DF_PULL},
                      {df_var(0), DF_SAVED_CLAUSE_FIELD, df_var(3), DF_PULL},
                      {df_var(0), DF_SAVED_PROJECTED, df_var(4), DF_PULL},
                      {df_var(0), DF_SAVED_VALUE_VAR, df_var(5), DF_PULL},
                      {df_var(0), DF_SAVED_LITERAL, df_var(6), DF_PULL},
                      {df_var(3), DF_SAVED_FIELD_CODE, df_var(7), DF_PULL},
                      {df_var(3), DF_SAVED_FIELD_TYPE, df_var(8), DF_PULL},
                      {df_var(3), DF_SAVED_FIELD_TITLE, df_var(9), DF_PULL}};
  memcpy(fields, terms, sizeof terms);
  return (df_query_spec){fields, sizeof terms / sizeof *terms, false};
}
static Rule *requireRule(df_queries *lib, unsigned id) {
  df_store *store = lib->store;
  Rule *q = ruleFor(lib, id);
  if (q)
    return q;
  q = calloc(1, sizeof *q);
  if (!q)
    return NULL;
  q->owner = lib;
  q->id = id;
  df_match fields[10];
  q->members =
      df_watch_query(store, definitionSpec(id, fields), (df_closure){definitionChanged, q});
  if (!q->members || !ct_map_put(&lib->rules, id, (uintptr_t)q)) {
    dropDefinition(store, q);
    return NULL;
  }
  return q;
}
static unsigned declaredSize(df_view *v, unsigned id) {
  int n = numberAt(v, id, DF_SAVED_QUERY_SIZE);
  return n > 0 && n <= MAX_TERMS ? (unsigned)n : 0;
}
// The same decoder handles a live joined definition or a one-shot snapshot.
// Iterate the membership facts only. Pulled fields may share the same view.
static const char *readTerms(Rule *q, df_view *sizes, df_view *members, Term *out) {
  q->count = declaredSize(sizes, q->id);
  memset(q->term, 0, sizeof q->term);
  if (!q->count)
    return "Expected 1–32 clauses";
  bool any = false;
  const char *error = NULL;
  for (size_t j = 0; j < df_view_size(members); j++) {
    uint64_t k = 0;
    if (!df_view_at(members, j, &k) || (unsigned)k != DF_SAVED_CLAUSE_QUERY)
      continue;
    unsigned id = k >> 32;
    df_value raw, literal;
    bool var = df_view_get(members, id, DF_SAVED_VALUE_VAR, &raw) == DF_OK;
    bool fixed = df_view_get(members, id, DF_SAVED_LITERAL, &literal) == DF_OK;
    if (!var && !fixed) {
      error = "Incomplete clause or attribute";
      continue;
    }
    df_view *v = members;
    int pos = numberAt(v, id, DF_SAVED_CLAUSE_INDEX);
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
    unsigned field = linkAt(v, id, DF_SAVED_CLAUSE_FIELD);
    unsigned code = field ? codeAt(v, field) : 0;
    if (!code) {
      error = "Unknown attribute";
      continue;
    }
    Term *t = &out[pos];
    t->attr = (unsigned)code;
    t->subject = numberAt(v, id, DF_SAVED_SUBJECT_VAR);
    t->variable = var ? numberAt(v, id, DF_SAVED_VALUE_VAR) : -1;
    t->literal = fixed ? df_borrow_encoded(literal) : (df_slice){0};
    if (t->subject < 0 || t->subject >= 64 || (var && (t->variable < 0 || t->variable >= 64)))
      error = "Invalid variable";
    if (!boolAt(v, id, DF_SAVED_PROJECTED, &t->project)) {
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
static bool samePlan(Rule *q, Term *terms) {
  if (!q->watch || q->count != q->planSize)
    return false;
  for (unsigned i = 0; i < q->count; i++) {
    Term *a = &q->plan[i], *b = &terms[i];
    if (a->attr != b->attr || a->subject != b->subject || a->variable != b->variable ||
        a->project != b->project || a->literal.size != b->literal.size ||
        (a->literal.size && memcmp(a->literal.data, b->literal.data, a->literal.size)))
      return false;
  }
  return true;
}
static void buildMatches(df_match *m, Term *terms, unsigned count) {
  for (unsigned i = 0; i < count; i++) {
    Term *t = &terms[i];
    df_match_term rhs = t->variable < 0 ? df_const(df_encoded(t->literal.data, t->literal.size))
                                        : df_var(t->variable);
    m[i] = (df_match){df_var(t->subject), t->attr, rhs, t->project};
  }
}
// Executable plans own their encoded constant bytes. Compare exactly, including
// value tags, so unrelated edits never discard a working subscription.
static const char *compileRule(df_store *store, Rule *q, Term *terms) {
  size_t bytes = q->count * sizeof(Term);
  for (unsigned i = 0; i < q->count; i++) {
    if (terms[i].literal.size > (size_t)-1 - bytes)
      return "Constant too large";
    bytes += terms[i].literal.size;
  }
  Term *plan = malloc(bytes);
  if (!plan)
    return "Unable to allocate query plan";
  unsigned char *data = (unsigned char *)(plan + q->count);
  df_match m[MAX_TERMS];
  for (unsigned i = 0; i < q->count; i++) {
    Term *t = &plan[i];
    *t = terms[i];
    if (t->variable < 0) {
      memcpy(data, t->literal.data, t->literal.size);
      t->literal.data = data;
      data += t->literal.size;
    }
  }
  buildMatches(m, plan, q->count);
  q->watch =
      df_watch_query(store, (df_query_spec){m, q->count, false}, (df_closure){resultChanged, q});
  if (!q->watch) {
    free(plan);
    return "Unable to watch query";
  }
  q->plan = plan;
  q->planSize = q->count;
  q->owner->liveCount++;
  return NULL;
}
static void reconcile(df_store *store, Rule *q) {
  df_queries *lib = q->owner;
  Term terms[MAX_TERMS];
  q->error = readTerms(q, lib->catalog->result, q->members->result, terms);
  if (q->error) {
    releasePlan(store, q);
    return;
  }
  if (samePlan(q, terms))
    return;
  releasePlan(store, q);
  q->error = compileRule(store, q, terms);
}
// Coalesce owners until sync. The final target can differ from every
// intermediate notification in this propagation pass.
static void referenceNotice(void *ctx, df_view *v) {
  Consumer *c = ctx;
  c->owner->demandChanged = true;
  if (c->reset)
    return;
  df_changes changes;
  if (!df_view_changes(v, &changes) || changes.reset) {
    c->reset = true;
    return;
  }
  uint32_t id;
  while (df_changes_next_entity(&changes, &id)) {
    if (!ct_map_put(&c->changed, id, 1)) {
      c->reset = true;
      break;
    }
  }
}
static void catalogNotice(void *ctx, df_view *v) {
  df_queries *lib = ctx;
  df_changes changes;
  if (!lib->catalog || !df_view_changes(v, &changes) || changes.reset) {
    ++lib->membershipRevision;
    lib->catalogReset = lib->demandChanged = true;
    for (size_t i = 0; i < lib->rules.size; i++)
      definitionChanged((Rule *)lib->rules.items[i].value, v);
    return;
  }
  if (changes.membership)
    ++lib->membershipRevision;
  uint32_t id;
  while (df_changes_next_entity(&changes, &id)) {
    Rule *q = ruleFor(lib, id);
    if (q)
      definitionChanged(q, v);
    if (changes.membership && ct_map_get(&lib->demand, id)) {
      lib->demandChanged = true;
      if (!ct_map_put(&lib->touched, id, 1))
        lib->catalogReset = true;
    }
  }
}
static void flagChanged(void *ctx, df_view *v) {
  (void)v;
  *(bool *)ctx = true;
}
static Consumer *consumerFor(df_queries *lib, unsigned attr) {
  ct_pair *entry = ct_map_get(&lib->consumers, attr);
  return entry ? (Consumer *)entry->value : NULL;
}
// Accumulate demand before opening or closing watches. A handoff between
// two owners in one edit must keep the existing plan and result alive.
static bool changeDemand(df_queries *lib, unsigned id, int delta) {
  if (!id)
    return true;
  unsigned n = refValue(&lib->demand, id);
  if ((delta < 0 && !n) || (delta > 0 && n == (unsigned)-1))
    return false;
  if (!setRef(&lib->touched, id, 1))
    return false;
  return setRef(&lib->demand, id, delta > 0 ? n + 1 : n - 1);
}
static bool forgetTargets(Consumer *c) {
  df_queries *lib = c->owner;
  for (size_t i = 0; i < c->targets.size; i++) {
    unsigned target = c->targets.items[i].value;
    if (target && !changeDemand(lib, target, -1))
      return false;
  }
  ct_map_free(&c->targets);
  return true;
}
static void freeConsumer(df_store *store, Consumer *c) {
  df_watch_remove(store, &c->refs);
  ct_map_free(&c->targets);
  ct_map_free(&c->changed);
  free(c);
}
// A descriptor typed "query" declares a consumer attribute. Each fact of
// that attribute referencing an existing definition is one unit of demand.
static bool syncTypes(df_queries *lib) {
  df_store *store = lib->store;
  lib->typesChanged = false;
  lib->demandChanged = true;
  for (size_t i = 0; i < lib->consumers.size; i++)
    ((Consumer *)lib->consumers.items[i].value)->keep = false;
  df_view *v = lib->consumerTypes->result;
  for (size_t i = 0; i < df_view_size(v); i++) {
    uint64_t k = 0;
    if (!df_view_at(v, i, &k))
      continue;
    df_value s;
    int64_t code;
    if (df_view_get(v, k >> 32, DF_SAVED_FIELD_CODE, &s) != DF_OK ||
        df_value_int(s, &code) != DF_OK || code <= 0 || code >= 3221225472LL)
      continue;
    unsigned attr = (unsigned)code;
    Consumer *c = consumerFor(lib, attr);
    if (!c) {
      c = malloc(sizeof *c);
      if (!c)
        return false;
      *c = (Consumer){.owner = lib, .attr = attr, .reset = true};
      // A single-attribute watch makes a reference edit local to its owner.
      // Catalog membership is already watched independently.
      df_match ref = {df_var(0), attr, df_var(1), true};
      c->refs =
          df_watch_query(store, (df_query_spec){&ref, 1, false}, (df_closure){referenceNotice, c});
      if (!c->refs || !ct_map_put(&lib->consumers, attr, (uintptr_t)c)) {
        freeConsumer(store, c);
        return false;
      }
    }
    c->descriptor = k >> 32;
    c->keep = true;
  }
  for (size_t i = 0; i < lib->consumers.size;) {
    Consumer *c = (Consumer *)lib->consumers.items[i].value;
    if (c->keep) {
      i++;
      continue;
    }
    if (!forgetTargets(c))
      return false;
    ct_map_erase(&lib->consumers, c->attr);
    freeConsumer(store, c);
  }
  return true;
}
unsigned df_queries_binding(df_queries *lib, unsigned id, unsigned attr) {
  if (!lib)
    return 0;
  Consumer *c = consumerFor(lib, attr);
  unsigned target = c ? refValue(&c->targets, id) : 0;
  return hasRule(lib, target) ? target : 0;
}
static bool syncReference(Consumer *c, unsigned from) {
  df_queries *lib = c->owner;
  unsigned before = refValue(&c->targets, from);
  unsigned after = linkAt(c->refs->result, from, c->attr);
  if (before == after)
    return true;
  if (!changeDemand(lib, after, 1) || !changeDemand(lib, before, -1) ||
      !setRef(&c->targets, from, after))
    return false;
  return true;
}
static void retireRule(Rule *q) {
  if (q->consumers || q->holds)
    return;
  df_queries *lib = q->owner;
  ct_map_erase(&lib->rules, q->id);
  dropDefinition(lib->store, q);
}
static bool syncDemand(df_queries *lib) {
  for (size_t j = 0; j < lib->consumers.size; j++) {
    Consumer *c = (Consumer *)lib->consumers.items[j].value;
    if (c->reset) {
      if (!forgetTargets(c))
        return false;
      df_view *v = c->refs->result;
      for (size_t i = 0; i < df_view_size(v); i++) {
        uint64_t k = 0;
        if (!df_view_at(v, i, &k) || !syncReference(c, k >> 32))
          return false;
      }
      c->reset = false;
    } else {
      for (size_t i = 0; i < c->changed.size; i++) {
        ct_pair e = c->changed.items[i];
        if (!syncReference(c, e.key))
          return false;
      }
    }
    if (c->changed.size)
      ct_map_clear(&c->changed);
  }
  if (lib->catalogReset) {
    for (size_t i = 0; i < lib->rules.size; i++) {
      Rule *q = (Rule *)lib->rules.items[i].value;
      if (q->consumers && !setRef(&lib->touched, q->id, 1))
        return false;
    }
    for (size_t i = 0; i < lib->demand.size; i++) {
      ct_pair e = lib->demand.items[i];
      if (!ct_map_put(&lib->touched, e.key, 1))
        return false;
    }
    lib->catalogReset = false;
  }
  for (size_t i = 0; i < lib->touched.size; i++) {
    ct_pair e = lib->touched.items[i];
    unsigned count = refValue(&lib->demand, e.key);
    if (count && !hasRule(lib, e.key))
      count = 0;
    Rule *q = count ? requireRule(lib, e.key) : ruleFor(lib, e.key);
    if (!q && count)
      return false;
    if (q) {
      q->consumers = count;
      retireRule(q);
    }
  }
  ct_map_clear(&lib->touched);
  lib->demandChanged = false;
  lib->bindingRevision++;
  return true;
}
bool df_queries_sync(df_queries *lib) {
  if (!lib)
    return false;
  df_store *store = lib->store;
  if ((lib->typesChanged && !syncTypes(lib)) || (lib->demandChanged && !syncDemand(lib))) {
    // An allocation failure may have interrupted a count update. Rebuild
    // from current views on retry, including owners that disappeared.
    lib->typesChanged = lib->demandChanged = lib->catalogReset = true;
    ct_map_free(&lib->demand);
    ct_map_free(&lib->touched);
    for (size_t j = 0; j < lib->consumers.size; j++) {
      Consumer *c = (Consumer *)lib->consumers.items[j].value;
      ct_map_free(&c->targets);
      c->reset = true;
    }
    return false;
  }
  while (lib->pending) {
    Rule *q = lib->pending;
    dequeueRule(q);
    reconcile(store, q);
  }
  return true;
}

df_saved_query *df_queries_acquire(df_queries *lib, unsigned id) {
  if (!lib || !hasRule(lib, id))
    return NULL;
  Rule *q = requireRule(lib, id);
  if (!q || q->holds == (unsigned)-1)
    return NULL;
  q->holds++;
  if (q->queuedAt) {
    dequeueRule(q);
    reconcile(lib->store, q);
  }
  return q;
}
void df_saved_query_release(df_saved_query **handle) {
  if (!handle || !*handle)
    return;
  Rule *q = *handle;
  *handle = NULL;
  q->holds--;
  retireRule(q);
}

bool df_queries_close(df_queries **handle) {
  if (!handle || !*handle)
    return true;
  df_queries *lib = *handle;
  for (size_t i = 0; i < lib->rules.size; i++)
    if (((Rule *)lib->rules.items[i].value)->holds)
      return false;
  lib->changed = NULL;
  df_store *store = lib->store;
  for (size_t i = 0; i < lib->rules.size; i++)
    dropDefinition(store, (Rule *)lib->rules.items[i].value);
  ct_map_free(&lib->rules);
  for (size_t i = 0; i < lib->consumers.size; i++)
    freeConsumer(store, (Consumer *)lib->consumers.items[i].value);
  ct_map_free(&lib->consumers);
  ct_map_free(&lib->demand);
  ct_map_free(&lib->touched);
  df_watch_remove(store, &lib->catalog);
  df_watch_remove(store, &lib->consumerTypes);
  free(lib);
  *handle = NULL;
  return true;
}
df_queries *df_queries_open(df_store *store, df_queries_changed changed, void *context) {
  if (!store)
    return NULL;
  df_queries *lib = malloc(sizeof *lib);
  if (!lib)
    return NULL;
  *lib = (df_queries){.store = store, .changed = changed, .context = context};
  df_match size = {df_var(0), DF_SAVED_QUERY_SIZE, df_var(1), true};
  lib->catalog =
      df_watch_query(store, (df_query_spec){&size, 1, false}, (df_closure){catalogNotice, lib});
  df_match types[] = {{df_var(0), DF_SAVED_FIELD_TYPE, df_const(df_string_z("query")), false},
                      {df_var(0), DF_SAVED_FIELD_CODE, df_var(1), true}};
  lib->consumerTypes = df_watch_query(store, (df_query_spec){types, 2, false},
                                      (df_closure){flagChanged, &lib->typesChanged});
  lib->typesChanged = true;
  if (lib->catalog && lib->consumerTypes && df_queries_sync(lib))
    return lib;
  df_queries_close(&lib);
  return NULL;
}

void df_queries_catalog(df_queries *lib, df_query_catalog *out) {
  if (!out)
    return;
  *out = (df_query_catalog){0};
  if (!lib)
    return;
  out->definitions = lib->catalog->result;
  out->active = lib->rules.size;
  out->live = lib->liveCount;
  out->membership_revision = lib->membershipRevision;
  out->binding_revision = lib->bindingRevision;
}
unsigned df_queries_active_at(df_queries *lib, size_t index) {
  return lib && index < lib->rules.size ? (unsigned)lib->rules.items[index].key : 0;
}
bool df_queries_inspect(df_queries *lib, unsigned id, df_query_info *out) {
  if (!out)
    return false;
  *out = (df_query_info){0};
  Rule *q = lib ? ruleFor(lib, id) : NULL;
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
df_view *df_queries_references_at(df_queries *lib, size_t index, unsigned *attribute,
                                  unsigned *descriptor) {
  if (!lib || index >= lib->consumers.size)
    return NULL;
  Consumer *c = (Consumer *)lib->consumers.items[index].value;
  if (attribute)
    *attribute = c->attr;
  if (descriptor)
    *descriptor = c->descriptor;
  return c->refs->result;
}

df_status df_queries_once(df_queries *lib, unsigned id, df_view **out) {
  if (!out)
    return DF_ERROR;
  *out = NULL;
  if (!lib)
    return DF_ERROR;
  if (!hasRule(lib, id))
    return DF_ABSENT;
  df_match fields[10];
  df_view *members = df_query_once(lib->store, definitionSpec(id, fields));
  if (!members)
    return DF_ERROR;
  Rule q = {.id = id};
  Term terms[MAX_TERMS];
  df_status status = DF_ABSENT;
  if (!readTerms(&q, lib->catalog->result, members, terms)) {
    // The constants borrow encoded bytes from members through execution.
    df_match m[MAX_TERMS];
    buildMatches(m, terms, q.count);
    *out = df_query_once(lib->store, (df_query_spec){m, q.count, false});
    status = *out ? DF_OK : DF_ERROR;
  }
  df_view_release(members);
  return status;
}
