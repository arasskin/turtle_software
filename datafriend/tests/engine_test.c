#include "test_support.h"
#include "lmdb.h"

static void notified(void *context, df_view *view) {
  (void)view;
  ++*(unsigned *)context;
}
static uint32_t attr(const char *s) { return df_attribute_id(s, strlen(s)); }
static uint32_t field(unsigned i) {
  char name[32];
  snprintf(name, sizeof(name), "field%u", i);
  return attr(name);
}
static bytes decimal(unsigned n) {
  char *s = fixture_data(16);
  snprintf(s, 16, "%u", n);
  return str(s);
}
static bytes filled(size_t n) { return lb_bytes_make(memset(fixture_data(n), 'x', n), n); }
static bytes entity_value(uint32_t id) {
  uint8_t *s = fixture_data(9);
  s[0] = 6;
  for (unsigned i = 0; i < 8; i++)
    s[8 - i] = (uint8_t)((uint64_t)id >> (i * 8));
  return lb_bytes_make(s, 9);
}
/* Independent seeded MT19937 fixture for the query, planner and churn cases. */
typedef struct {
  uint32_t state[624];
  size_t at;
} generator;
static generator seeded(uint32_t seed) {
  generator g = {{seed}, 624};
  for (unsigned i = 1; i < 624; i++) {
    uint32_t p = g.state[i - 1];
    g.state[i] = 1812433253u * (p ^ (p >> 30)) + i;
  }
  return g;
}
static uint32_t draw(generator *g) {
  if (g->at == 624) {
    for (unsigned i = 0; i < 624; i++) {
      uint32_t n = (g->state[i] & 0x80000000u) | (g->state[(i + 1) % 624] & 0x7fffffffu);
      g->state[i] = g->state[(i + 397) % 624] ^ (n >> 1) ^ ((n & 1) ? 0x9908b0dfu : 0);
    }
    g->at = 0;
  }
  uint32_t n = g->state[g->at++];
  n ^= n >> 11;
  n ^= (n << 7) & 0x9d2c5680u;
  n ^= (n << 15) & 0xefc60000u;
  return n ^ (n >> 18);
}
/* Flat model, deliberately independent of Datafriend's maps and join planner. */
typedef struct {
  fact items[160];
  size_t n;
} facts;
static size_t find(const facts *m, uint32_t id, uint32_t a) {
  for (size_t i = 0; i < m->n; i++)
    if (m->items[i].entity == id && m->items[i].attribute == a)
      return i;
  return m->n;
}
static void assign(facts *m, uint32_t id, uint32_t a, bytes b) {
  size_t i = find(m, id, a);
  require(i < COUNT(m->items), "model capacity");
  if (i == m->n)
    m->n++;
  m->items[i] = (fact){id, a, b};
}
static void erase(facts *m, uint32_t id, uint32_t attr_id) {
  for (size_t i = m->n; i--;) {
    fact f = m->items[i];
    if (f.entity == id && (!attr_id || f.attribute == attr_id))
      m->items[i] = m->items[--m->n];
  }
}
static bool contains(const facts *m, fact f) {
  size_t j = find(m, f.entity, f.attribute);
  return j < m->n && equal(m->items[j].value, f.value);
}
static bool same(facts a, facts b) {
  if (a.n != b.n)
    return false;
  for (size_t i = 0; i < a.n; i++)
    if (!contains(&b, a.items[i]))
      return false;
  return true;
}
static facts contents(df_view *v) {
  facts m = {0};
  for (size_t i = 0; i < df_view_size(v); i++) {
    uint64_t key, hash;
    size_t n;
    const uint8_t *data;
    void *box = df_view_at(v, i, &key);
    require(box, "view entry");
    df_box_value(box, &data, &n, &hash);
    uint8_t *copy = fixture_data(n);
    if (n)
      memcpy(copy, data, n);
    assign(&m, key >> 32, (uint32_t)key, lb_bytes_make(copy, n));
  }
  require(m.n == df_view_size(v), "view count");
  return m;
}
typedef struct {
  uint32_t keys[320];
  size_t n;
} keyset;
static bool includes(const keyset *s, uint32_t k) {
  for (size_t i = 0; i < s->n; i++)
    if (s->keys[i] == k)
      return true;
  return false;
}
static void add_key(keyset *s, uint32_t k) {
  if (!includes(s, k)) {
    require(s->n < COUNT(s->keys), "set capacity");
    s->keys[s->n++] = k;
  }
}
static bool same_keys(const keyset *a, const keyset *b) {
  if (a->n != b->n)
    return false;
  for (size_t i = 0; i < a->n; ++i)
    if (!includes(b, a->keys[i]))
      return false;
  return true;
}
static void verify_keys(lb_reader *r, const keyset *expected) {
  uint32_t n = lb_read_u32(r);
  keyset actual = {0};
  require(n == expected->n, "set size");
  while (n--)
    add_key(&actual, lb_read_u32(r));
  require(same_keys(&actual, expected), "changed IDs");
}
static void check_changes(df_view *v, const facts *before, const facts *after) {
  keyset members[2] = {0}, entities = {0}, attrs = {0};
  for (int side = 0; side < 2; side++) {
    const facts *a = side ? before : after, *b = side ? after : before;
    for (size_t i = 0; i < a->n; i++) {
      fact f = a->items[i];
      add_key(&members[side], f.entity);
      if (!contains(b, f)) {
        add_key(&entities, f.entity);
        add_key(&attrs, f.attribute);
      }
    }
  }
  df_buffer out = {0};
  df_changes changes;
  require(df_view_changes(v, &changes) && !changes.reset, "native summary");
  require(changes.membership != same_keys(members, members + 1), "native membership");
  keyset changed_ids = {0}, changed_attrs = {0};
  uint32_t key;
  while (df_changes_next_entity(&changes, &key)) {
    require(!includes(&changed_ids, key), "duplicate changed entity");
    add_key(&changed_ids, key);
  }
  while (df_changes_next_attribute(&changes, &key)) {
    require(!includes(&changed_attrs, key), "duplicate changed attribute");
    add_key(&changed_attrs, key);
  }
  require(same_keys(&changed_ids, &entities) && same_keys(&changed_attrs, &attrs), "native changes");
  require(!df_changes_next_entity(&changes, &key) && !df_changes_next_attribute(&changes, &key),
          "exhausted iterators");
  require(!df_result_changes(v, &out), "change summary");
  lb_reader r = {lb_bytes_make(out.data, out.size), false};
  require(lb_read_u8(&r) == 0, "normal edit requested reset");
  require((bool)lb_read_u8(&r) != same_keys(members, members + 1), "membership summary");
  verify_keys(&r, &entities);
  verify_keys(&r, &attrs);
  require(lb_reader_end(&r), "summary length");
  df_free(out.data);
}
typedef struct {
  df_match clauses[4];
  size_t n;
} query;
typedef struct {
  bytes values[64];
  fact matched[4];
} bindings;
static bool bind_term(bindings *b, df_match_term t, bytes val) {
  if (t.variable < 0)
    return equal(lb_bytes_make(t.value.data, t.value.size), val);
  bytes *slot = &b->values[t.variable];
  if (!slot->data)
    *slot = val;
  return equal(*slot, val);
}
static void walk(const facts *m, const query *q, bindings *bound, size_t depth, facts *out) {
  if (depth == q->n) {
    for (size_t i = 0; i < depth; i++)
      if (q->clauses[i].project) {
        fact f = bound->matched[i];
        assign(out, f.entity, f.attribute, f.value);
      }
    return;
  }
  df_match c = q->clauses[depth];
  for (size_t i = 0; i < m->n; i++) {
    fact f = m->items[i];
    if (f.attribute != c.attribute)
      continue;
    bindings next = *bound;
    uint8_t encoded[9] = {6};
    for (unsigned j = 0; j < 4; j++)
      encoded[8 - j] = (uint8_t)(f.entity >> (8 * j));
    if (bind_term(&next, c.entity, lb_bytes_make(encoded, 9)) &&
        bind_term(&next, c.value, f.value)) {
      next.matched[depth] = f;
      walk(m, q, &next, depth + 1, out);
    }
  }
}
static facts reference_query(const facts *m, const query *q) {
  facts result = {0};
  bindings vars = {0};
  walk(m, q, &vars, 0, &result);
  return result;
}
typedef struct {
  df_store *db;
  df_edit edit;
  facts model;
  query *queries;
  size_t n;
  df_watch *watches[12];
  unsigned calls[12], alias_calls;
  facts previous[12];
} scenario;
static void check_model(scenario *t) {
  for (size_t i = 0; i < t->n; i++) {
    query *q = &t->queries[i];
    facts expected = reference_query(&t->model, q), actual = contents(t->watches[i]->result);
    require(same(actual, expected), "incremental versus independent oracle");
    df_view *once = df_query_once(t->db, (df_query_spec){q->clauses, q->n, false});
    require(once && same(contents(once), expected), "incremental versus snapshot");
    df_view_release(once);
    bool changed = !same(actual, t->previous[i]);
    require(t->calls[i] == (unsigned)changed, "callback count");
    if (changed)
      check_changes(t->watches[i]->result, &t->previous[i], &actual);
    t->previous[i] = actual;
    t->calls[i] = 0;
    if (!i)
      require(t->alias_calls == (unsigned)changed, "alias callback");
  }
  t->alias_calls = 0;
}
static void set(scenario *t, uint32_t id, const char *a, bytes v) {
  require(df_edit_set(&t->edit, id, attr(a), raw(v)), "model set");
  assign(&t->model, id, attr(a), v);
}
static void commit(scenario *t) {
  require(df_edit_apply(t->db, &t->edit) == DF_OK, "model commit");
  check_model(t);
}
static void incremental_queries(void) {
  query queries[] = {
      {{{df_var(0), attr("kind"), df_const(raw(LIT("task"))), true},
        {df_var(0), attr("title"), df_var(1), true},
        {df_var(0), attr("done"), df_var(2), true}},
       3},
      {{{df_var(0), attr("done"), df_const(raw(LIT("false"))), false},
        {df_var(0), attr("title"), df_var(1), true}},
       2},
      {{{df_var(0), attr("a"), df_var(1), true}, {df_var(0), attr("b"), df_var(1), true}}, 2},
      {{{df_var(0), attr("owner"), df_var(0), false}, {df_var(0), attr("title"), df_var(1), true}},
       2},
      {{{df_const(raw(entity_value(0))), attr("title"), df_var(1), true},
        {df_const(raw(entity_value(0))), attr("done"), df_const(raw(LIT("false"))), false}},
       2},
      {{{df_const(raw(entity_value(UINT32_MAX))), attr("title"), df_var(1), true}}, 1},
      {{{df_var(0), attr("title"), df_var(1), true}, {df_var(0), attr("title"), df_var(1), true}},
       2},
      {{{df_var(0), attr("kind"), df_const(raw(LIT("task"))), true},
        {df_var(0), attr("done"), df_var(1), false}},
       2},
      {{{df_var(0), attr("owner"), df_var(1), false},
        {df_var(1), attr("name"), df_const(raw(LIT("Alex"))), false},
        {df_var(0), attr("title"), df_var(2), true}},
       3},
      {{{df_var(0), attr("title"), df_var(1), true},
        {df_var(2), attr("name"), df_const(raw(LIT("Alex"))), false}},
       2},
      {{{df_const(raw(entity_value(0))), attr("title"), df_var(1), true},
        {df_const(raw(entity_value(10))), attr("name"), df_const(raw(LIT("Alex"))), false}},
       2},
      {{{df_const(raw(entity_value(0))), attr("owner"), df_var(0), false},
        {df_var(0), attr("name"), df_var(1), true}},
       2},
  };
  scenario t = {.db = open_store(directory()), .queries = queries, .n = COUNT(queries)};
  require(t.n == COUNT(t.watches), "cases");
  for (size_t i = 0; i < t.n; i++) {
    t.watches[i] = df_watch_query(t.db, (df_query_spec){queries[i].clauses, queries[i].n, false},
                                  (df_closure){notified, &t.calls[i]});
    require(t.watches[i], "query watch");
    t.calls[i] = 0;
  }
  df_watch *alias = df_watch_query(t.db, (df_query_spec){queries[0].clauses, queries[0].n, false},
                                   (df_closure){notified, &t.alias_calls});
  require(alias && df_result_same(alias->result, t.watches[0]->result), "query alias");
  t.alias_calls = 0;
  for (unsigned i = 0; i < 2; i++) {
    set(&t, i, "title", i ? LIT("one") : LIT("zero"));
    set(&t, i, "done", LIT("false"));
    set(&t, i, "kind", LIT("task"));
  }
  set(&t, 0, "owner", entity_value(10));
  set(&t, 10, "name", LIT("Alex"));
  set(&t, 11, "name", LIT("Alex"));
  set(&t, UINT32_MAX, "title", LIT("last"));
  commit(&t);
  set(&t, 0, "done", LIT("true"));
  set(&t, 1, "done", LIT("true"));
  commit(&t);
  require(df_edit_unset(&t.edit, 1, DF_ATTR_TITLE), "unset");
  erase(&t.model, 1, DF_ATTR_TITLE);
  set(&t, 0, "done", LIT("false"));
  commit(&t);
  uint32_t deletes[] = {10, UINT32_MAX, 11, 0};
  for (size_t i = 0; i < COUNT(deletes); i++) {
    require(df_edit_delete(&t.edit, deletes[i]), "delete");
    erase(&t.model, deletes[i], 0);
  }
  commit(&t);
  set(&t, 0, "title", LIT("zero"));
  set(&t, 0, "owner", entity_value(0));
  set(&t, 0, "a", LIT("same"));
  set(&t, 0, "b", LIT("same"));
  set(&t, 0, "kind", LIT("task"));
  set(&t, 0, "done", LIT("false"));
  commit(&t);
  set(&t, 0, "b", LIT("different"));
  commit(&t);
  set(&t, 0, "unrelated", LIT("x"));
  commit(&t);
  require(df_edit_retract(&t.edit, 0, DF_ATTR_TITLE, raw(LIT("stale"))), "stale fixture");
  set(&t, 0, "title", LIT("zero"));
  commit(&t);
  generator gen = seeded(785);
  const char *attrs[] = {"title", "done", "kind", "a", "b", "owner", "name", "unrelated"};
  for (size_t step = 0; step < 120; step++) {
    if (step % 4 == 0) {
      record items[3] = {0};
      records imports = {items, 0};
      for (unsigned j = 0; j < 3; j++) {
        uint32_t id = draw(&gen) % 16;
        erase(&t.model, id, 0);
        size_t k = 0;
        while (k < imports.n && items[k].key != id)
          k++;
        if (k == imports.n)
          imports.n++;
        items[k] = (record){.key = id, .deleted = draw(&gen) % 3 == 0};
        if (items[k].deleted)
          continue;
        record row[5] = {0};
        row[0] = (record){DF_ATTR_TITLE, decimal(draw(&gen) % 4), false};
        row[1] = (record){DF_ATTR_DONE, draw(&gen) % 2 ? LIT("true") : LIT("false"), false};
        row[2] = (record){DF_ATTR_KIND, LIT("task"), false};
        row[3] = (record){DF_ATTR_OWNER, entity_value(draw(&gen) % 16), false};
        row[4] = (record){DF_ATTR_NAME, draw(&gen) % 2 ? LIT("Alex") : LIT("Other"), false};
        items[k].value = entity_record(id, (records){row, 5});
        for (size_t n = 0; n < 5; n++)
          assign(&t.model, id, row[n].key, row[n].value);
      }
      import_records(t.db, imports, 7, false);
      check_model(&t);
    } else {
      for (unsigned j = 0; j < 3; j++) {
        uint32_t id = draw(&gen) % 16;
        const char *a = attrs[draw(&gen) % COUNT(attrs)];
        bytes v = !strcmp(a, "owner")  ? entity_value(draw(&gen) % 16)
                  : !strcmp(a, "kind") ? LIT("task")
                  : !strcmp(a, "done") ? (draw(&gen) % 2 ? LIT("true") : LIT("false"))
                  : !strcmp(a, "name") ? (draw(&gen) % 2 ? LIT("Alex") : LIT("Other"))
                                       : decimal(draw(&gen) % 4);
        if (draw(&gen) % 3 == 0) {
          require(df_edit_retract(&t.edit, id, attr(a), raw(v)), "model retract");
          if (contains(&t.model, (fact){id, attr(a), v}))
            erase(&t.model, id, attr(a));
        } else
          set(&t, id, a, v);
      }
      commit(&t);
    }
  }
  df_edit_free(&t.edit);
  close_store(t.db);
}
static void planned_queries(void) {
  scenario t = {.db = open_store(directory())};
  for (uint32_t id = 0; id < 12; id++) {
    set(&t, id, "title", decimal(id));
    set(&t, id, "kind", id % 2 ? LIT("task") : LIT("person"));
    set(&t, id, "group", decimal(id % 3));
    set(&t, id, "mirror", decimal(id % 2));
    set(&t, id, "parent", entity_value((id + 1) % 12));
    set(&t, id, "other", entity_value((id + 2) % 12));
    set(&t, id, "self", entity_value(id));
  }
  commit(&t);
  query queries[] = {
      {{{df_var(2), attr("title"), df_var(3), true},
        {df_var(1), attr("parent"), df_var(2), true},
        {df_var(0), attr("parent"), df_var(1), true},
        {df_var(0), attr("title"), df_const(raw(LIT("0"))), true}},
       4},
      {{{df_var(0), attr("parent"), df_var(1), true},
        {df_var(1), attr("parent"), df_var(2), true},
        {df_var(0), attr("other"), df_var(2), true}},
       3},
      {{{df_var(0), attr("group"), df_var(2), false},
        {df_var(1), attr("mirror"), df_var(2), true},
        {df_var(0), attr("title"), df_var(3), true},
        {df_var(1), attr("kind"), df_const(raw(LIT("person"))), false}},
       4},
      {{{df_var(0), attr("self"), df_var(0), true},
        {df_var(0), attr("group"), df_var(1), true},
        {df_var(0), attr("mirror"), df_var(1), true}},
       3},
      {{{df_var(0), attr("group"), df_var(63), true},
        {df_var(0), attr("mirror"), df_var(63), true}},
       2},
      {{{df_var(0), attr("title"), df_var(1), true},
        {df_var(0), attr("missing"), df_var(2), false}},
       2},
  };
  generator gen = seeded(854);
  for (size_t i = 0; i < COUNT(queries); i++) {
    query q = queries[i];
    facts expected = reference_query(&t.model, &q);
    for (size_t trial = 0; trial < 20; trial++) {
      for (size_t j = q.n; j > 1; --j) {
        size_t k = draw(&gen) % j;
        df_match tmp = q.clauses[k];
        q.clauses[k] = q.clauses[j - 1];
        q.clauses[j - 1] = tmp;
      }
      df_view *v = df_query_once(t.db, (df_query_spec){q.clauses, q.n, false});
      require(v && same(contents(v), expected), "clause permutation/planner");
      df_view_release(v);
    }
  }
  df_match wide[32];
  for (uint32_t i = 0; i < 32; i++) {
    uint32_t a = field(i);
    require(df_edit_set(&t.edit, i, a, raw(LIT("v"))), "wide seed");
    wide[i] = (df_match){df_id(i), a, df_var(i), i == 31};
  }
  commit(&t);
  df_watch *w = df_watch_query(t.db, (df_query_spec){wide, 32, false}, (df_closure){0});
  require(w && df_view_size(w->result) == 1, "32 groups");
  require(df_edit_unset(&t.edit, 0, attr("field0")) && df_edit_apply(t.db, &t.edit) == DF_OK &&
              !df_view_size(w->result),
          "unprojected existence");
  df_edit_free(&t.edit);
  close_store(t.db);
}

static bytes value_for(records list, uint64_t key) {
  for (size_t i = 0; i < list.n; i++)
    if (list.items[i].key == key)
      return list.items[i].value;
  abort();
}
static bytes corrupt(bytes b) {
  require(b.size, "nonempty");
  uint8_t *copy = fixture_data(b.size);
  memcpy(copy, b.data, b.size);
  copy[b.size - 1] ^= 1;
  return lb_bytes_make(copy, b.size);
}
static void codec(MDB_env *env, char *value) {
  MDB_txn *tx;
  MDB_dbi meta;
  require(!mdb_txn_begin(env, NULL, 0, &tx) && !mdb_dbi_open(tx, "meta", 0, &meta), "codec txn");
  MDB_val k = {5, "codec"}, v = {strlen(value), value};
  require(!mdb_put(tx, meta, &k, &v, 0) && !mdb_txn_commit(tx), "codec change");
}
static void ordered(df_view *result, df_entities *ids, uint32_t order, uint32_t secondary,
                    const uint32_t *expected, size_t n) {
  require(df_view_entities(result, order, secondary, ids) == DF_OK && ids->count == n &&
              !memcmp(ids->data, expected, n * sizeof(*expected)),
          "entity ordering");
}
void semantics_and_sharing(void) {
  char *d = directory();
  df_store *db = open_store(d);
  df_edit edit = {0};
  df_options duplicate_options = {d, "default", DF_BUFFERED, 0};
  df_buffer error = {0};
  require(!df_store_open(&duplicate_options, &error), "multiple owners admitted");
  df_free(error.data);
  df_match title[] = {{df_var(0), DF_ATTR_TITLE, df_var(1), true}};
  df_match color[] = {{df_var(0), DF_ATTR_COLOR, df_var(1), true}};
  df_match incomplete[] = {{df_var(0), DF_ATTR_DONE, df_const(raw(LIT("false"))), true},
                           {df_var(0), DF_ATTR_TITLE, df_var(1), true}};
  df_match joined[] = {{df_var(0), DF_ATTR_OWNER, df_var(1), false},
                       {df_var(1), DF_ATTR_NAME, df_const(raw(LIT("Alex"))), false},
                       {df_var(0), DF_ATTR_TITLE, df_var(2), true}};
  unsigned first_calls = 0, alias_calls = 0;
  df_watch *all = df_watch_query(db, (df_query_spec){NULL, 0, true}, (df_closure){0});
  df_watch *titles =
      df_watch_query(db, (df_query_spec){title, 1, false}, (df_closure){notified, &first_calls});
  df_watch *alias =
      df_watch_query(db, (df_query_spec){title, 1, false}, (df_closure){notified, &alias_calls});
  df_watch *unrelated = df_watch_query(db, (df_query_spec){color, 1, false}, (df_closure){0});
  df_watch *open = df_watch_query(db, (df_query_spec){incomplete, 2, false}, (df_closure){0});
  df_watch *owned = df_watch_query(db, (df_query_spec){joined, 3, false}, (df_closure){0});
  require(all && titles && alias && unrelated && open && owned, "subscriptions");
  require(titles->id != alias->id && df_result_same(titles->result, alias->result),
          "shared query handles");
  df_view *retained = open->result;
  df_view_retain(retained);
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("first"))) &&
              df_edit_set(&edit, 1, DF_ATTR_DONE, raw(LIT("false"))) &&
              df_edit_set(&edit, 1, DF_ATTR_OWNER, df_entity(10)) &&
              df_edit_set(&edit, 10, DF_ATTR_NAME, raw(LIT("Alex"))),
          "seed");
  require(df_edit_apply(db, &edit) == DF_OK, "seed commit");
  require(df_view_size(open->result) == 2 && df_view_size(owned->result) == 1 &&
              df_recomputed(db) == 4,
          "join/projection/invalidation");
  void *box = df_view_box(titles->result, pair_key(1, DF_ATTR_TITLE));
  require(box == df_view_box(all->result, pair_key(1, DF_ATTR_TITLE)), "shared value boxes");
  require(df_edit_set(&edit, 1, DF_ATTR_DONE, raw(LIT("true"))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "predicate edit");
  require(!df_view_size(retained) && df_recomputed(db) == 2, "retained live predicate result");
  require(df_view_box(titles->result, pair_key(1, DF_ATTR_TITLE)) == box, "untouched box replaced");
  require(df_edit_retract(&edit, 1, DF_ATTR_TITLE, raw(LIT("stale"))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "stale retract");
  require(has_value(titles->result, 1, DF_ATTR_TITLE, LIT("first")), "compare before retract");
  require(df_edit_retract(&edit, 1, DF_ATTR_TITLE, raw(LIT("first"))) &&
              df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("new"))) &&
              df_edit_set(&edit, 2, DF_ATTR_TITLE, raw(LIT("second"))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "replace/add");
  uint64_t revision = df_revision(db);
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("new"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_revision(db) == revision,
          "no-op revision");
  require(first_calls == alias_calls, "alias callbacks diverged");
  df_match filtered[] = {{df_var(0), DF_ATTR_TITLE, df_const(raw(LIT("new"))), true}};
  df_watch *filter = df_watch_query(db, (df_query_spec){filtered, 1, false}, (df_closure){0});
  require(filter && df_view_size(filter->result) == 1, "constant identity");
  facts before = contents(all->result);
  revision = df_revision(db);
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("corrupt"))), "failure fixture");
  bytes big = filled(65535);
  df_edit_set(&edit, 99, DF_ATTR_BIG, raw(big));
  require(df_edit_apply(db, &edit) == DF_ERROR && same(contents(all->result), before) &&
              df_revision(db) == revision,
          "oversized batch rollback");
  // A late failure restores facts, query indexes, and retained views together.
  df_test_commit_failure(db);
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("broken"))) &&
              df_edit_set(&edit, 10, DF_ATTR_NAME, raw(LIT("Other"))),
          "late failure fixture");
  require(df_edit_apply(db, &edit) == DF_ERROR && same(contents(all->result), before) &&
              df_revision(db) == revision,
          "commit rollback");
  df_watch *recovered[] = {titles, unrelated, owned};
  for (size_t i = 0; i < COUNT(recovered); i++) {
    df_watch *w = recovered[i];
    df_buffer out = {0};
    df_changes changes;
    uint32_t key;
    require(df_view_changes(w->result, &changes) && changes.reset &&
                !df_changes_next_entity(&changes, &key) && !df_changes_next_attribute(&changes, &key),
            "native recovery reset");
    require(!df_result_changes(w->result, &out) && out.size && out.data[0] == 1, "recovery reset");
    df_free(out.data);
  }
  require(df_edit_set(&edit, 10, DF_ATTR_NAME, raw(LIT("Other"))) &&
              df_edit_apply(db, &edit) == DF_OK && !df_view_size(owned->result),
          "join index after recovery");
  df_watch_remove(db, &titles);
  df_watch_remove(db, &titles);
  for (uint32_t i = 0; i < 200; ++i) {
    require(df_edit_set(&edit, 1000 + i, DF_ATTR_TITLE, raw(decimal(i))) &&
                df_edit_apply(db, &edit) == DF_OK,
            "serialized edits");
    require(df_view_size(alias->result) == 3 + i, "edit returned before publication");
  }
  require(df_store_flush(db) == DF_OK, "flush");
  df_edit_free(&edit);
  close_store(db);
  require(!df_view_size(retained), "view lifetime after close");
  df_view_release(retained);
  db = open_store(d);
  df_view *once = df_query_once(db, (df_query_spec){title, 1, false});
  require(once && df_view_size(once) == 202, "reopen/index rebuild");
  df_view_release(once);
  close_store(db);
}

void routing(void) {
  char *d = directory();
  df_store *db = open_store(d);
  df_edit edit = {0};
  df_watch *rows[1000];
  unsigned changed = 0, alias_changed = 0;
  for (uint32_t id = 0; id < 1000; ++id) {
    df_match q[] = {{df_id(id), DF_ATTR_TITLE, df_var(0), true},
                    {df_id(id), DF_ATTR_DONE, df_const(raw(LIT("false"))), false}};
    df_watch *w =
        df_watch_query(db, (df_query_spec){q, 2, false}, (df_closure){notified, &changed});
    require(w, "fixed watch");
    rows[id] = w;
    require(df_edit_set(&edit, id, DF_ATTR_TITLE, raw(LIT("task"))) &&
                df_edit_set(&edit, id, DF_ATTR_DONE, raw(LIT("false"))),
            "fixed seed");
  }
  require(df_edit_apply(db, &edit) == DF_OK, "seed");
  df_match q[] = {{df_id(1), DF_ATTR_TITLE, df_var(0), true},
                  {df_id(1), DF_ATTR_DONE, df_const(raw(LIT("false"))), false}};
  df_watch *alias =
      df_watch_query(db, (df_query_spec){q, 2, false}, (df_closure){notified, &alias_changed});
  require(alias && df_result_same(alias->result, rows[1]->result), "fixed alias");
  changed = alias_changed = 0;
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("updated"))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "fixed edit");
  require(df_recomputed(db) == 1 && changed == 1 && alias_changed == 1, "fixed alias routing");
  df_test_commit_failure(db);
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("bad"))) &&
              df_edit_apply(db, &edit) == DF_ERROR,
          "fixed failure");
  require(has_value(alias->result, 1, DF_ATTR_TITLE, LIT("updated")), "fixed rollback");
  require(df_edit_set(&edit, 0, DF_ATTR_TITLE, raw(LIT("zero"))) &&
              df_edit_set(&edit, 2, DF_ATTR_DONE, raw(LIT("true"))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "zero/batch edit");
  require(df_recomputed(db) == 2 && !df_view_size(rows[2]->result) &&
              has_value(rows[0]->result, 0, DF_ATTR_TITLE, LIT("zero")),
          "fixed zero/batch routing");
  require(df_edit_delete(&edit, 1) && df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 1 &&
              !df_view_size(alias->result),
          "fixed deletion");
  df_watch_remove(db, &rows[1]);
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("back"))) &&
              df_edit_set(&edit, 1, DF_ATTR_DONE, raw(LIT("false"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 1,
          "fixed alias lifetime");
  df_watch_remove(db, &alias);
  for (size_t i = 0; i < COUNT(rows); i++)
    df_watch_remove(db, &rows[i]);
  df_match fixed_title[] = {{df_id(5), DF_ATTR_TITLE, df_var(0), true}},
           fixed_done[] = {{df_id(6), DF_ATTR_DONE, df_var(0), true}};
  df_watch *t = df_watch_query(db, (df_query_spec){fixed_title, 1, false}, (df_closure){0}),
           *f = df_watch_query(db, (df_query_spec){fixed_done, 1, false}, (df_closure){0});
  require(t && f, "pair watches");
  require(df_edit_set(&edit, 5, DF_ATTR_DONE, raw(LIT("true"))) &&
              df_edit_set(&edit, 6, DF_ATTR_TITLE, raw(LIT("other"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 0,
          "Cartesian product routing");
  df_watch_remove(db, &t);
  df_watch_remove(db, &f);
  df_match join[] = {{df_id(1), DF_ATTR_OWNER, df_var(0), false},
                     {df_var(0), DF_ATTR_NAME, df_var(1), true}};
  df_watch *j = df_watch_query(db, (df_query_spec){join, 2, false}, (df_closure){0});
  require(j, "join");
  require(df_edit_set(&edit, 1, DF_ATTR_OWNER, df_entity(2000)) &&
              df_edit_set(&edit, 2000, DF_ATTR_NAME, raw(LIT("Alex"))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "join seed");
  require(df_edit_set(&edit, 2000, DF_ATTR_NAME, raw(LIT("New"))) &&
              df_edit_apply(db, &edit) == DF_OK &&
              has_value(j->result, 2000, DF_ATTR_NAME, LIT("New")),
          "variable side of fixed join");
  require(df_edit_set(&edit, 2, DF_ATTR_OWNER, df_entity(2000)) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 0,
          "fixed join over-invalidation");
  require(df_edit_set(&edit, 2001, DF_ATTR_NAME, raw(LIT("other"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 0,
          "unrelated joined attribute");
  require(df_edit_set(&edit, 1, DF_ATTR_OWNER, df_entity(2002)) &&
              df_edit_apply(db, &edit) == DF_OK && !df_view_size(j->result),
          "retarget missing destination");
  require(df_edit_set(&edit, 2000, DF_ATTR_NAME, raw(LIT("old"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 0,
          "old destination still routed");
  require(df_edit_set(&edit, 2002, DF_ATTR_NAME, raw(LIT("arrived"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 1 &&
              has_value(j->result, 2002, DF_ATTR_NAME, LIT("arrived")),
          "missing read did not subscribe");
  df_test_commit_failure(db);
  require(df_edit_set(&edit, 1, DF_ATTR_OWNER, df_entity(2000)) &&
              df_edit_apply(db, &edit) == DF_ERROR &&
              has_value(j->result, 2002, DF_ATTR_NAME, LIT("arrived")),
          "rolled back join");
  require(df_edit_set(&edit, 2000, DF_ATTR_NAME, raw(LIT("ignored"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 0 &&
              df_edit_set(&edit, 2002, DF_ATTR_NAME, raw(LIT("kept"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 1 &&
              has_value(j->result, 2002, DF_ATTR_NAME, LIT("kept")),
          "rolled back routes");
  require(df_edit_set(&edit, 1, DF_ATTR_OWNER, df_entity(2000)) &&
              df_edit_apply(db, &edit) == DF_OK &&
              has_value(j->result, 2000, DF_ATTR_NAME, LIT("ignored")),
          "rebind to existing destination");
  require(df_edit_delete(&edit, 2000) && df_edit_apply(db, &edit) == DF_OK &&
              !df_view_size(j->result),
          "joined deletion");
  df_watch_remove(db, &j);
  /* A chain can be written backwards and two clauses can initially share
   * a route. Moving one endpoint must keep the other clause subscribed. */
  df_match chain[] = {{df_var(63), DF_ATTR_NAME, df_var(1), true},
                      {df_var(0), DF_ATTR_OWNER, df_var(63), false},
                      {df_id(1), DF_ATTR_OWNER, df_var(0), false},
                      {df_id(1), DF_ATTR_NAME, df_var(2), true}};
  j = df_watch_query(db, (df_query_spec){chain, COUNT(chain), false}, (df_closure){0});
  require(j && !df_view_size(j->result), "unresolved multi-hop join");
  require(df_edit_set(&edit, 2000, DF_ATTR_OWNER, df_entity(1)) &&
              df_edit_set(&edit, 1, DF_ATTR_NAME, raw(LIT("root"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_view_size(j->result) == 1,
          "aliased root and destination");
  require(df_edit_set(&edit, 2000, DF_ATTR_OWNER, df_entity(2002)) &&
              df_edit_apply(db, &edit) == DF_OK && df_view_size(j->result) == 2 &&
              df_edit_set(&edit, 1, DF_ATTR_NAME, raw(LIT("root changed"))) &&
              df_edit_apply(db, &edit) == DF_OK &&
              has_value(j->result, 1, DF_ATTR_NAME, LIT("root changed")),
          "root route lost on rebind");
  require(df_edit_set(&edit, 2000, DF_ATTR_OWNER, df_int(2002)) &&
              df_edit_apply(db, &edit) == DF_OK && !df_view_size(j->result) &&
              df_edit_set(&edit, 2002, DF_ATTR_NAME, raw(LIT("unused"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 0,
          "invalid reference must detach destination");
  df_watch_remove(db, &j);
  df_match endpoints[] = {{df_id(0), DF_ATTR_TITLE, df_var(0), true},
                          {df_id(UINT32_MAX), DF_ATTR_TITLE, df_var(1), true}};
  df_watch *ends = df_watch_query(db, (df_query_spec){endpoints, 2, false}, (df_closure){0});
  require(ends, "endpoints");
  require(df_edit_set(&edit, UINT32_MAX, DF_ATTR_TITLE, raw(LIT("last"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_view_size(ends->result) == 2,
          "multiple fixed endpoints");
  df_watch_remove(db, &ends);
  // Predicate index: transitions route both old/new groups, even when projected
  // fields and the predicate change in the same transaction.
  df_watch *groups[64];
  for (uint32_t owner = 0; owner < 64; ++owner) {
    df_match group[] = {{df_var(0), DF_ATTR_OWNER, df_const(df_entity(owner)), false},
                        {df_var(0), DF_ATTR_DONE, df_const(raw(LIT("false"))), false},
                        {df_var(0), DF_ATTR_X, df_var(1), true}};
    df_watch *w = df_watch_query(db, (df_query_spec){group, 3, false}, (df_closure){0});
    require(w, "predicate watch");
    groups[owner] = w;
  }
  require(df_edit_set(&edit, 0, DF_ATTR_OWNER, df_entity(0)) &&
              df_edit_set(&edit, 0, DF_ATTR_DONE, raw(LIT("false"))) &&
              df_edit_set(&edit, 0, DF_ATTR_X, raw(LIT("a"))) && df_edit_apply(db, &edit) == DF_OK,
          "predicate seed");
  require(df_recomputed(db) == 1 && df_view_size(groups[0]->result) == 1, "predicate seed routing");
  require(df_edit_set(&edit, 0, DF_ATTR_OWNER, df_entity(1)) &&
              df_edit_set(&edit, 0, DF_ATTR_X, raw(LIT("moved"))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "predicate move");
  require(df_recomputed(db) == 2 && !df_view_size(groups[0]->result) &&
              has_value(groups[1]->result, 0, DF_ATTR_X, LIT("moved")),
          "old/new predicate routing");
  df_test_commit_failure(db);
  require(df_edit_set(&edit, 0, DF_ATTR_OWNER, df_entity(0)) &&
              df_edit_apply(db, &edit) == DF_ERROR,
          "predicate failure");
  require(df_edit_set(&edit, 0, DF_ATTR_X, raw(LIT("recovered"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 1 &&
              has_value(groups[1]->result, 0, DF_ATTR_X, LIT("recovered")),
          "predicate rollback index");
  require(df_edit_unset(&edit, 0, DF_ATTR_OWNER) && df_edit_apply(db, &edit) == DF_OK &&
              !df_view_size(groups[1]->result),
          "predicate removal");
  require(df_edit_set(&edit, 0, DF_ATTR_OWNER, df_entity(0)) && df_edit_apply(db, &edit) == DF_OK &&
              has_value(groups[0]->result, 0, DF_ATTR_X, LIT("recovered")),
          "added predicate uses existing fields");
  df_watch_remove(db, &groups[0]);
  require(df_edit_set(&edit, 0, DF_ATTR_X, raw(LIT("unwatched"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 0,
          "predicate unsubscribe");
  for (uint32_t owner = 1; owner < 64; ++owner)
    df_watch_remove(db, &groups[owner]);

  for (uint32_t owner = 0; owner < 3; ++owner) {
    df_match join[] = {{df_var(0), DF_ATTR_OWNER, df_const(df_entity(owner)), false},
                       {df_var(0), DF_ATTR_ID, df_var(1), false},
                       {df_var(0), DF_ATTR_X, df_var(2), true},
                       {df_var(1), DF_ATTR_TITLE, df_var(3), false}};
    groups[owner] = df_watch_query(db, (df_query_spec){join, 4, false}, (df_closure){0});
    require(groups[owner], "predicate join");
  }
  require(df_edit_set(&edit, 0, DF_ATTR_ID, df_entity(9)) &&
              df_edit_set(&edit, 9, DF_ATTR_TITLE, raw(LIT("title"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_view_size(groups[0]->result) == 1,
          "join target without its own predicate");
  require(df_edit_set(&edit, 0, DF_ATTR_X, raw(LIT("changed"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 1 &&
              has_value(groups[0]->result, 0, DF_ATTR_X, LIT("changed")),
          "only the matching join sees a source change");
  require(df_edit_set(&edit, 0, DF_ATTR_OWNER, df_entity(1)) &&
              df_edit_set(&edit, 0, DF_ATTR_X, raw(LIT("other"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 2 &&
              !df_view_size(groups[0]->result) &&
              has_value(groups[1]->result, 0, DF_ATTR_X, LIT("other")),
          "move between joined predicates");
  require(df_edit_set(&edit, 9, DF_ATTR_TITLE, raw(LIT("renamed"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 0,
          "replacement preserves presence");
  require(df_edit_unset(&edit, 9, DF_ATTR_TITLE) && df_edit_apply(db, &edit) == DF_OK &&
              !df_view_size(groups[1]->result),
          "removed presence invalidates join");
  require(df_edit_set(&edit, 9, DF_ATTR_TITLE, raw(LIT("again"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_view_size(groups[1]->result) == 1,
          "restored presence repairs join");
  require(df_edit_set(&edit, 0, DF_ATTR_ID, df_entity(999999)) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 1 &&
              !df_view_size(groups[1]->result),
          "unprojected reference still binds the joined subject");
  for (uint32_t owner = 0; owner < 3; ++owner)
    df_watch_remove(db, &groups[owner]);

  /* One route can be shared by a projection and a presence check. */
  df_match both[] = {{df_var(0), DF_ATTR_TITLE, df_var(1), true},
                     {df_var(0), DF_ATTR_TITLE, df_var(2), false}};
  df_watch *shared = df_watch_query(db, (df_query_spec){both, 2, false}, (df_closure){0});
  require(shared && df_edit_set(&edit, 9, DF_ATTR_TITLE, raw(LIT("updated"))) &&
              df_edit_apply(db, &edit) == DF_OK &&
              has_value(shared->result, 9, DF_ATTR_TITLE, LIT("updated")),
          "presence check cannot mask a projection on the same route");
  df_watch_remove(db, &shared);
  df_edit_free(&edit);
  close_store(db);
}

static void pulls(void) {
  df_store *db = open_store(directory());
  df_edit e = {0};
  df_match fields[] = {{df_var(0), DF_ATTR_OWNER, df_id(42), true},
                       {df_var(1), DF_ATTR_TITLE, df_var(2), DF_PULL},
                       {df_var(0), DF_ATTR_ID, df_var(1), DF_PULL},
                       {df_var(0), DF_ATTR_X, df_var(3), DF_PULL},
                       {df_var(0), DF_ATTR_DONE, df_var(4), DF_PULL}};
  df_query_spec spec = {fields, COUNT(fields), false};
  unsigned calls = 0;
  df_watch *w = df_watch_query(db, spec, (df_closure){notified, &calls});
  require(w && calls == 1, "pull registration");
  df_view *v = w->result;
  require(df_edit_set(&e, 1, DF_ATTR_OWNER, df_entity(42)) &&
              df_edit_set(&e, 2, DF_ATTR_OWNER, df_entity(42)) &&
              df_edit_set(&e, 9, DF_ATTR_TITLE, raw(LIT("unrelated"))) &&
              df_edit_apply(db, &e) == DF_OK && df_view_size(v) == 2 && calls == 2,
          "incomplete members survive without pulling unrelated facts");
  require(df_edit_set(&e, 1, DF_ATTR_ID, df_entity(8)) &&
              df_edit_set(&e, 1, DF_ATTR_X, df_int(1)) &&
              df_edit_set(&e, 2, DF_ATTR_DONE, df_bool(false)) &&
              df_edit_apply(db, &e) == DF_OK && df_view_size(v) == 5,
          "independent fields and a dangling reference");
  require(df_edit_set(&e, 8, DF_ATTR_TITLE, raw(LIT("late"))) &&
              df_edit_apply(db, &e) == DF_OK && has_value(v, 8, DF_ATTR_TITLE, LIT("late")),
          "missing nested field arrives");
  require(df_edit_set(&e, 9, DF_ATTR_TITLE, raw(LIT("other"))) &&
              df_edit_apply(db, &e) == DF_OK && df_recomputed(db) == 0,
          "unreachable pull replacement");
  require(df_edit_set(&e, 8, DF_ATTR_TITLE, raw(LIT("revised"))) &&
              df_edit_apply(db, &e) == DF_OK && has_value(v, 8, DF_ATTR_TITLE, LIT("revised")),
          "reachable pull replacement");
  df_view *snapshot = df_query_once(db, spec);
  require(snapshot && df_view_size(snapshot) == 6, "pull snapshot");
  require(df_edit_set(&e, 1, DF_ATTR_ID, df_entity(9)) &&
              df_edit_set(&e, 1, DF_ATTR_DONE, df_bool(true)) &&
              df_edit_apply(db, &e) == DF_OK && df_view_size(v) == 7 &&
              has_value(v, 9, DF_ATTR_TITLE, LIT("other")) &&
              has_value(snapshot, 8, DF_ATTR_TITLE, LIT("revised")),
          "retarget preserves siblings and snapshot");
  df_view_release(snapshot);
  df_test_commit_failure(db);
  require(df_edit_unset(&e, 1, DF_ATTR_ID) && df_edit_apply(db, &e) == DF_ERROR &&
              has_value(v, 9, DF_ATTR_TITLE, LIT("other")),
          "pull rollback");
  require(df_edit_set(&e, 1, DF_ATTR_ID, df_int(9)) &&
              df_edit_apply(db, &e) == DF_OK && df_view_size(v) == 6,
          "non-reference prunes descendants only");
  require(df_edit_unset(&e, 1, DF_ATTR_OWNER) && df_edit_apply(db, &e) == DF_OK &&
              df_view_size(v) == 2, "remove parent");
  df_match path[] = {{df_id(2), DF_ATTR_OWNER, df_var(0), false},
                     {df_var(0), DF_ATTR_TITLE, df_var(1), DF_PULL}};
  df_watch *details = df_watch_query(db, (df_query_spec){path, 2, false}, (df_closure){0});
  require(details && !df_view_size(details->result), "all pulled fields initially absent");
  require(df_edit_set(&e, 42, DF_ATTR_TITLE, raw(LIT("owner"))) &&
              df_edit_apply(db, &e) == DF_OK &&
              has_value(details->result, 42, DF_ATTR_TITLE, LIT("owner")),
          "required value binds the pull subject");
  require(df_edit_set(&e, 2, DF_ATTR_OWNER, df_entity(9)) &&
              df_edit_apply(db, &e) == DF_OK && df_view_size(details->result) == 1 &&
              has_value(details->result, 9, DF_ATTR_TITLE, LIT("other")),
          "unprojected join retargets pulls");
  df_watch_remove(db, &details);
  require(df_edit_set(&e, 2, DF_ATTR_OWNER, df_entity(42)) && df_edit_apply(db, &e) == DF_OK,
          "restore member");
  df_watch_remove(db, &w);

  df_match local[] = {{df_var(0), DF_ATTR_OWNER, df_id(42), true},
                      {df_var(0), DF_ATTR_X, df_var(1), DF_PULL}};
  spec = (df_query_spec){local, 2, false};
  w = df_watch_query(db, spec, (df_closure){0});
  local[1].project = true;
  df_watch *required = df_watch_query(db, spec, (df_closure){0});
  require(w && required && df_view_size(w->result) == 1 && !df_view_size(required->result),
          "pull and required projections have distinct plans");
  require(df_edit_set(&e, 2, DF_ATTR_X, df_int(4)) && df_edit_apply(db, &e) == DF_OK &&
              df_view_size(w->result) == 2 && df_view_size(required->result) == 2 &&
              df_edit_unset(&e, 2, DF_ATTR_X) && df_edit_apply(db, &e) == DF_OK &&
              df_view_size(w->result) == 1 && !df_view_size(required->result),
          "local pull insertion and removal");
  df_watch_remove(db, &required);
  df_watch_remove(db, &w);
  local[1].project = DF_PULL;
  local[1].value = df_var(0);
  require(!df_query_once(db, spec), "pull cannot constrain a required binding");
  local[1].entity = df_var(2);
  local[1].value = df_var(1);
  require(!df_query_once(db, spec), "unbound pull subject");
  local[1].entity = df_var(1);
  require(!df_query_once(db, spec), "cyclic pull");
  df_edit_free(&e);
  close_store(db);
}

void work_and_churn(void) {
  char *d = directory();
  df_store *db = open_store(d);
  df_edit edit = {0};
  for (uint32_t id = 0; id < 1000; ++id) {
    require(df_edit_set(&edit, id, DF_ATTR_KIND, raw(LIT("task"))) &&
                df_edit_set(&edit, id, DF_ATTR_TITLE, raw(LIT("title"))) &&
                df_edit_set(&edit, id, DF_ATTR_DONE, raw(LIT("false"))) &&
                df_edit_set(&edit, id, DF_ATTR_ID, raw(decimal(id))) &&
                df_edit_set(&edit, id, DF_ATTR_ORDER, raw(decimal(id))) &&
                df_edit_set(&edit, id, DF_ATTR_OWNER, df_entity(10000 + id % 10)),
            "work seed");
  }
  for (uint32_t id = 10000; id < 10010; ++id)
    require(df_edit_set(&edit, id, DF_ATTR_REGION, raw(LIT("common"))), "region seed");
  require(df_edit_apply(db, &edit) == DF_OK, "work commit");
  df_match q[] = {{df_var(0), DF_ATTR_KIND, df_const(raw(LIT("task"))), true},
                  {df_var(0), DF_ATTR_TITLE, df_var(1), true},
                  {df_var(0), DF_ATTR_DONE, df_var(2), true},
                  {df_var(0), DF_ATTR_ID, df_var(3), true},
                  {df_var(0), DF_ATTR_ORDER, df_var(4), true}};
  unsigned calls = 0, aliases = 0;
  df_watch *first =
               df_watch_query(db, (df_query_spec){q, 5, false}, (df_closure){notified, &calls}),
           *alias =
               df_watch_query(db, (df_query_spec){q, 5, false}, (df_closure){notified, &aliases});
  require(first && alias, "work watches");
  void *unchanged = df_view_box(first->result, pair_key(999, DF_ATTR_TITLE));
  require(df_edit_set(&edit, 0, DF_ATTR_DONE, raw(LIT("true"))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "incremental edit");
  require(calls == 2 && aliases == 2 && df_recomputed(db) == 1 &&
              df_view_size(first->result) == 5000 &&
              df_view_box(first->result, pair_key(999, DF_ATTR_TITLE)) == unchanged,
          "incremental work/sharing");
  df_match selective[] = {{df_var(0), DF_ATTR_TITLE, df_var(2), true},
                          {df_var(0), DF_ATTR_OWNER, df_var(1), false},
                          {df_var(1), DF_ATTR_REGION, df_const(raw(LIT("rare"))), false}};
  df_watch *select = df_watch_query(db, (df_query_spec){selective, 3, false}, (df_closure){0});
  require(select, "selective watch");
  require(df_edit_set(&edit, 10000, DF_ATTR_REGION, raw(LIT("rare"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_view_size(select->result) == 100,
          "selective join");
  require(df_edit_set(&edit, 10000, DF_ATTR_REGION, raw(LIT("common"))) &&
              df_edit_apply(db, &edit) == DF_OK && !df_view_size(select->result),
          "empty planner anchor");
  df_edit_free(&edit);
  close_store(db);
  char *churn = directory();
  db = open_store(churn);
  df_watch *all = df_watch_query(db, (df_query_spec){NULL, 0, true}, (df_closure){0});
  require(all, "churn watch");
  facts expected = {0};
  generator gen = seeded(123);
  for (unsigned step = 0; step < 500; step++) {
    uint32_t id = draw(&gen) % 60;
    uint32_t a = draw(&gen) % 2 ? DF_ATTR_TITLE : DF_ATTR_DONE;
    if (draw(&gen) % 3 == 0) {
      size_t i = find(&expected, id, a);
      if (i != expected.n) {
        require(df_edit_retract(&edit, id, a, raw(expected.items[i].value)), "churn retract");
        erase(&expected, id, a);
      }
    } else {
      bytes value = decimal(draw(&gen) % 8);
      require(df_edit_set(&edit, id, a, raw(value)), "churn set");
      assign(&expected, id, a, value);
    }
    require(df_edit_apply(db, &edit) == DF_OK && same(contents(all->result), expected),
            "mutable churn/reference");
  }
  df_edit_free(&edit);
  close_store(db);
}

void storage_and_failures(void) {
  char *d = directory(), *other = directory();
  df_store *db = open_store(d), *replica = open_store(other);
  df_edit edit = {0};
  df_watch *all = df_watch_query(db, (df_query_spec){NULL, 0, true}, (df_closure){0}),
           *remote = df_watch_query(replica, (df_query_spec){NULL, 0, true}, (df_closure){0});
  require(all && remote, "storage watches");
  uint64_t title = pair_key(7, DF_ATTR_TITLE), done = pair_key(7, DF_ATTR_DONE);
  require(df_edit_set(&edit, 7, DF_ATTR_TITLE, raw(LIT("first"))) &&
              df_edit_set(&edit, 7, DF_ATTR_DONE, raw(LIT("false"))) &&
              df_edit_set(&edit, UINT32_MAX, DF_ATTR_TITLE, raw(LIT("last"))) &&
              df_edit_set(&edit, 0, DF_ATTR_BLOB, raw(LIT(""))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "storage seed");
  records exported = export_records(db);
  uint64_t blob = pair_key(0, DF_ATTR_BLOB);
  require(exported.n == 4 && equal(value_for(exported, title), fact_record(title, LIT("first"))) &&
              equal(value_for(exported, blob), fact_record(blob, LIT(""))),
          "fact encoding/empty");
  require(only(import_records(replica, exported, 13, false), remote->id) &&
              same_records(export_records(replica), exported),
          "fact import");
  records before = export_records(replica);
  record bad[] = {{title, fact_record(title, LIT("bad")), false},
                  {done, corrupt(value_for(exported, done)), false}};
  import_records(replica, (records){bad, 2}, 13, true);
  require(same_records(export_records(replica), before), "corrupt import atomicity");
  bad[1] = (record){pair_key(9, 0), fact_record(pair_key(9, 0), LIT("bad")), false};
  import_records(replica, (records){bad, 2}, 13, true);
  require(same_records(export_records(replica), before), "unknown attribute atomicity");
  import_records(replica, (records){&(record){.key = done, .deleted = true}, 1}, 13, false);
  require(absent(remote->result, 7, DF_ATTR_DONE) &&
              has_value(remote->result, 7, DF_ATTR_TITLE, LIT("first")),
          "fact deletion scope");
  records entities = export_op(db, 6);
  import_records(replica, entities, 7, false);
  require(same_records(export_records(replica), exported), "entity import/export");
  record invalid = {7, corrupt(value_for(entities, 7)), false};
  import_records(replica, (records){&invalid, 1}, 7, true);
  require(same_records(export_records(replica), exported), "corrupt entity");
  import_records(db, (records){&(record){.key = 7, .deleted = true}, 1}, 7, false);
  require(absent(all->result, 7, DF_ATTR_TITLE) && absent(all->result, 7, DF_ATTR_DONE),
          "entity prefix deletion");
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("first"))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "retract seed");
  require(df_edit_retract(&edit, 1, DF_ATTR_TITLE, raw(LIT("first"))) &&
              df_edit_retract(&edit, 1, DF_ATTR_TITLE, raw(LIT("first"))) &&
              df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("third"))) &&
              df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("final"))) &&
              df_edit_apply(db, &edit) == DF_OK &&
              has_value(all->result, 1, DF_ATTR_TITLE, LIT("final")),
          "retractions before additions/last wins");
  bytes wide = filled(4096);
  for (unsigned i = 0; i < 32; ++i)
    require(df_edit_set(&edit, 8, field(i), raw(wide)), "wide entity");
  require(df_edit_apply(db, &edit) == DF_OK &&
              df_edit_set(&edit, 8, attr("field0"), raw(LIT("small"))) &&
              df_edit_apply(db, &edit) == DF_OK && has_value(all->result, 8, attr("field1"), wide),
          "wide entity edit");
  exported = export_records(db);
  require(df_store_flush(db) == DF_OK, "storage flush");
  close_store(db);
  close_store(replica);
  df_edit_free(&edit);
  db = open_store(d);
  require(same_records(export_records(db), exported), "fact reopen");
  close_store(db);
  MDB_env *env;
  MDB_txn *tx;
  MDB_dbi facts_db;
  require(!mdb_env_create(&env) && !mdb_env_set_maxdbs(env, 2) && !mdb_env_open(env, d, 0, 0600),
          "physical env");
  require(!mdb_txn_begin(env, NULL, MDB_RDONLY, &tx) && !mdb_dbi_open(tx, "facts", 0, &facts_db),
          "physical txn");
  MDB_agg total;
  require(!mdb_agg_totals(tx, facts_db, &total) && total.mv_agg_entries == exported.n,
          "physical count");
  uint8_t expected[8] = {0};
  for (size_t j = 0; j < exported.n; j++) {
    uint64_t key = exported.items[j].key;
    bytes value = exported.items[j].value;
    uint8_t encoded[8];
    for (unsigned i = 0; i < 8; ++i)
      encoded[i] = (uint8_t)(key >> (56 - 8 * i));
    MDB_val k = {8, encoded}, v = {0};
    require(!mdb_get(tx, facts_db, &k, &v) && equal(lb_bytes_make(v.mv_data, v.mv_size), value),
            "physical record");
    for (unsigned i = 0; i < 8; ++i)
      expected[i] ^= value.data[i];
  }
  require(!memcmp(total.mv_agg_hashes, expected, 8), "physical XOR");
  mdb_txn_abort(tx);
  codec(env,
        "datafriend/"
        "3;xor64;ea32;fact-v1;6105b134821d2173f88730e7bb22129a95388014580dd34caf7ee8d7062ec667");
  mdb_env_close(env);
  db = open_store(d);
  require(same_records(export_records(db), exported), "additive schema upgrade");
  close_store(db);
  require(!mdb_env_create(&env) && !mdb_env_set_maxdbs(env, 2) && !mdb_env_open(env, d, 0, 0600),
          "codec env");
  codec(env,
        "datafriend/"
        "3;xor64;ea32;fact-v1;c38a3ce80a9e1f45bceb40cdb20f70059a0d871b6b95c41c7ebe84fbfcf1ac19");
  mdb_env_close(env);
  db = open_store(d);
  require(same_records(export_records(db), exported), "current iCare numeric codec upgrade");
  close_store(db);
  require(!mdb_env_create(&env) && !mdb_env_set_maxdbs(env, 2) && !mdb_env_open(env, d, 0, 0600),
          "codec reopen");
  codec(env, "datafriend/2;xor64;ea32;boxed;entity-v1");
  mdb_env_close(env);
  df_options options = {d, "default", DF_BUFFERED, 0};
  df_buffer error = {0};
  require(!df_store_open(&options, &error) &&
              equal(lb_bytes_make(error.data, error.size), LIT("incompatible Datafriend codec")),
          "incompatible format");
  df_free(error.data);
  char *full = directory();
  db = open_options(full, DF_BUFFERED, 1 << 20, "default", false);
  all = df_watch_query(db, (df_query_spec){NULL, 0, true}, (df_closure){0});
  require(all, "map watch");
  require(df_edit_set(&edit, 1, DF_ATTR_A, raw(LIT("original"))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "map seed");
  uint64_t revision = df_revision(db);
  bytes large = filled(32000);
  for (uint32_t i = 1; i < 80; ++i)
    require(df_edit_set(&edit, i, DF_ATTR_A, raw(large)), "map full fixture");
  require(df_edit_apply(db, &edit) == DF_ERROR && df_revision(db) == revision &&
              df_view_size(all->result) == 1 &&
              has_value(all->result, 1, DF_ATTR_A, LIT("original")),
          "map full rollback");
  require(df_edit_set(&edit, 1, DF_ATTR_A, raw(LIT("after"))) &&
              df_edit_apply(db, &edit) == DF_OK &&
              has_value(all->result, 1, DF_ATTR_A, LIT("after")),
          "writer after map full");
  df_edit_free(&edit);
  close_store(db);
}
void identity_and_persistence(void) {
  require(pair_key(UINT32_MAX, UINT32_MAX) == UINT64_MAX && pair_key(1, 2) != pair_key(2, 1),
          "packed keys");
  char *d = directory();
  df_store *db = open_options(d, DF_ASYNC, 1 << 24, "icare", false);
  df_edit edit = {0};
  require(df_edit_create(&edit, db) == 1 && df_edit_create(&edit, db) == 2 &&
              df_edit_apply(db, &edit) == DF_OK,
          "ID reservations");
  df_watch *all = df_watch_query(db, (df_query_spec){NULL, 0, true}, (df_closure){0});
  require(all, "identity watch");
  df_view *retained = all->result;
  df_view_retain(retained);
  require(df_edit_set(&edit, 3, DF_ATTR_TITLE, raw(LIT("value"))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "explicit ID");
  void *box = df_view_box(retained, pair_key(3, DF_ATTR_TITLE));
  require(box, "box");
  df_box_keep(box);
  require(df_edit_create(&edit, db) == 4 && df_edit_apply(db, &edit) == DF_OK,
          "explicit IDs advance counter");
  require(df_edit_delete(&edit, 3) && df_edit_apply(db, &edit) == DF_OK && !df_view_size(retained),
          "deletion");
  const uint8_t *bytes;
  size_t size;
  uint64_t hash;
  df_box_value(box, &bytes, &size, &hash);
  require(equal(lb_bytes_make(bytes, size), LIT("value")), "retained box after delete");
  require(df_store_flush(db) == DF_OK && df_test_flush_attempts(db) > 0, "async worker");
  df_test_flush_failure(db, 1);
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("two"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_store_flush(db) == DF_ERROR,
          "flush failure");
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("rejected"))) &&
              df_edit_apply(db, &edit) == DF_ERROR &&
              has_value(retained, 1, DF_ATTR_TITLE, LIT("two")),
          "flush error visible to writer");
  df_test_flush_failure(db, 0);
  require(df_store_flush(db) == DF_OK, "flush recovery");
  record title = {DF_ATTR_TITLE, LIT("imported"), false};
  record imported = {6, entity_record(6, (records){&title, 1}), false};
  import_records(db, (records){&imported, 1}, 7, false);
  close_store(db);
  require(has_value(retained, 6, DF_ATTR_TITLE, LIT("imported")), "view outlives store");
  df_box_value(box, &bytes, &size, &hash);
  require(equal(lb_bytes_make(bytes, size), LIT("value")), "box outlives store");
  df_box_drop(box);
  df_view_release(retained);
  df_options options = {d, "wrong", DF_BUFFERED, 1 << 24};
  df_buffer error = {0};
  require(!df_store_open(&options, &error), "wrong namespace accepted");
  df_free(error.data);
  db = open_options(d, DF_ASYNC, 1 << 24, "icare", false);
  require(df_edit_create(&edit, db) == 7 && df_edit_apply(db, &edit) == DF_OK,
          "allocator/import persisted");
  df_slice value = {0};
  require(df_store_get(db, 1, DF_ATTR_TITLE, &value) == DF_OK &&
              equal(lb_bytes_make(value.data, value.size), LIT("two")),
          "async edit persisted");
  require(df_edit_set(&edit, UINT32_MAX, DF_ATTR_TITLE, raw(LIT("last"))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "max ID");
  require(df_edit_create(&edit, db) == 0 && df_edit_apply(db, &edit) == DF_ERROR,
          "counter exhaustion");
  require(df_edit_delete(&edit, UINT32_MAX) && df_edit_apply(db, &edit) == DF_OK, "delete max");
  close_store(db);
  db = open_options(d, DF_ASYNC, 1 << 24, "icare", false);
  require(df_edit_create(&edit, db) == 0 && df_edit_apply(db, &edit) == DF_ERROR,
          "exhaustion persisted");
  df_edit_free(&edit);
  close_store(db);
}
void direct_reads(void) {
  char *d = directory();
  df_store *db = open_store(d);
  df_edit edit = {0};
  df_watch *all = df_watch_query(db, (df_query_spec){NULL, 0, true}, (df_closure){0});
  require(all, "read watch");
  df_view *result = all->result;
  for (uint32_t id = 1; id <= 3; id++)
    require(df_edit_set(&edit, id, DF_ATTR_ORDER, df_int(id == 2 ? -9 : 7)), "order seed");
  require(df_edit_set(&edit, 1, DF_ATTR_PART, df_int(1)) &&
              df_edit_set(&edit, 2, DF_ATTR_PART, df_int(0)) &&
              df_edit_set(&edit, 3, DF_ATTR_PART, df_int(0)) &&
              df_edit_set(&edit, 1, DF_ATTR_BLOB, df_encoded("a\0b", 3)) &&
              df_edit_apply(db, &edit) == DF_OK,
          "read seed");
  df_buffer out = {0};
  require(!df_result_attributes(result, 1, &out), "attributes");
  lb_reader r = {lb_bytes_make(out.data, out.size), false};
  keyset names = {{DF_ATTR_BLOB, DF_ATTR_ORDER, DF_ATTR_PART}, 3};
  verify_keys(&r, &names);
  require(lb_reader_end(&r), "attribute enumeration");
  df_free(out.data);
  require(!df_result_attributes(result, 99, &out) && out.size == 4 &&
              !memcmp(out.data, "\0\0\0\0", 4),
          "absent attributes");
  df_free(out.data);
  df_entities ids = {0};
  ordered(result, &ids, DF_ATTR_ORDER, DF_ATTR_PART, (uint32_t[]){2, 3, 1}, 3);
  df_slice borrowed = {0};
  require(df_view_get(result, 1, DF_ATTR_BLOB, &borrowed) == DF_OK && borrowed.size == 3,
          "borrowed value");
  require(!df_result_value(result, 1, DF_ATTR_BLOB, &out) && out.data == borrowed.data,
          "borrowed bytes copied");
  uint8_t kept[3];
  memcpy(kept, out.data, 3);
  require(df_result_find(result, DF_ATTR_BLOB, out.data, out.size) == 1 &&
              df_result_count_value(result, DF_ATTR_BLOB, out.data, out.size) == 1,
          "find/count");
  require(df_result_value(result, 99, DF_ATTR_BLOB, &out) == 1 && !out.data, "absent value");
  require(df_edit_set(&edit, 0, DF_ATTR_KIND, raw(LIT("other"))) &&
              df_edit_set(&edit, 4, DF_ATTR_ORDER, df_int(INT64_MAX)) &&
              df_edit_set(&edit, 5, DF_ATTR_ORDER, df_int(INT64_MIN)) &&
              df_edit_set(&edit, 6, DF_ATTR_ORDER, df_int(7)) &&
              df_edit_set(&edit, 7, DF_ATTR_KIND, raw(LIT("other"))) &&
              df_edit_apply(db, &edit) == DF_OK,
          "extreme sort fixture");
  ordered(result, &ids, DF_ATTR_ORDER, 0, (uint32_t[]){5, 2, 1, 3, 6, 4, 0, 7}, 8);
  ordered(result, &ids, DF_ATTR_ORDER, DF_ATTR_PART, (uint32_t[]){5, 2, 3, 1, 6, 4, 0, 7}, 8);
  ordered(result, &ids, 0, 0, (uint32_t[]){0, 1, 2, 3, 4, 5, 6, 7}, 8);
  require(df_edit_retract(&edit, 1, DF_ATTR_ORDER, df_int(7)) && df_edit_apply(db, &edit) == DF_OK,
          "remove order");
  ordered(result, &ids, DF_ATTR_ORDER, 0, (uint32_t[]){5, 2, 3, 6, 4, 0, 1, 7}, 8);
  require(df_edit_set(&edit, 1, DF_ATTR_BLOB, raw(LIT("replacement"))) &&
              df_edit_set(&edit, 2, DF_ATTR_ORDER, raw(LIT("invalid"))) &&
              df_edit_apply(db, &edit) == DF_OK && !memcmp(kept, "a\0b", 3),
          "owned copy lifetime");
  require(df_view_entities(result, DF_ATTR_ORDER, 0, &ids) == DF_ERROR, "invalid sort accepted");
  void *poisoned = df_view_empty(NULL, 0);
  require(poisoned, "empty view");
  df_test_poison_view(poisoned);
  require(df_result_value(poisoned, 1, DF_ATTR_BLOB, &out) == -1, "poisoned value");
  require(df_result_entities(poisoned, 0, 0, &out) == 1, "poisoned enumeration");
  df_free(out.data);
  require(df_result_attributes(poisoned, 1, &out) == 1, "poisoned attributes");
  df_free(out.data);
  df_result_release(poisoned);
  df_entities_free(&ids);
  df_edit_free(&edit);
  close_store(db);
}
void repeated_projection(void) {
  char *d = directory();
  df_store *db = open_store(d);
  df_edit edit = {0};
  // The wire API permits repeated projection indices. Multiple join witnesses
  // and repeated projections must still produce a set of facts.
  lb_buffer w = request(1);
  lb_u8(&w, 0);
  lb_u32(&w, 2);
  lb_u8(&w, 1);
  lb_u8(&w, 0);
  lb_u32(&w, attr("title"));
  lb_u8(&w, 1);
  lb_u8(&w, 1);
  lb_u8(&w, 1);
  lb_u8(&w, 2);
  lb_u32(&w, attr("group"));
  lb_u8(&w, 0);
  lb_blob(&w, LIT("g"));
  lb_u32(&w, 2);
  lb_u32(&w, 0);
  lb_u32(&w, 0);
  bytes payload = call(db, &w);
  lb_reader r = {payload, false};
  uint64_t id = lb_read_u64(&r);
  df_buffer error = {0};
  df_view *view = df_result(db, id, &error);
  require(view, "repeated projection view");
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("old"))) &&
              df_edit_set(&edit, 2, DF_ATTR_GROUP, raw(LIT("g"))) &&
              df_edit_set(&edit, 3, DF_ATTR_GROUP, raw(LIT("g"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_view_size(view) == 1,
          "duplicate facts from witnesses");
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("new"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_view_size(view) == 1 &&
              has_value(view, 1, DF_ATTR_TITLE, LIT("new")),
          "duplicate replacement");
  require(df_edit_unset(&edit, 2, DF_ATTR_GROUP) && df_edit_apply(db, &edit) == DF_OK &&
              df_view_size(view) == 1,
          "fewer witnesses");
  require(df_edit_unset(&edit, 3, DF_ATTR_GROUP) && df_edit_apply(db, &edit) == DF_OK &&
              !df_view_size(view),
          "last witness");
  require(df_edit_set(&edit, 2, DF_ATTR_GROUP, raw(LIT("g"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_view_size(view) == 1,
          "witness reinsertion");
  w = request(4);
  lb_u64(&w, id);
  call(db, &w);
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("unsubscribed"))) &&
              df_edit_apply(db, &edit) == DF_OK && df_recomputed(db) == 0 &&
              has_value(view, 1, DF_ATTR_TITLE, LIT("new")),
          "last unsubscribe retains view and removes dependencies");
  // A projection change must form a different group, while aliases share one.
  df_match clauses[] = {{df_var(0), DF_ATTR_TITLE, df_var(1), true},
                        {df_var(0), DF_ATTR_DONE, df_var(2), false}};
  df_watch *title = df_watch_query(db, (df_query_spec){clauses, 2, false}, (df_closure){0});
  df_watch *alias = df_watch_query(db, (df_query_spec){clauses, 2, false}, (df_closure){0});
  clauses[0].project = false;
  clauses[1].project = true;
  df_watch *done = df_watch_query(db, (df_query_spec){clauses, 2, false}, (df_closure){0});
  require(title && alias && done && df_result_same(title->result, alias->result) &&
              !df_result_same(title->result, done->result),
          "projection group identity");
  require(df_edit_set(&edit, 1, DF_ATTR_DONE, raw(LIT("false"))) &&
              df_edit_apply(db, &edit) == DF_OK &&
              has_value(done->result, 1, DF_ATTR_DONE, LIT("false")) &&
              absent(done->result, 1, DF_ATTR_TITLE),
          "distinct projection");
  df_view *kept = title->result;
  df_view_retain(kept);
  df_watch_remove(db, &title);
  df_watch_remove(db, &alias);
  require(df_edit_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("later"))) &&
              df_edit_apply(db, &edit) == DF_OK &&
              has_value(kept, 1, DF_ATTR_TITLE, LIT("unsubscribed")),
          "alias unsubscribe lifetime");
  df_edit_free(&edit);
  close_store(db);
  require(has_value(view, 1, DF_ATTR_TITLE, LIT("new")) && df_view_size(kept) == 1,
          "unsubscribed views after close");
  df_view_release(kept);
  df_view_release(view);
}
void numeric_attributes(void) {
  char *d = directory(), *copy = directory();
  df_store *db = open_store(d), *replica = open_store(copy);
  const uint32_t flag = UINT32_C(0x80000001), rank = UINT32_MAX, link = UINT32_C(0x70000003);
  unsigned calls = 0;
  df_match clauses[] = {{df_var(0), flag, df_const(df_bool(true)), false},
                        {df_var(0), rank, df_var(1), true}};
  df_watch *watch =
      df_watch_query(db, (df_query_spec){clauses, 2, false}, (df_closure){notified, &calls});
  require(watch && !df_view_size(watch->result), "subscribe before unknown column exists");
  df_watch *all = df_watch_query(db, (df_query_spec){NULL, 0, true}, (df_closure){0});
  df_edit edit = {0};
  for (uint32_t i = 0; i < 128; ++i) {
    require(df_edit_set(&edit, i, flag, df_bool(true)) &&
                df_edit_set(&edit, i, rank, df_int(128 - i)) &&
                df_edit_set(&edit, i, UINT32_C(0x90000000) + i, df_string_z("opaque")),
            "sparse numeric batch");
  }
  require(df_edit_apply(db, &edit) == DF_OK && df_view_size(watch->result) == 128,
          "unknown numeric predicate/projection");
  df_entities ids = {0};
  require(df_view_entities(watch->result, rank, 0, &ids) == DF_OK && ids.count == 128 &&
              ids.data[0] == 127,
          "sort by uint32 max attribute");
  df_entities_free(&ids);
  unsigned previous_calls = calls;
  require(df_edit_set(&edit, 0, flag, df_bool(false)) && df_edit_apply(db, &edit) == DF_OK &&
              calls == previous_calls + 1 && df_view_size(watch->result) == 127,
          "unknown predicate invalidation");
  require(df_edit_set(&edit, 1, link, df_entity(2)) && df_edit_apply(db, &edit) == DF_OK,
          "unknown reference attribute");
  df_match joined[] = {{df_id(1), link, df_var(0), false}, {df_var(0), rank, df_var(1), true}};
  df_watch *join = df_watch_query(db, (df_query_spec){joined, 2, false}, (df_closure){0});
  require(join && df_view_size(join->result) == 1, "join through unknown attribute");
  records before = export_records(db);
  import_records(replica, export_op(db, 6), 7, false);
  require(same_records(export_records(replica), before),
          "numeric entity codec preserves unknown IDs");
  import_records(replica, export_records(db), 13, false);
  require(same_records(export_records(replica), before),
          "numeric fact import preserves unknown IDs");
  require(df_edit_set(&edit, 999, UINT32_C(0x81234567), df_bool(true)) &&
              df_edit_delete(&edit, 999) && df_edit_apply(db, &edit) == DF_OK,
          "delete attribute introduced in same batch");
  require(same_records(export_records(db), before), "no pending unknown field survives delete");
  require(df_edit_delete(&edit, 1) && df_edit_apply(db, &edit) == DF_OK &&
              !df_view_size(join->result),
          "delete unknown indexed fields and update join");
  records deleted = export_records(db);
  df_edit_free(&edit);
  df_watch_remove(db, &join);
  df_watch_remove(db, &watch);
  df_watch_remove(db, &all);
  close_store(db);
  db = open_store(d);
  require(same_records(export_records(db), deleted), "unknown numeric IDs survive reopen");
  close_store(db);
  close_store(replica);
}
void wire_api(void) {
  char *d = directory();
  df_store *db = open_store(d);
  df_buffer out = {0};
  require(df_api_version() == 2, "numeric binding ABI version");
  lb_buffer w = request(1);
  lb_u8(&w, 1);
  lb_u32(&w, 0);
  lb_u32(&w, 0);
  require(!df_call(db, w.data, w.size, &out), "wire subscribe");
  lb_reader r = {lb_bytes_make(out.data, out.size), false};
  uint64_t id = lb_read_u64(&r);
  df_free(out.data);
  for (size_t i = 0; i < w.size; ++i) {
    require(df_call(db, w.data, i, &out) == 1, "truncated subscription");
    df_free(out.data);
  }
  lb_buffer_free(&w);
  w = request(9);
  lb_u64(&w, id);
  lb_u64(&w, 1);
  lb_u32(&w, attr("missing"));
  require(!df_call(db, w.data, w.size, &out) && out.size == 1 && !out.data[0], "absent pair");
  df_free(out.data);
  for (size_t i = 0; i < w.size; ++i) {
    require(df_call(db, w.data, i, &out) == 1, "truncated lookup");
    df_free(out.data);
  }
  lb_buffer_free(&w);
  void *view = df_result(db, id, &out), *same_view = df_result(db, id, &out);
  require(view && same_view && df_result_same(view, same_view), "wire shared result");
  df_result_release(same_view);
  require(!df_result_changes(view, &out) && out.size == 10 && out.data[0] == 1, "initial reset");
  df_free(out.data);
  require(!df_result_list(view, &out) && out.size == 4, "empty list");
  df_free(out.data);
  // Wire IDs are 64-bit: reject overflow before narrowing into the native API.
  w = request(10);
  lb_u32(&w, 0);
  lb_u32(&w, 1);
  lb_u64(&w, (uint64_t)UINT32_MAX + 1);
  lb_u32(&w, attr("title"));
  lb_blob(&w, LIT("bad"));
  require(df_call(db, w.data, w.size, &out) == 1 && df_view_size(view) == 0, "out-of-range entity");
  df_free(out.data);
  lb_buffer_free(&w);
  // Multi-view edits retain their wire-level atomic transaction semantics.
  w = request(8);
  lb_u32(&w, 2);
  for (unsigned i = 0; i < 2; ++i) {
    lb_u64(&w, id);
    lb_u32(&w, 0);
    lb_u32(&w, 1);
    lb_u64(&w, i + 1);
    lb_u32(&w, attr("title"));
    lb_blob(&w, LIT("multi"));
  }
  uint64_t revision = df_revision(db);
  require(!df_call(db, w.data, w.size, &out) && df_revision(db) == revision + 1 &&
              df_view_size(view) == 2,
          "multi-view atomic edit");
  df_free(out.data);
  lb_buffer_free(&w);
  w = request(8);
  lb_u32(&w, 2);
  for (unsigned i = 0; i < 2; ++i) {
    lb_u64(&w, id);
    lb_u32(&w, 0);
    lb_u32(&w, 1);
    lb_u64(&w, i + 1);
    lb_u32(&w, attr("title"));
    lb_blob(&w, i ? filled(65535) : LIT("broken"));
  }
  require(df_call(db, w.data, w.size, &out) == 1 && has_value(view, 1, DF_ATTR_TITLE, LIT("multi")),
          "multi-view rollback");
  df_free(out.data);
  lb_buffer_free(&w);
  w = request(11);
  require(!df_call(db, w.data, w.size, &out), "wire flush");
  df_free(out.data);
  lb_buffer_free(&w);
  require(!df_close_checked(db, &out), "checked close");
  df_free(out.data);
  require(!df_result_info(view, &out) && out.size == 8, "wire retained result");
  df_free(out.data);
  df_result_release(view);
}
int main(void) {
  struct {
    const char *name;
    void (*fn)(void);
  } cases[] = {{"semantics/sharing", semantics_and_sharing},
               {"routing", routing},
               {"pulls", pulls},
               {"incremental oracle", incremental_queries},
               {"planner oracle", planned_queries},
               {"work/churn", work_and_churn},
               {"storage/failures", storage_and_failures},
               {"identity/persistence", identity_and_persistence},
               {"direct reads", direct_reads},
               {"repeated projection", repeated_projection},
               {"numeric attributes", numeric_attributes},
               {"wire API", wire_api}};
  for (size_t i = 0; i < COUNT(cases); i++) {
    fprintf(stderr, "Running %s\n", cases[i].name);
    cases[i].fn();
    cleanup();
  }
  puts("PASS: direct C edits, queries, independent models, routing, storage, rollback, ownership "
       "and wire ABI");
}
