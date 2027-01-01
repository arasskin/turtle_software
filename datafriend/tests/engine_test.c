#include "test_support.h"
#include "lmdb.h"

static void notified(void *context, DatafriendView *view) {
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
static bytes filled(size_t n) { return littlebear_bytes_make(memset(fixture_data(n), 'x', n), n); }
static bytes entity_value(uint32_t id) {
  uint8_t *s = fixture_data(9);
  s[0] = 6;
  for (unsigned i = 0; i < 8; i++)
    s[8 - i] = (uint8_t)((uint64_t)id >> (i * 8));
  return littlebear_bytes_make(s, 9);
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
  REQUIRE(i < COUNT(m->items), "model capacity");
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
static facts contents(DatafriendView *v) {
  facts m = {0};
  for (size_t i = 0; i < datafriend_view_size(v); i++) {
    uint64_t key, hash;
    size_t n;
    const uint8_t *data;
    void *box = datafriend_view_at(v, i, &key);
    REQUIRE(box, "view entry");
    datafriend_box_value(box, &data, &n, &hash);
    uint8_t *copy = fixture_data(n);
    if (n)
      memcpy(copy, data, n);
    assign(&m, key >> 32, (uint32_t)key, littlebear_bytes_make(copy, n));
  }
  REQUIRE(m.n == datafriend_view_size(v), "view count");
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
    REQUIRE(s->n < COUNT(s->keys), "set capacity");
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
static void verify_keys(LittlebearReader *r, const keyset *expected) {
  uint32_t n = littlebear_read_u32(r);
  keyset actual = {0};
  REQUIRE(n == expected->n, "set size");
  while (n--)
    add_key(&actual, littlebear_read_u32(r));
  REQUIRE(same_keys(&actual, expected), "changed IDs");
}
static void check_changes(DatafriendView *v, const facts *before, const facts *after) {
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
  DatafriendBuffer out = {0};
  DatafriendChanges changes;
  REQUIRE(datafriend_view_changes(v, &changes) && !changes.reset, "native summary");
  REQUIRE(changes.membership != same_keys(members, members + 1), "native membership");
  keyset changed_ids = {0}, changed_attrs = {0};
  uint32_t key;
  while (datafriend_changes_next_entity(&changes, &key)) {
    REQUIRE(!includes(&changed_ids, key), "duplicate changed entity");
    add_key(&changed_ids, key);
  }
  while (datafriend_changes_next_attribute(&changes, &key)) {
    REQUIRE(!includes(&changed_attrs, key), "duplicate changed attribute");
    add_key(&changed_attrs, key);
  }
  REQUIRE(same_keys(&changed_ids, &entities) && same_keys(&changed_attrs, &attrs), "native changes");
  REQUIRE(!datafriend_changes_next_entity(&changes, &key) && !datafriend_changes_next_attribute(&changes, &key),
          "exhausted iterators");
  REQUIRE(!datafriend_result_changes(v, &out), "change summary");
  LittlebearReader r = {littlebear_bytes_make(out.data, out.size), false};
  REQUIRE(littlebear_read_u8(&r) == 0, "normal edit requested reset");
  REQUIRE((bool)littlebear_read_u8(&r) != same_keys(members, members + 1), "membership summary");
  verify_keys(&r, &entities);
  verify_keys(&r, &attrs);
  REQUIRE(littlebear_reader_end(&r), "summary length");
  datafriend_free(out.data);
}
typedef struct {
  DatafriendMatch clauses[4];
  size_t n;
} query;
typedef struct {
  bytes values[64];
  fact matched[4];
} bindings;
static bool bind_term(bindings *b, DatafriendValue t, bytes val) {
  int variable = datafriend_var_index(t);
  if (variable < 0)
    return equal(wire_bytes(t), val);
  bytes *slot = &b->values[variable];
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
  DatafriendMatch c = q->clauses[depth];
  for (size_t i = 0; i < m->n; i++) {
    fact f = m->items[i];
    if (f.attribute != c.attribute)
      continue;
    bindings next = *bound;
    uint8_t encoded[9] = {6};
    for (unsigned j = 0; j < 4; j++)
      encoded[8 - j] = (uint8_t)(f.entity >> (8 * j));
    if (bind_term(&next, c.entity, littlebear_bytes_make(encoded, 9)) &&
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
  DatafriendDatabase *db;
  DatafriendEdit edit;
  facts model;
  query *queries;
  size_t n;
  DatafriendWatch *watches[12];
  unsigned calls[12], alias_calls;
  facts previous[12];
} scenario;
static void check_model(scenario *t) {
  for (size_t i = 0; i < t->n; i++) {
    query *q = &t->queries[i];
    facts expected = reference_query(&t->model, q), actual = contents(t->watches[i]->result);
    REQUIRE(same(actual, expected), "incremental versus independent oracle");
    DatafriendView *once = datafriend_query_once(t->db, (DatafriendQuerySpec){q->clauses, q->n, false});
    REQUIRE(once && same(contents(once), expected), "incremental versus snapshot");
    datafriend_view_release(once);
    bool changed = !same(actual, t->previous[i]);
    REQUIRE(t->calls[i] == (unsigned)changed, "callback count");
    if (changed)
      check_changes(t->watches[i]->result, &t->previous[i], &actual);
    t->previous[i] = actual;
    t->calls[i] = 0;
    if (!i)
      REQUIRE(t->alias_calls == (unsigned)changed, "alias callback");
  }
  t->alias_calls = 0;
}
static void set(scenario *t, uint32_t id, const char *a, bytes v) {
  REQUIRE(datafriend_set(&t->edit, id, attr(a), raw(v)), "model set");
  assign(&t->model, id, attr(a), v);
}
static void commit(scenario *t) {
  REQUIRE(datafriend_edit_apply(t->db, &t->edit) == DF_OK, "model commit");
  check_model(t);
}
static void incremental_queries(void) {
  query queries[] = {
      {{{datafriend_var(0), attr("kind"), raw(LIT("task")), true},
        {datafriend_var(0), attr("title"), datafriend_var(1), true},
        {datafriend_var(0), attr("done"), datafriend_var(2), true}},
       3},
      {{{datafriend_var(0), attr("done"), raw(LIT("false")), false},
        {datafriend_var(0), attr("title"), datafriend_var(1), true}},
       2},
      {{{datafriend_var(0), attr("a"), datafriend_var(1), true}, {datafriend_var(0), attr("b"), datafriend_var(1), true}}, 2},
      {{{datafriend_var(0), attr("owner"), datafriend_var(0), false}, {datafriend_var(0), attr("title"), datafriend_var(1), true}},
       2},
      {{{raw(entity_value(0)), attr("title"), datafriend_var(1), true},
        {raw(entity_value(0)), attr("done"), raw(LIT("false")), false}},
       2},
      {{{raw(entity_value(UINT32_MAX)), attr("title"), datafriend_var(1), true}}, 1},
      {{{datafriend_var(0), attr("title"), datafriend_var(1), true}, {datafriend_var(0), attr("title"), datafriend_var(1), true}},
       2},
      {{{datafriend_var(0), attr("kind"), raw(LIT("task")), true},
        {datafriend_var(0), attr("done"), datafriend_var(1), false}},
       2},
      {{{datafriend_var(0), attr("owner"), datafriend_var(1), false},
        {datafriend_var(1), attr("name"), raw(LIT("Alex")), false},
        {datafriend_var(0), attr("title"), datafriend_var(2), true}},
       3},
      {{{datafriend_var(0), attr("title"), datafriend_var(1), true},
        {datafriend_var(2), attr("name"), raw(LIT("Alex")), false}},
       2},
      {{{raw(entity_value(0)), attr("title"), datafriend_var(1), true},
        {raw(entity_value(10)), attr("name"), raw(LIT("Alex")), false}},
       2},
      {{{raw(entity_value(0)), attr("owner"), datafriend_var(0), false},
        {datafriend_var(0), attr("name"), datafriend_var(1), true}},
       2},
  };
  scenario t = {.db = open_namespace(directory()), .queries = queries, .n = COUNT(queries)};
  REQUIRE(t.n == COUNT(t.watches), "cases");
  for (size_t i = 0; i < t.n; i++) {
    t.watches[i] = datafriend_watch_query(t.db, (DatafriendQuerySpec){queries[i].clauses, queries[i].n, false},
                                  (DatafriendClosure){notified, &t.calls[i]});
    REQUIRE(t.watches[i], "query watch");
    t.calls[i] = 0;
  }
  DatafriendWatch *alias = datafriend_watch_query(t.db, (DatafriendQuerySpec){queries[0].clauses, queries[0].n, false},
                                   (DatafriendClosure){notified, &t.alias_calls});
  REQUIRE(alias && datafriend_result_same(alias->result, t.watches[0]->result), "query alias");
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
  REQUIRE(datafriend_unset(&t.edit, 1, DF_ATTR_TITLE), "unset");
  erase(&t.model, 1, DF_ATTR_TITLE);
  set(&t, 0, "done", LIT("false"));
  commit(&t);
  uint32_t deletes[] = {10, UINT32_MAX, 11, 0};
  for (size_t i = 0; i < COUNT(deletes); i++) {
    REQUIRE(datafriend_edit_delete(&t.edit, deletes[i]), "delete");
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
  REQUIRE(datafriend_edit_retract(&t.edit, 0, DF_ATTR_TITLE, raw(LIT("stale"))), "stale fixture");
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
          REQUIRE(datafriend_edit_retract(&t.edit, id, attr(a), raw(v)), "model retract");
          if (contains(&t.model, (fact){id, attr(a), v}))
            erase(&t.model, id, attr(a));
        } else
          set(&t, id, a, v);
      }
      commit(&t);
    }
  }
  datafriend_edit_free(&t.edit);
  close_namespace(t.db);
}
static void planned_queries(void) {
  scenario t = {.db = open_namespace(directory())};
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
      {{{datafriend_var(2), attr("title"), datafriend_var(3), true},
        {datafriend_var(1), attr("parent"), datafriend_var(2), true},
        {datafriend_var(0), attr("parent"), datafriend_var(1), true},
        {datafriend_var(0), attr("title"), raw(LIT("0")), true}},
       4},
      {{{datafriend_var(0), attr("parent"), datafriend_var(1), true},
        {datafriend_var(1), attr("parent"), datafriend_var(2), true},
        {datafriend_var(0), attr("other"), datafriend_var(2), true}},
       3},
      {{{datafriend_var(0), attr("group"), datafriend_var(2), false},
        {datafriend_var(1), attr("mirror"), datafriend_var(2), true},
        {datafriend_var(0), attr("title"), datafriend_var(3), true},
        {datafriend_var(1), attr("kind"), raw(LIT("person")), false}},
       4},
      {{{datafriend_var(0), attr("self"), datafriend_var(0), true},
        {datafriend_var(0), attr("group"), datafriend_var(1), true},
        {datafriend_var(0), attr("mirror"), datafriend_var(1), true}},
       3},
      {{{datafriend_var(0), attr("group"), datafriend_var(63), true},
        {datafriend_var(0), attr("mirror"), datafriend_var(63), true}},
       2},
      {{{datafriend_var(0), attr("title"), datafriend_var(1), true},
        {datafriend_var(0), attr("missing"), datafriend_var(2), false}},
       2},
  };
  generator gen = seeded(854);
  for (size_t i = 0; i < COUNT(queries); i++) {
    query q = queries[i];
    facts expected = reference_query(&t.model, &q);
    for (size_t trial = 0; trial < 20; trial++) {
      for (size_t j = q.n; j > 1; --j) {
        size_t k = draw(&gen) % j;
        DatafriendMatch tmp = q.clauses[k];
        q.clauses[k] = q.clauses[j - 1];
        q.clauses[j - 1] = tmp;
      }
      DatafriendView *v = datafriend_query_once(t.db, (DatafriendQuerySpec){q.clauses, q.n, false});
      REQUIRE(v && same(contents(v), expected), "clause permutation/planner");
      datafriend_view_release(v);
    }
  }
  DatafriendMatch wide[32];
  for (uint32_t i = 0; i < 32; i++) {
    uint32_t a = field(i);
    REQUIRE(datafriend_set(&t.edit, i, a, raw(LIT("v"))), "wide seed");
    wide[i] = (DatafriendMatch){datafriend_entity(i), a, datafriend_var(i), i == 31};
  }
  commit(&t);
  DatafriendWatch *w = datafriend_watch_query(t.db, (DatafriendQuerySpec){wide, 32, false}, (DatafriendClosure){0});
  REQUIRE(w && datafriend_view_size(w->result) == 1, "32 groups");
  REQUIRE(datafriend_unset(&t.edit, 0, attr("field0")) && datafriend_edit_apply(t.db, &t.edit) == DF_OK &&
              !datafriend_view_size(w->result),
          "unprojected existence");
  datafriend_edit_free(&t.edit);
  close_namespace(t.db);
}

static bytes value_for(records list, uint64_t key) {
  for (size_t i = 0; i < list.n; i++)
    if (list.items[i].key == key)
      return list.items[i].value;
  abort();
}
static bytes corrupt(bytes b) {
  REQUIRE(b.size, "nonempty");
  uint8_t *copy = fixture_data(b.size);
  memcpy(copy, b.data, b.size);
  copy[b.size - 1] ^= 1;
  return littlebear_bytes_make(copy, b.size);
}
static void codec(MDB_env *env, char *value) {
  MDB_txn *tx;
  MDB_dbi meta;
  REQUIRE(!mdb_txn_begin(env, NULL, 0, &tx) && !mdb_dbi_open(tx, "meta", 0, &meta), "codec txn");
  MDB_val k = {5, "codec"}, v = {strlen(value), value};
  REQUIRE(!mdb_put(tx, meta, &k, &v, 0) && !mdb_txn_commit(tx), "codec change");
}
static void ordered(DatafriendView *result, DatafriendEntities *ids, uint32_t order, uint32_t secondary,
                    const uint32_t *expected, size_t n) {
  REQUIRE(datafriend_view_entities(result, order, secondary, ids) == DF_OK && ids->count == n &&
              !memcmp(ids->data, expected, n * sizeof(*expected)),
          "entity ordering");
}
void semantics_and_sharing(void) {
  char *d = directory();
  DatafriendDatabase *db = open_namespace(d);
  DatafriendEdit edit = {0};
  DatafriendOptions duplicate_options = {d, "default", DF_BUFFERED, 0};
  DatafriendBuffer error = {0};
  REQUIRE(!datafriend_database_open_standalone(&duplicate_options, &error), "multiple owners admitted");
  datafriend_free(error.data);
  DatafriendMatch title[] = {{datafriend_var(0), DF_ATTR_TITLE, datafriend_var(1), true}};
  DatafriendMatch color[] = {{datafriend_var(0), DF_ATTR_COLOR, datafriend_var(1), true}};
  DatafriendMatch incomplete[] = {{datafriend_var(0), DF_ATTR_DONE, raw(LIT("false")), true},
                           {datafriend_var(0), DF_ATTR_TITLE, datafriend_var(1), true}};
  DatafriendMatch joined[] = {{datafriend_var(0), DF_ATTR_OWNER, datafriend_var(1), false},
                       {datafriend_var(1), DF_ATTR_NAME, raw(LIT("Alex")), false},
                       {datafriend_var(0), DF_ATTR_TITLE, datafriend_var(2), true}};
  unsigned first_calls = 0, alias_calls = 0;
  DatafriendWatch *all = datafriend_watch_query(db, (DatafriendQuerySpec){NULL, 0, true}, (DatafriendClosure){0});
  DatafriendWatch *titles =
      datafriend_watch_query(db, (DatafriendQuerySpec){title, 1, false}, (DatafriendClosure){notified, &first_calls});
  DatafriendWatch *alias =
      datafriend_watch_query(db, (DatafriendQuerySpec){title, 1, false}, (DatafriendClosure){notified, &alias_calls});
  DatafriendWatch *unrelated = datafriend_watch_query(db, (DatafriendQuerySpec){color, 1, false}, (DatafriendClosure){0});
  DatafriendWatch *open = datafriend_watch_query(db, (DatafriendQuerySpec){incomplete, 2, false}, (DatafriendClosure){0});
  DatafriendWatch *owned = datafriend_watch_query(db, (DatafriendQuerySpec){joined, 3, false}, (DatafriendClosure){0});
  REQUIRE(all && titles && alias && unrelated && open && owned, "subscriptions");
  REQUIRE(titles->id != alias->id && datafriend_result_same(titles->result, alias->result),
          "shared query handles");
  DatafriendView *retained = open->result;
  datafriend_view_retain(retained);
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("first"))) &&
              datafriend_set(&edit, 1, DF_ATTR_DONE, raw(LIT("false"))) &&
              datafriend_set(&edit, 1, DF_ATTR_OWNER, datafriend_entity(10)) &&
              datafriend_set(&edit, 10, DF_ATTR_NAME, raw(LIT("Alex"))),
          "seed");
  REQUIRE(datafriend_edit_apply(db, &edit) == DF_OK, "seed commit");
  REQUIRE(datafriend_view_size(open->result) == 2 && datafriend_view_size(owned->result) == 1 &&
              datafriend_recomputed(db) == 4,
          "join/projection/invalidation");
  void *box = datafriend_view_box(titles->result, pair_key(1, DF_ATTR_TITLE));
  REQUIRE(box == datafriend_view_box(all->result, pair_key(1, DF_ATTR_TITLE)), "shared value boxes");
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_DONE, raw(LIT("true"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "predicate edit");
  REQUIRE(!datafriend_view_size(retained) && datafriend_recomputed(db) == 2, "retained live predicate result");
  REQUIRE(datafriend_view_box(titles->result, pair_key(1, DF_ATTR_TITLE)) == box, "untouched box replaced");
  REQUIRE(datafriend_edit_retract(&edit, 1, DF_ATTR_TITLE, raw(LIT("stale"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "stale retract");
  REQUIRE(has_value(titles->result, 1, DF_ATTR_TITLE, LIT("first")), "compare before retract");
  REQUIRE(datafriend_edit_retract(&edit, 1, DF_ATTR_TITLE, raw(LIT("first"))) &&
              datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("new"))) &&
              datafriend_set(&edit, 2, DF_ATTR_TITLE, raw(LIT("second"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "replace/add");
  uint64_t revision = datafriend_revision(db);
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("new"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_revision(db) == revision,
          "no-op revision");
  REQUIRE(first_calls == alias_calls, "alias callbacks diverged");
  DatafriendMatch filtered[] = {{datafriend_var(0), DF_ATTR_TITLE, raw(LIT("new")), true}};
  DatafriendWatch *filter = datafriend_watch_query(db, (DatafriendQuerySpec){filtered, 1, false}, (DatafriendClosure){0});
  REQUIRE(filter && datafriend_view_size(filter->result) == 1, "constant identity");
  facts before = contents(all->result);
  revision = datafriend_revision(db);
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("corrupt"))), "failure fixture");
  bytes big = filled(65535);
  datafriend_set(&edit, 99, DF_ATTR_BIG, raw(big));
  REQUIRE(datafriend_edit_apply(db, &edit) == DF_ERROR && same(contents(all->result), before) &&
              datafriend_revision(db) == revision,
          "oversized batch rollback");
  // A late failure restores facts, query indexes, and retained views together.
  datafriend_test_commit_failure(db);
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("broken"))) &&
              datafriend_set(&edit, 10, DF_ATTR_NAME, raw(LIT("Other"))),
          "late failure fixture");
  REQUIRE(datafriend_edit_apply(db, &edit) == DF_ERROR && same(contents(all->result), before) &&
              datafriend_revision(db) == revision,
          "commit rollback");
  DatafriendWatch *recovered[] = {titles, unrelated, owned};
  for (size_t i = 0; i < COUNT(recovered); i++) {
    DatafriendWatch *w = recovered[i];
    DatafriendBuffer out = {0};
    DatafriendChanges changes;
    uint32_t key;
    REQUIRE(datafriend_view_changes(w->result, &changes) && changes.reset &&
                !datafriend_changes_next_entity(&changes, &key) && !datafriend_changes_next_attribute(&changes, &key),
            "native recovery reset");
    REQUIRE(!datafriend_result_changes(w->result, &out) && out.size && out.data[0] == 1, "recovery reset");
    datafriend_free(out.data);
  }
  REQUIRE(datafriend_set(&edit, 10, DF_ATTR_NAME, raw(LIT("Other"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && !datafriend_view_size(owned->result),
          "join index after recovery");
  datafriend_watch_remove(db, &titles);
  datafriend_watch_remove(db, &titles);
  for (uint32_t i = 0; i < 200; ++i) {
    REQUIRE(datafriend_set(&edit, 1000 + i, DF_ATTR_TITLE, raw(decimal(i))) &&
                datafriend_edit_apply(db, &edit) == DF_OK,
            "serialized edits");
    REQUIRE(datafriend_view_size(alias->result) == 3 + i, "edit returned before publication");
  }
  REQUIRE(datafriend_database_flush(db) == DF_OK, "flush");
  datafriend_edit_free(&edit);
  close_namespace(db);
  REQUIRE(!datafriend_view_size(retained), "view lifetime after close");
  datafriend_view_release(retained);
  db = open_namespace(d);
  DatafriendView *once = datafriend_query_once(db, (DatafriendQuerySpec){title, 1, false});
  REQUIRE(once && datafriend_view_size(once) == 202, "reopen/index rebuild");
  datafriend_view_release(once);
  close_namespace(db);
}

void routing(void) {
  char *d = directory();
  DatafriendDatabase *db = open_namespace(d);
  DatafriendEdit edit = {0};
  DatafriendWatch *rows[1000];
  unsigned changed = 0, alias_changed = 0;
  for (uint32_t id = 0; id < 1000; ++id) {
    DatafriendMatch q[] = {{datafriend_entity(id), DF_ATTR_TITLE, datafriend_var(0), true},
                    {datafriend_entity(id), DF_ATTR_DONE, raw(LIT("false")), false}};
    DatafriendWatch *w =
        datafriend_watch_query(db, (DatafriendQuerySpec){q, 2, false}, (DatafriendClosure){notified, &changed});
    REQUIRE(w, "fixed watch");
    rows[id] = w;
    REQUIRE(datafriend_set(&edit, id, DF_ATTR_TITLE, raw(LIT("task"))) &&
                datafriend_set(&edit, id, DF_ATTR_DONE, raw(LIT("false"))),
            "fixed seed");
  }
  REQUIRE(datafriend_edit_apply(db, &edit) == DF_OK, "seed");
  DatafriendMatch q[] = {{datafriend_entity(1), DF_ATTR_TITLE, datafriend_var(0), true},
                  {datafriend_entity(1), DF_ATTR_DONE, raw(LIT("false")), false}};
  DatafriendWatch *alias =
      datafriend_watch_query(db, (DatafriendQuerySpec){q, 2, false}, (DatafriendClosure){notified, &alias_changed});
  REQUIRE(alias && datafriend_result_same(alias->result, rows[1]->result), "fixed alias");
  changed = alias_changed = 0;
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("updated"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "fixed edit");
  REQUIRE(datafriend_recomputed(db) == 1 && changed == 1 && alias_changed == 1, "fixed alias routing");
  datafriend_test_commit_failure(db);
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("bad"))) &&
              datafriend_edit_apply(db, &edit) == DF_ERROR,
          "fixed failure");
  REQUIRE(has_value(alias->result, 1, DF_ATTR_TITLE, LIT("updated")), "fixed rollback");
  REQUIRE(datafriend_set(&edit, 0, DF_ATTR_TITLE, raw(LIT("zero"))) &&
              datafriend_set(&edit, 2, DF_ATTR_DONE, raw(LIT("true"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "zero/batch edit");
  REQUIRE(datafriend_recomputed(db) == 2 && !datafriend_view_size(rows[2]->result) &&
              has_value(rows[0]->result, 0, DF_ATTR_TITLE, LIT("zero")),
          "fixed zero/batch routing");
  REQUIRE(datafriend_edit_delete(&edit, 1) && datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 1 &&
              !datafriend_view_size(alias->result),
          "fixed deletion");
  datafriend_watch_remove(db, &rows[1]);
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("back"))) &&
              datafriend_set(&edit, 1, DF_ATTR_DONE, raw(LIT("false"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 1,
          "fixed alias lifetime");
  datafriend_watch_remove(db, &alias);
  for (size_t i = 0; i < COUNT(rows); i++)
    datafriend_watch_remove(db, &rows[i]);
  DatafriendMatch fixed_title[] = {{datafriend_entity(5), DF_ATTR_TITLE, datafriend_var(0), true}},
           fixed_done[] = {{datafriend_entity(6), DF_ATTR_DONE, datafriend_var(0), true}};
  DatafriendWatch *t = datafriend_watch_query(db, (DatafriendQuerySpec){fixed_title, 1, false}, (DatafriendClosure){0}),
           *f = datafriend_watch_query(db, (DatafriendQuerySpec){fixed_done, 1, false}, (DatafriendClosure){0});
  REQUIRE(t && f, "pair watches");
  REQUIRE(datafriend_set(&edit, 5, DF_ATTR_DONE, raw(LIT("true"))) &&
              datafriend_set(&edit, 6, DF_ATTR_TITLE, raw(LIT("other"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 0,
          "Cartesian product routing");
  datafriend_watch_remove(db, &t);
  datafriend_watch_remove(db, &f);
  DatafriendMatch join[] = {{datafriend_entity(1), DF_ATTR_OWNER, datafriend_var(0), false},
                     {datafriend_var(0), DF_ATTR_NAME, datafriend_var(1), true}};
  DatafriendWatch *j = datafriend_watch_query(db, (DatafriendQuerySpec){join, 2, false}, (DatafriendClosure){0});
  REQUIRE(j, "join");
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_OWNER, datafriend_entity(2000)) &&
              datafriend_set(&edit, 2000, DF_ATTR_NAME, raw(LIT("Alex"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "join seed");
  REQUIRE(datafriend_set(&edit, 2000, DF_ATTR_NAME, raw(LIT("New"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK &&
              has_value(j->result, 2000, DF_ATTR_NAME, LIT("New")),
          "variable side of fixed join");
  REQUIRE(datafriend_set(&edit, 2, DF_ATTR_OWNER, datafriend_entity(2000)) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 0,
          "fixed join over-invalidation");
  REQUIRE(datafriend_set(&edit, 2001, DF_ATTR_NAME, raw(LIT("other"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 0,
          "unrelated joined attribute");
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_OWNER, datafriend_entity(2002)) &&
              datafriend_edit_apply(db, &edit) == DF_OK && !datafriend_view_size(j->result),
          "retarget missing destination");
  REQUIRE(datafriend_set(&edit, 2000, DF_ATTR_NAME, raw(LIT("old"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 0,
          "old destination still routed");
  REQUIRE(datafriend_set(&edit, 2002, DF_ATTR_NAME, raw(LIT("arrived"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 1 &&
              has_value(j->result, 2002, DF_ATTR_NAME, LIT("arrived")),
          "missing read did not subscribe");
  datafriend_test_commit_failure(db);
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_OWNER, datafriend_entity(2000)) &&
              datafriend_edit_apply(db, &edit) == DF_ERROR &&
              has_value(j->result, 2002, DF_ATTR_NAME, LIT("arrived")),
          "rolled back join");
  REQUIRE(datafriend_set(&edit, 2000, DF_ATTR_NAME, raw(LIT("ignored"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 0 &&
              datafriend_set(&edit, 2002, DF_ATTR_NAME, raw(LIT("kept"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 1 &&
              has_value(j->result, 2002, DF_ATTR_NAME, LIT("kept")),
          "rolled back routes");
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_OWNER, datafriend_entity(2000)) &&
              datafriend_edit_apply(db, &edit) == DF_OK &&
              has_value(j->result, 2000, DF_ATTR_NAME, LIT("ignored")),
          "rebind to existing destination");
  REQUIRE(datafriend_edit_delete(&edit, 2000) && datafriend_edit_apply(db, &edit) == DF_OK &&
              !datafriend_view_size(j->result),
          "joined deletion");
  datafriend_watch_remove(db, &j);
  /* A chain can be written backwards and two clauses can initially share
   * a route. Moving one endpoint must keep the other clause subscribed. */
  DatafriendMatch chain[] = {{datafriend_var(63), DF_ATTR_NAME, datafriend_var(1), true},
                      {datafriend_var(0), DF_ATTR_OWNER, datafriend_var(63), false},
                      {datafriend_entity(1), DF_ATTR_OWNER, datafriend_var(0), false},
                      {datafriend_entity(1), DF_ATTR_NAME, datafriend_var(2), true}};
  j = datafriend_watch_query(db, (DatafriendQuerySpec){chain, COUNT(chain), false}, (DatafriendClosure){0});
  REQUIRE(j && !datafriend_view_size(j->result), "unresolved multi-hop join");
  REQUIRE(datafriend_set(&edit, 2000, DF_ATTR_OWNER, datafriend_entity(1)) &&
              datafriend_set(&edit, 1, DF_ATTR_NAME, raw(LIT("root"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_view_size(j->result) == 1,
          "aliased root and destination");
  REQUIRE(datafriend_set(&edit, 2000, DF_ATTR_OWNER, datafriend_entity(2002)) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_view_size(j->result) == 2 &&
              datafriend_set(&edit, 1, DF_ATTR_NAME, raw(LIT("root changed"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK &&
              has_value(j->result, 1, DF_ATTR_NAME, LIT("root changed")),
          "root route lost on rebind");
  REQUIRE(datafriend_set(&edit, 2000, DF_ATTR_OWNER, datafriend_int(2002)) &&
              datafriend_edit_apply(db, &edit) == DF_OK && !datafriend_view_size(j->result) &&
              datafriend_set(&edit, 2002, DF_ATTR_NAME, raw(LIT("unused"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 0,
          "invalid reference must detach destination");
  datafriend_watch_remove(db, &j);
  DatafriendMatch endpoints[] = {{datafriend_entity(0), DF_ATTR_TITLE, datafriend_var(0), true},
                          {datafriend_entity(UINT32_MAX), DF_ATTR_TITLE, datafriend_var(1), true}};
  DatafriendWatch *ends = datafriend_watch_query(db, (DatafriendQuerySpec){endpoints, 2, false}, (DatafriendClosure){0});
  REQUIRE(ends, "endpoints");
  REQUIRE(datafriend_set(&edit, UINT32_MAX, DF_ATTR_TITLE, raw(LIT("last"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_view_size(ends->result) == 2,
          "multiple fixed endpoints");
  datafriend_watch_remove(db, &ends);
  // Predicate index: transitions route both old/new groups, even when projected
  // fields and the predicate change in the same transaction.
  DatafriendWatch *groups[64];
  for (uint32_t owner = 0; owner < 64; ++owner) {
    DatafriendMatch group[] = {{datafriend_var(0), DF_ATTR_OWNER, datafriend_entity(owner), false},
                        {datafriend_var(0), DF_ATTR_DONE, raw(LIT("false")), false},
                        {datafriend_var(0), DF_ATTR_X, datafriend_var(1), true}};
    DatafriendWatch *w = datafriend_watch_query(db, (DatafriendQuerySpec){group, 3, false}, (DatafriendClosure){0});
    REQUIRE(w, "predicate watch");
    groups[owner] = w;
  }
  REQUIRE(datafriend_set(&edit, 0, DF_ATTR_OWNER, datafriend_entity(0)) &&
              datafriend_set(&edit, 0, DF_ATTR_DONE, raw(LIT("false"))) &&
              datafriend_set(&edit, 0, DF_ATTR_X, raw(LIT("a"))) && datafriend_edit_apply(db, &edit) == DF_OK,
          "predicate seed");
  REQUIRE(datafriend_recomputed(db) == 1 && datafriend_view_size(groups[0]->result) == 1, "predicate seed routing");
  REQUIRE(datafriend_set(&edit, 0, DF_ATTR_OWNER, datafriend_entity(1)) &&
              datafriend_set(&edit, 0, DF_ATTR_X, raw(LIT("moved"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "predicate move");
  REQUIRE(datafriend_recomputed(db) == 2 && !datafriend_view_size(groups[0]->result) &&
              has_value(groups[1]->result, 0, DF_ATTR_X, LIT("moved")),
          "old/new predicate routing");
  datafriend_test_commit_failure(db);
  REQUIRE(datafriend_set(&edit, 0, DF_ATTR_OWNER, datafriend_entity(0)) &&
              datafriend_edit_apply(db, &edit) == DF_ERROR,
          "predicate failure");
  REQUIRE(datafriend_set(&edit, 0, DF_ATTR_X, raw(LIT("recovered"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 1 &&
              has_value(groups[1]->result, 0, DF_ATTR_X, LIT("recovered")),
          "predicate rollback index");
  REQUIRE(datafriend_unset(&edit, 0, DF_ATTR_OWNER) && datafriend_edit_apply(db, &edit) == DF_OK &&
              !datafriend_view_size(groups[1]->result),
          "predicate removal");
  REQUIRE(datafriend_set(&edit, 0, DF_ATTR_OWNER, datafriend_entity(0)) && datafriend_edit_apply(db, &edit) == DF_OK &&
              has_value(groups[0]->result, 0, DF_ATTR_X, LIT("recovered")),
          "added predicate uses existing fields");
  datafriend_watch_remove(db, &groups[0]);
  REQUIRE(datafriend_set(&edit, 0, DF_ATTR_X, raw(LIT("unwatched"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 0,
          "predicate unsubscribe");
  for (uint32_t owner = 1; owner < 64; ++owner)
    datafriend_watch_remove(db, &groups[owner]);

  for (uint32_t owner = 0; owner < 3; ++owner) {
    DatafriendMatch join[] = {{datafriend_var(0), DF_ATTR_OWNER, datafriend_entity(owner), false},
                       {datafriend_var(0), DF_ATTR_ID, datafriend_var(1), false},
                       {datafriend_var(0), DF_ATTR_X, datafriend_var(2), true},
                       {datafriend_var(1), DF_ATTR_TITLE, datafriend_var(3), false}};
    groups[owner] = datafriend_watch_query(db, (DatafriendQuerySpec){join, 4, false}, (DatafriendClosure){0});
    REQUIRE(groups[owner], "predicate join");
  }
  REQUIRE(datafriend_set(&edit, 0, DF_ATTR_ID, datafriend_entity(9)) &&
              datafriend_set(&edit, 9, DF_ATTR_TITLE, raw(LIT("title"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_view_size(groups[0]->result) == 1,
          "join target without its own predicate");
  REQUIRE(datafriend_set(&edit, 0, DF_ATTR_X, raw(LIT("changed"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 1 &&
              has_value(groups[0]->result, 0, DF_ATTR_X, LIT("changed")),
          "only the matching join sees a source change");
  REQUIRE(datafriend_set(&edit, 0, DF_ATTR_OWNER, datafriend_entity(1)) &&
              datafriend_set(&edit, 0, DF_ATTR_X, raw(LIT("other"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 2 &&
              !datafriend_view_size(groups[0]->result) &&
              has_value(groups[1]->result, 0, DF_ATTR_X, LIT("other")),
          "move between joined predicates");
  REQUIRE(datafriend_set(&edit, 9, DF_ATTR_TITLE, raw(LIT("renamed"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 0,
          "replacement preserves presence");
  REQUIRE(datafriend_unset(&edit, 9, DF_ATTR_TITLE) && datafriend_edit_apply(db, &edit) == DF_OK &&
              !datafriend_view_size(groups[1]->result),
          "removed presence invalidates join");
  REQUIRE(datafriend_set(&edit, 9, DF_ATTR_TITLE, raw(LIT("again"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_view_size(groups[1]->result) == 1,
          "restored presence repairs join");
  REQUIRE(datafriend_set(&edit, 0, DF_ATTR_ID, datafriend_entity(999999)) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 1 &&
              !datafriend_view_size(groups[1]->result),
          "unprojected reference still binds the joined subject");
  for (uint32_t owner = 0; owner < 3; ++owner)
    datafriend_watch_remove(db, &groups[owner]);

  /* One route can be shared by a projection and a presence check. */
  DatafriendMatch both[] = {{datafriend_var(0), DF_ATTR_TITLE, datafriend_var(1), true},
                     {datafriend_var(0), DF_ATTR_TITLE, datafriend_var(2), false}};
  DatafriendWatch *shared = datafriend_watch_query(db, (DatafriendQuerySpec){both, 2, false}, (DatafriendClosure){0});
  REQUIRE(shared && datafriend_set(&edit, 9, DF_ATTR_TITLE, raw(LIT("updated"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK &&
              has_value(shared->result, 9, DF_ATTR_TITLE, LIT("updated")),
          "presence check cannot mask a projection on the same route");
  datafriend_watch_remove(db, &shared);
  datafriend_edit_free(&edit);
  close_namespace(db);
}

static void pulls(void) {
  DatafriendDatabase *db = open_namespace(directory());
  DatafriendEdit e = {0};
  DatafriendMatch fields[] = {{datafriend_var(0), DF_ATTR_OWNER, datafriend_entity(42), true},
                       {datafriend_var(1), DF_ATTR_TITLE, datafriend_var(2), DF_PULL},
                       {datafriend_var(0), DF_ATTR_ID, datafriend_var(1), DF_PULL},
                       {datafriend_var(0), DF_ATTR_X, datafriend_var(3), DF_PULL},
                       {datafriend_var(0), DF_ATTR_DONE, datafriend_var(4), DF_PULL}};
  DatafriendQuerySpec spec = {fields, COUNT(fields), false};
  unsigned calls = 0;
  DatafriendWatch *w = datafriend_watch_query(db, spec, (DatafriendClosure){notified, &calls});
  REQUIRE(w && calls == 1, "pull registration");
  DatafriendView *v = w->result;
  REQUIRE(datafriend_set(&e, 1, DF_ATTR_OWNER, datafriend_entity(42)) &&
              datafriend_set(&e, 2, DF_ATTR_OWNER, datafriend_entity(42)) &&
              datafriend_set(&e, 9, DF_ATTR_TITLE, raw(LIT("unrelated"))) &&
              datafriend_edit_apply(db, &e) == DF_OK && datafriend_view_size(v) == 2 && calls == 2,
          "incomplete members survive without pulling unrelated facts");
  REQUIRE(datafriend_set(&e, 1, DF_ATTR_ID, datafriend_entity(8)) &&
              datafriend_set(&e, 1, DF_ATTR_X, datafriend_int(1)) &&
              datafriend_set(&e, 2, DF_ATTR_DONE, datafriend_bool(false)) &&
              datafriend_edit_apply(db, &e) == DF_OK && datafriend_view_size(v) == 5,
          "independent fields and a dangling reference");
  REQUIRE(datafriend_set(&e, 8, DF_ATTR_TITLE, raw(LIT("late"))) &&
              datafriend_edit_apply(db, &e) == DF_OK && has_value(v, 8, DF_ATTR_TITLE, LIT("late")),
          "missing nested field arrives");
  REQUIRE(datafriend_set(&e, 9, DF_ATTR_TITLE, raw(LIT("other"))) &&
              datafriend_edit_apply(db, &e) == DF_OK && datafriend_recomputed(db) == 0,
          "unreachable pull replacement");
  REQUIRE(datafriend_set(&e, 8, DF_ATTR_TITLE, raw(LIT("revised"))) &&
              datafriend_edit_apply(db, &e) == DF_OK && has_value(v, 8, DF_ATTR_TITLE, LIT("revised")),
          "reachable pull replacement");
  DatafriendView *snapshot = datafriend_query_once(db, spec);
  REQUIRE(snapshot && datafriend_view_size(snapshot) == 6, "pull snapshot");
  REQUIRE(datafriend_set(&e, 1, DF_ATTR_ID, datafriend_entity(9)) &&
              datafriend_set(&e, 1, DF_ATTR_DONE, datafriend_bool(true)) &&
              datafriend_edit_apply(db, &e) == DF_OK && datafriend_view_size(v) == 7 &&
              has_value(v, 9, DF_ATTR_TITLE, LIT("other")) &&
              has_value(snapshot, 8, DF_ATTR_TITLE, LIT("revised")),
          "retarget preserves siblings and snapshot");
  datafriend_view_release(snapshot);
  datafriend_test_commit_failure(db);
  REQUIRE(datafriend_unset(&e, 1, DF_ATTR_ID) && datafriend_edit_apply(db, &e) == DF_ERROR &&
              has_value(v, 9, DF_ATTR_TITLE, LIT("other")),
          "pull rollback");
  REQUIRE(datafriend_set(&e, 1, DF_ATTR_ID, datafriend_int(9)) &&
              datafriend_edit_apply(db, &e) == DF_OK && datafriend_view_size(v) == 6,
          "non-reference prunes descendants only");
  REQUIRE(datafriend_unset(&e, 1, DF_ATTR_OWNER) && datafriend_edit_apply(db, &e) == DF_OK &&
              datafriend_view_size(v) == 2, "remove parent");
  DatafriendMatch path[] = {{datafriend_entity(2), DF_ATTR_OWNER, datafriend_var(0), false},
                     {datafriend_var(0), DF_ATTR_TITLE, datafriend_var(1), DF_PULL}};
  DatafriendWatch *details = datafriend_watch_query(db, (DatafriendQuerySpec){path, 2, false}, (DatafriendClosure){0});
  REQUIRE(details && !datafriend_view_size(details->result), "all pulled fields initially absent");
  REQUIRE(datafriend_set(&e, 42, DF_ATTR_TITLE, raw(LIT("owner"))) &&
              datafriend_edit_apply(db, &e) == DF_OK &&
              has_value(details->result, 42, DF_ATTR_TITLE, LIT("owner")),
          "required value binds the pull subject");
  REQUIRE(datafriend_set(&e, 2, DF_ATTR_OWNER, datafriend_entity(9)) &&
              datafriend_edit_apply(db, &e) == DF_OK && datafriend_view_size(details->result) == 1 &&
              has_value(details->result, 9, DF_ATTR_TITLE, LIT("other")),
          "unprojected join retargets pulls");
  datafriend_watch_remove(db, &details);
  REQUIRE(datafriend_set(&e, 2, DF_ATTR_OWNER, datafriend_entity(42)) && datafriend_edit_apply(db, &e) == DF_OK,
          "restore member");
  datafriend_watch_remove(db, &w);

  DatafriendMatch local[] = {{datafriend_var(0), DF_ATTR_OWNER, datafriend_entity(42), true},
                      {datafriend_var(0), DF_ATTR_X, datafriend_var(1), DF_PULL}};
  spec = (DatafriendQuerySpec){local, 2, false};
  w = datafriend_watch_query(db, spec, (DatafriendClosure){0});
  local[1].project = true;
  DatafriendWatch *required = datafriend_watch_query(db, spec, (DatafriendClosure){0});
  REQUIRE(w && required && datafriend_view_size(w->result) == 1 && !datafriend_view_size(required->result),
          "pull and required projections have distinct plans");
  REQUIRE(datafriend_set(&e, 2, DF_ATTR_X, datafriend_int(4)) && datafriend_edit_apply(db, &e) == DF_OK &&
              datafriend_view_size(w->result) == 2 && datafriend_view_size(required->result) == 2 &&
              datafriend_unset(&e, 2, DF_ATTR_X) && datafriend_edit_apply(db, &e) == DF_OK &&
              datafriend_view_size(w->result) == 1 && !datafriend_view_size(required->result),
          "local pull insertion and removal");
  datafriend_watch_remove(db, &required);
  datafriend_watch_remove(db, &w);
  local[1].project = DF_PULL;
  local[1].value = datafriend_var(0);
  REQUIRE(!datafriend_query_once(db, spec), "pull cannot constrain a required binding");
  local[1].entity = datafriend_var(2);
  local[1].value = datafriend_var(1);
  REQUIRE(!datafriend_query_once(db, spec), "unbound pull subject");
  local[1].entity = datafriend_var(1);
  REQUIRE(!datafriend_query_once(db, spec), "cyclic pull");
  datafriend_edit_free(&e);
  close_namespace(db);
}

void work_and_churn(void) {
  char *d = directory();
  DatafriendDatabase *db = open_namespace(d);
  DatafriendEdit edit = {0};
  for (uint32_t id = 0; id < 1000; ++id) {
    REQUIRE(datafriend_set(&edit, id, DF_ATTR_KIND, raw(LIT("task"))) &&
                datafriend_set(&edit, id, DF_ATTR_TITLE, raw(LIT("title"))) &&
                datafriend_set(&edit, id, DF_ATTR_DONE, raw(LIT("false"))) &&
                datafriend_set(&edit, id, DF_ATTR_ID, raw(decimal(id))) &&
                datafriend_set(&edit, id, DF_ATTR_ORDER, raw(decimal(id))) &&
                datafriend_set(&edit, id, DF_ATTR_OWNER, datafriend_entity(10000 + id % 10)),
            "work seed");
  }
  for (uint32_t id = 10000; id < 10010; ++id)
    REQUIRE(datafriend_set(&edit, id, DF_ATTR_REGION, raw(LIT("common"))), "region seed");
  REQUIRE(datafriend_edit_apply(db, &edit) == DF_OK, "work commit");
  DatafriendMatch q[] = {{datafriend_var(0), DF_ATTR_KIND, raw(LIT("task")), true},
                  {datafriend_var(0), DF_ATTR_TITLE, datafriend_var(1), true},
                  {datafriend_var(0), DF_ATTR_DONE, datafriend_var(2), true},
                  {datafriend_var(0), DF_ATTR_ID, datafriend_var(3), true},
                  {datafriend_var(0), DF_ATTR_ORDER, datafriend_var(4), true}};
  unsigned calls = 0, aliases = 0;
  DatafriendWatch *first =
               datafriend_watch_query(db, (DatafriendQuerySpec){q, 5, false}, (DatafriendClosure){notified, &calls}),
           *alias =
               datafriend_watch_query(db, (DatafriendQuerySpec){q, 5, false}, (DatafriendClosure){notified, &aliases});
  REQUIRE(first && alias, "work watches");
  void *unchanged = datafriend_view_box(first->result, pair_key(999, DF_ATTR_TITLE));
  REQUIRE(datafriend_set(&edit, 0, DF_ATTR_DONE, raw(LIT("true"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "incremental edit");
  REQUIRE(calls == 2 && aliases == 2 && datafriend_recomputed(db) == 1 &&
              datafriend_view_size(first->result) == 5000 &&
              datafriend_view_box(first->result, pair_key(999, DF_ATTR_TITLE)) == unchanged,
          "incremental work/sharing");
  DatafriendMatch selective[] = {{datafriend_var(0), DF_ATTR_TITLE, datafriend_var(2), true},
                          {datafriend_var(0), DF_ATTR_OWNER, datafriend_var(1), false},
                          {datafriend_var(1), DF_ATTR_REGION, raw(LIT("rare")), false}};
  DatafriendWatch *select = datafriend_watch_query(db, (DatafriendQuerySpec){selective, 3, false}, (DatafriendClosure){0});
  REQUIRE(select, "selective watch");
  REQUIRE(datafriend_set(&edit, 10000, DF_ATTR_REGION, raw(LIT("rare"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_view_size(select->result) == 100,
          "selective join");
  REQUIRE(datafriend_set(&edit, 10000, DF_ATTR_REGION, raw(LIT("common"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && !datafriend_view_size(select->result),
          "empty planner anchor");
  datafriend_edit_free(&edit);
  close_namespace(db);
  char *churn = directory();
  db = open_namespace(churn);
  DatafriendWatch *all = datafriend_watch_query(db, (DatafriendQuerySpec){NULL, 0, true}, (DatafriendClosure){0});
  REQUIRE(all, "churn watch");
  facts expected = {0};
  generator gen = seeded(123);
  for (unsigned step = 0; step < 500; step++) {
    uint32_t id = draw(&gen) % 60;
    uint32_t a = draw(&gen) % 2 ? DF_ATTR_TITLE : DF_ATTR_DONE;
    if (draw(&gen) % 3 == 0) {
      size_t i = find(&expected, id, a);
      if (i != expected.n) {
        REQUIRE(datafriend_edit_retract(&edit, id, a, raw(expected.items[i].value)), "churn retract");
        erase(&expected, id, a);
      }
    } else {
      bytes value = decimal(draw(&gen) % 8);
      REQUIRE(datafriend_set(&edit, id, a, raw(value)), "churn set");
      assign(&expected, id, a, value);
    }
    REQUIRE(datafriend_edit_apply(db, &edit) == DF_OK && same(contents(all->result), expected),
            "mutable churn/reference");
  }
  datafriend_edit_free(&edit);
  close_namespace(db);
}

void storage_and_failures(void) {
  char *d = directory(), *other = directory();
  DatafriendDatabase *db = open_namespace(d), *replica = open_namespace(other);
  DatafriendEdit edit = {0};
  DatafriendWatch *all = datafriend_watch_query(db, (DatafriendQuerySpec){NULL, 0, true}, (DatafriendClosure){0}),
           *remote = datafriend_watch_query(replica, (DatafriendQuerySpec){NULL, 0, true}, (DatafriendClosure){0});
  REQUIRE(all && remote, "storage watches");
  uint64_t title = pair_key(7, DF_ATTR_TITLE), done = pair_key(7, DF_ATTR_DONE);
  REQUIRE(datafriend_set(&edit, 7, DF_ATTR_TITLE, raw(LIT("first"))) &&
              datafriend_set(&edit, 7, DF_ATTR_DONE, raw(LIT("false"))) &&
              datafriend_set(&edit, UINT32_MAX, DF_ATTR_TITLE, raw(LIT("last"))) &&
              datafriend_set(&edit, 0, DF_ATTR_BLOB, raw(LIT(""))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "storage seed");
  records exported = export_records(db);
  uint64_t blob = pair_key(0, DF_ATTR_BLOB);
  REQUIRE(exported.n == 4 && equal(value_for(exported, title), fact_record(title, LIT("first"))) &&
              equal(value_for(exported, blob), fact_record(blob, LIT(""))),
          "fact encoding/empty");
  REQUIRE(only(import_records(replica, exported, 13, false), remote->id) &&
              same_records(export_records(replica), exported),
          "fact import");
  records before = export_records(replica);
  record bad[] = {{title, fact_record(title, LIT("bad")), false},
                  {done, corrupt(value_for(exported, done)), false}};
  import_records(replica, (records){bad, 2}, 13, true);
  REQUIRE(same_records(export_records(replica), before), "corrupt import atomicity");
  bad[1] = (record){pair_key(9, 0), fact_record(pair_key(9, 0), LIT("bad")), false};
  import_records(replica, (records){bad, 2}, 13, true);
  REQUIRE(same_records(export_records(replica), before), "unknown attribute atomicity");
  import_records(replica, (records){&(record){.key = done, .deleted = true}, 1}, 13, false);
  REQUIRE(absent(remote->result, 7, DF_ATTR_DONE) &&
              has_value(remote->result, 7, DF_ATTR_TITLE, LIT("first")),
          "fact deletion scope");
  records entities = export_op(db, 6);
  import_records(replica, entities, 7, false);
  REQUIRE(same_records(export_records(replica), exported), "entity import/export");
  record invalid = {7, corrupt(value_for(entities, 7)), false};
  import_records(replica, (records){&invalid, 1}, 7, true);
  REQUIRE(same_records(export_records(replica), exported), "corrupt entity");
  import_records(db, (records){&(record){.key = 7, .deleted = true}, 1}, 7, false);
  REQUIRE(absent(all->result, 7, DF_ATTR_TITLE) && absent(all->result, 7, DF_ATTR_DONE),
          "entity prefix deletion");
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("first"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "retract seed");
  REQUIRE(datafriend_edit_retract(&edit, 1, DF_ATTR_TITLE, raw(LIT("first"))) &&
              datafriend_edit_retract(&edit, 1, DF_ATTR_TITLE, raw(LIT("first"))) &&
              datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("third"))) &&
              datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("final"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK &&
              has_value(all->result, 1, DF_ATTR_TITLE, LIT("final")),
          "retractions before additions/last wins");
  bytes wide = filled(4096);
  for (unsigned i = 0; i < 32; ++i)
    REQUIRE(datafriend_set(&edit, 8, field(i), raw(wide)), "wide entity");
  REQUIRE(datafriend_edit_apply(db, &edit) == DF_OK &&
              datafriend_set(&edit, 8, attr("field0"), raw(LIT("small"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && has_value(all->result, 8, attr("field1"), wide),
          "wide entity edit");
  exported = export_records(db);
  REQUIRE(datafriend_database_flush(db) == DF_OK, "storage flush");
  close_namespace(db);
  close_namespace(replica);
  datafriend_edit_free(&edit);
  db = open_namespace(d);
  REQUIRE(same_records(export_records(db), exported), "fact reopen");
  close_namespace(db);
  MDB_env *env;
  MDB_txn *tx;
  MDB_dbi facts_db;
  REQUIRE(!mdb_env_create(&env) && !mdb_env_set_maxdbs(env, 2) && !mdb_env_open(env, d, 0, 0600),
          "physical env");
  REQUIRE(!mdb_txn_begin(env, NULL, MDB_RDONLY, &tx) && !mdb_dbi_open(tx, "facts", 0, &facts_db),
          "physical txn");
  MDB_agg total;
  REQUIRE(!mdb_agg_totals(tx, facts_db, &total) && total.mv_agg_entries == exported.n,
          "physical count");
  uint8_t expected[8] = {0};
  for (size_t j = 0; j < exported.n; j++) {
    uint64_t key = exported.items[j].key;
    bytes value = exported.items[j].value;
    value = physical_record(scalar_id(key), littlebear_bytes_make(value.data + 8, value.size - 8));
    LittlebearBuffer encoded = {0};
    littlebear_write_id(&encoded, scalar_id(key));
    MDB_val k = {encoded.size, encoded.data}, v = {0};
    REQUIRE(!mdb_get(tx, facts_db, &k, &v) && equal(littlebear_bytes_make(v.mv_data, v.mv_size), value),
            "physical record");
    littlebear_buffer_free(&encoded);
    for (unsigned i = 0; i < 8; ++i)
      expected[i] ^= value.data[i];
  }
  REQUIRE(!memcmp(total.mv_agg_hashes, expected, 8), "physical XOR");
  mdb_txn_abort(tx);
#ifdef LB_MEMBER_IDS
  codec(env, "datafriend/4;xor64;ea32;fact-v1");
#else
  codec(env,
        "datafriend/"
        "3;xor64;ea32;fact-v1;6105b134821d2173f88730e7bb22129a95388014580dd34caf7ee8d7062ec667");
  mdb_env_close(env);
  db = open_namespace(d);
  REQUIRE(same_records(export_records(db), exported), "additive schema upgrade");
  close_namespace(db);
  REQUIRE(!mdb_env_create(&env) && !mdb_env_set_maxdbs(env, 2) && !mdb_env_open(env, d, 0, 0600),
          "codec env");
  codec(env,
        "datafriend/"
        "3;xor64;ea32;fact-v1;c38a3ce80a9e1f45bceb40cdb20f70059a0d871b6b95c41c7ebe84fbfcf1ac19");
  mdb_env_close(env);
  db = open_namespace(d);
  REQUIRE(same_records(export_records(db), exported), "current iCare numeric codec upgrade");
  close_namespace(db);
  REQUIRE(!mdb_env_create(&env) && !mdb_env_set_maxdbs(env, 2) && !mdb_env_open(env, d, 0, 0600),
          "codec reopen");
  codec(env, "datafriend/2;xor64;ea32;boxed;entity-v1");
#endif
  mdb_env_close(env);
  DatafriendOptions options = {d, "default", DF_BUFFERED, 0};
  DatafriendBuffer error = {0};
  REQUIRE(!datafriend_database_open_standalone(&options, &error) &&
              equal(littlebear_bytes_make(error.data, error.size), LIT("incompatible Datafriend codec")),
          "incompatible format");
  datafriend_free(error.data);
  char *full = directory();
  db = open_options(full, DF_BUFFERED, 1 << 20, "default", false);
  all = datafriend_watch_query(db, (DatafriendQuerySpec){NULL, 0, true}, (DatafriendClosure){0});
  REQUIRE(all, "map watch");
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_A, raw(LIT("original"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "map seed");
  uint64_t revision = datafriend_revision(db);
  bytes large = filled(32000);
  for (uint32_t i = 1; i < 80; ++i)
    REQUIRE(datafriend_set(&edit, i, DF_ATTR_A, raw(large)), "map full fixture");
  REQUIRE(datafriend_edit_apply(db, &edit) == DF_ERROR && datafriend_revision(db) == revision &&
              datafriend_view_size(all->result) == 1 &&
              has_value(all->result, 1, DF_ATTR_A, LIT("original")),
          "map full rollback");
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_A, raw(LIT("after"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK &&
              has_value(all->result, 1, DF_ATTR_A, LIT("after")),
          "writer after map full");
  datafriend_edit_free(&edit);
  close_namespace(db);
}
void identity_and_persistence(void) {
  REQUIRE(pair_key(UINT32_MAX, UINT32_MAX) == UINT64_MAX && pair_key(1, 2) != pair_key(2, 1),
          "packed keys");
  char *d = directory();
  DatafriendDatabase *db = open_options(d, DF_ASYNC, 1 << 24, "icare", false);
  DatafriendEdit edit = {0};
  REQUIRE(datafriend_edit_create_entity(&edit, db) == 1 && datafriend_edit_create_entity(&edit, db) == 2 &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "ID reservations");
  DatafriendWatch *all = datafriend_watch_query(db, (DatafriendQuerySpec){NULL, 0, true}, (DatafriendClosure){0});
  REQUIRE(all, "identity watch");
  DatafriendView *retained = all->result;
  datafriend_view_retain(retained);
  REQUIRE(datafriend_set(&edit, 3, DF_ATTR_TITLE, raw(LIT("value"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "explicit ID");
  void *box = datafriend_view_box(retained, pair_key(3, DF_ATTR_TITLE));
  REQUIRE(box, "box");
  datafriend_box_keep(box);
  REQUIRE(datafriend_edit_create_entity(&edit, db) == 4 && datafriend_edit_apply(db, &edit) == DF_OK,
          "explicit IDs advance counter");
  REQUIRE(datafriend_edit_delete(&edit, 3) && datafriend_edit_apply(db, &edit) == DF_OK && !datafriend_view_size(retained),
          "deletion");
  const uint8_t *bytes;
  size_t size;
  uint64_t hash;
  datafriend_box_value(box, &bytes, &size, &hash);
  REQUIRE(equal(littlebear_bytes_make(bytes, size), LIT("value")), "retained box after delete");
  REQUIRE(datafriend_database_flush(db) == DF_OK && datafriend_test_flush_attempts(db) > 0, "async worker");
  datafriend_test_flush_failure(db, 1);
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("two"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_database_flush(db) == DF_ERROR,
          "flush failure");
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("rejected"))) &&
              datafriend_edit_apply(db, &edit) == DF_ERROR &&
              has_value(retained, 1, DF_ATTR_TITLE, LIT("two")),
          "flush error visible to writer");
  datafriend_test_flush_failure(db, 0);
  REQUIRE(datafriend_database_flush(db) == DF_OK, "flush recovery");
  record title = {DF_ATTR_TITLE, LIT("imported"), false};
  record imported = {6, entity_record(6, (records){&title, 1}), false};
  import_records(db, (records){&imported, 1}, 7, false);
  close_namespace(db);
  REQUIRE(has_value(retained, 6, DF_ATTR_TITLE, LIT("imported")), "view outlives namespace");
  datafriend_box_value(box, &bytes, &size, &hash);
  REQUIRE(equal(littlebear_bytes_make(bytes, size), LIT("value")), "box outlives namespace");
  datafriend_box_drop(box);
  datafriend_view_release(retained);
  DatafriendOptions options = {d, "wrong", DF_BUFFERED, 1 << 24};
  DatafriendBuffer error = {0};
  REQUIRE(!datafriend_database_open_standalone(&options, &error), "wrong namespace accepted");
  datafriend_free(error.data);
  db = open_options(d, DF_ASYNC, 1 << 24, "icare", false);
  REQUIRE(datafriend_edit_create_entity(&edit, db) == 7 && datafriend_edit_apply(db, &edit) == DF_OK,
          "allocator/import persisted");
  DatafriendValue value = {0};
  REQUIRE(datafriend_get(db, 1, DF_ATTR_TITLE, &value) == DF_OK &&
              equal(wire_bytes(value), LIT("two")),
          "async edit persisted");
  REQUIRE(datafriend_set(&edit, UINT32_MAX, DF_ATTR_TITLE, raw(LIT("last"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "max ID");
  REQUIRE(datafriend_edit_create_entity(&edit, db) == 0 && datafriend_edit_apply(db, &edit) == DF_ERROR,
          "counter exhaustion");
  REQUIRE(datafriend_edit_delete(&edit, UINT32_MAX) && datafriend_edit_apply(db, &edit) == DF_OK, "delete max");
  close_namespace(db);
  db = open_options(d, DF_ASYNC, 1 << 24, "icare", false);
  REQUIRE(datafriend_edit_create_entity(&edit, db) == 0 && datafriend_edit_apply(db, &edit) == DF_ERROR,
          "exhaustion persisted");
  datafriend_edit_free(&edit);
  close_namespace(db);
}
void direct_reads(void) {
  char *d = directory();
  DatafriendDatabase *db = open_namespace(d);
  DatafriendEdit edit = {0};
  DatafriendWatch *all = datafriend_watch_query(db, (DatafriendQuerySpec){NULL, 0, true}, (DatafriendClosure){0});
  REQUIRE(all, "read watch");
  DatafriendView *result = all->result;
  for (uint32_t id = 1; id <= 3; id++)
    REQUIRE(datafriend_set(&edit, id, DF_ATTR_ORDER, datafriend_int(id == 2 ? -9 : 7)), "order seed");
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_PART, datafriend_int(1)) &&
              datafriend_set(&edit, 2, DF_ATTR_PART, datafriend_int(0)) &&
              datafriend_set(&edit, 3, DF_ATTR_PART, datafriend_int(0)) &&
              datafriend_set(&edit, 1, DF_ATTR_BLOB, datafriend_encoded("a\0b", 3)) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "read seed");
  DatafriendBuffer out = {0};
  REQUIRE(!datafriend_result_attributes(result, 1, &out), "attributes");
  LittlebearReader r = {littlebear_bytes_make(out.data, out.size), false};
  keyset names = {{DF_ATTR_BLOB, DF_ATTR_ORDER, DF_ATTR_PART}, 3};
  verify_keys(&r, &names);
  REQUIRE(littlebear_reader_end(&r), "attribute enumeration");
  datafriend_free(out.data);
  REQUIRE(!datafriend_result_attributes(result, 99, &out) && out.size == 4 &&
              !memcmp(out.data, "\0\0\0\0", 4),
          "absent attributes");
  datafriend_free(out.data);
  DatafriendEntities ids = {0};
  ordered(result, &ids, DF_ATTR_ORDER, DF_ATTR_PART, (uint32_t[]){2, 3, 1}, 3);
  DatafriendValue borrowed = {0};
  REQUIRE(datafriend_view_get(result, 1, DF_ATTR_BLOB, &borrowed) == DF_OK && datafriend_borrow_encoded(borrowed).size == 3,
          "borrowed value");
  REQUIRE(!datafriend_result_value(result, 1, DF_ATTR_BLOB, &out) && out.data == datafriend_borrow_encoded(borrowed).data,
          "borrowed bytes copied");
  uint8_t kept[3];
  memcpy(kept, out.data, 3);
  REQUIRE(datafriend_result_find(result, DF_ATTR_BLOB, out.data, out.size) == 1 &&
              datafriend_result_count_value(result, DF_ATTR_BLOB, out.data, out.size) == 1,
          "find/count");
  REQUIRE(datafriend_result_value(result, 99, DF_ATTR_BLOB, &out) == 1 && !out.data, "absent value");
  REQUIRE(datafriend_set(&edit, 0, DF_ATTR_KIND, raw(LIT("other"))) &&
              datafriend_set(&edit, 4, DF_ATTR_ORDER, datafriend_int(INT64_MAX)) &&
              datafriend_set(&edit, 5, DF_ATTR_ORDER, datafriend_int(INT64_MIN)) &&
              datafriend_set(&edit, 6, DF_ATTR_ORDER, datafriend_int(7)) &&
              datafriend_set(&edit, 7, DF_ATTR_KIND, raw(LIT("other"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK,
          "extreme sort fixture");
  ordered(result, &ids, DF_ATTR_ORDER, 0, (uint32_t[]){5, 2, 1, 3, 6, 4, 0, 7}, 8);
  ordered(result, &ids, DF_ATTR_ORDER, DF_ATTR_PART, (uint32_t[]){5, 2, 3, 1, 6, 4, 0, 7}, 8);
  ordered(result, &ids, 0, 0, (uint32_t[]){0, 1, 2, 3, 4, 5, 6, 7}, 8);
  REQUIRE(datafriend_edit_retract(&edit, 1, DF_ATTR_ORDER, datafriend_int(7)) && datafriend_edit_apply(db, &edit) == DF_OK,
          "remove order");
  ordered(result, &ids, DF_ATTR_ORDER, 0, (uint32_t[]){5, 2, 3, 6, 4, 0, 1, 7}, 8);
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_BLOB, raw(LIT("replacement"))) &&
              datafriend_set(&edit, 2, DF_ATTR_ORDER, raw(LIT("invalid"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && !memcmp(kept, "a\0b", 3),
          "owned copy lifetime");
  REQUIRE(datafriend_view_entities(result, DF_ATTR_ORDER, 0, &ids) == DF_ERROR, "invalid sort accepted");
  void *poisoned = datafriend_view_empty(NULL, 0);
  REQUIRE(poisoned, "empty view");
  datafriend_test_poison_view(poisoned);
  REQUIRE(datafriend_result_value(poisoned, 1, DF_ATTR_BLOB, &out) == -1, "poisoned value");
  REQUIRE(datafriend_result_entities(poisoned, 0, 0, &out) == 1, "poisoned enumeration");
  datafriend_free(out.data);
  REQUIRE(datafriend_result_attributes(poisoned, 1, &out) == 1, "poisoned attributes");
  datafriend_free(out.data);
  datafriend_result_release(poisoned);
  datafriend_entities_free(&ids);
  datafriend_edit_free(&edit);
  close_namespace(db);
}
void repeated_projection(void) {
  char *d = directory();
  DatafriendDatabase *db = open_namespace(d);
  DatafriendEdit edit = {0};
  // The wire API permits repeated projection indices. Multiple join witnesses
  // and repeated projections must still produce a set of facts.
  LittlebearBuffer w = request(1);
  littlebear_u8(&w, 0);
  littlebear_u32(&w, 2);
  littlebear_u8(&w, 1);
  littlebear_u8(&w, 0);
  littlebear_u32(&w, attr("title"));
  littlebear_u8(&w, 1);
  littlebear_u8(&w, 1);
  littlebear_u8(&w, 1);
  littlebear_u8(&w, 2);
  littlebear_u32(&w, attr("group"));
  littlebear_u8(&w, 0);
  littlebear_blob(&w, LIT("g"));
  littlebear_u32(&w, 2);
  littlebear_u32(&w, 0);
  littlebear_u32(&w, 0);
  bytes payload = call(db, &w);
  LittlebearReader r = {payload, false};
  uint64_t id = littlebear_read_u64(&r);
  DatafriendBuffer error = {0};
  DatafriendView *view = datafriend_result(db, id, &error);
  REQUIRE(view, "repeated projection view");
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("old"))) &&
              datafriend_set(&edit, 2, DF_ATTR_GROUP, raw(LIT("g"))) &&
              datafriend_set(&edit, 3, DF_ATTR_GROUP, raw(LIT("g"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_view_size(view) == 1,
          "duplicate facts from witnesses");
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("new"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_view_size(view) == 1 &&
              has_value(view, 1, DF_ATTR_TITLE, LIT("new")),
          "duplicate replacement");
  REQUIRE(datafriend_unset(&edit, 2, DF_ATTR_GROUP) && datafriend_edit_apply(db, &edit) == DF_OK &&
              datafriend_view_size(view) == 1,
          "fewer witnesses");
  REQUIRE(datafriend_unset(&edit, 3, DF_ATTR_GROUP) && datafriend_edit_apply(db, &edit) == DF_OK &&
              !datafriend_view_size(view),
          "last witness");
  REQUIRE(datafriend_set(&edit, 2, DF_ATTR_GROUP, raw(LIT("g"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_view_size(view) == 1,
          "witness reinsertion");
  w = request(4);
  littlebear_u64(&w, id);
  call(db, &w);
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("unsubscribed"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK && datafriend_recomputed(db) == 0 &&
              has_value(view, 1, DF_ATTR_TITLE, LIT("new")),
          "last unsubscribe retains view and removes dependencies");
  // A projection change must form a different group, while aliases share one.
  DatafriendMatch clauses[] = {{datafriend_var(0), DF_ATTR_TITLE, datafriend_var(1), true},
                        {datafriend_var(0), DF_ATTR_DONE, datafriend_var(2), false}};
  DatafriendWatch *title = datafriend_watch_query(db, (DatafriendQuerySpec){clauses, 2, false}, (DatafriendClosure){0});
  DatafriendWatch *alias = datafriend_watch_query(db, (DatafriendQuerySpec){clauses, 2, false}, (DatafriendClosure){0});
  clauses[0].project = false;
  clauses[1].project = true;
  DatafriendWatch *done = datafriend_watch_query(db, (DatafriendQuerySpec){clauses, 2, false}, (DatafriendClosure){0});
  REQUIRE(title && alias && done && datafriend_result_same(title->result, alias->result) &&
              !datafriend_result_same(title->result, done->result),
          "projection group identity");
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_DONE, raw(LIT("false"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK &&
              has_value(done->result, 1, DF_ATTR_DONE, LIT("false")) &&
              absent(done->result, 1, DF_ATTR_TITLE),
          "distinct projection");
  DatafriendView *kept = title->result;
  datafriend_view_retain(kept);
  datafriend_watch_remove(db, &title);
  datafriend_watch_remove(db, &alias);
  REQUIRE(datafriend_set(&edit, 1, DF_ATTR_TITLE, raw(LIT("later"))) &&
              datafriend_edit_apply(db, &edit) == DF_OK &&
              has_value(kept, 1, DF_ATTR_TITLE, LIT("unsubscribed")),
          "alias unsubscribe lifetime");
  datafriend_edit_free(&edit);
  close_namespace(db);
  REQUIRE(has_value(view, 1, DF_ATTR_TITLE, LIT("new")) && datafriend_view_size(kept) == 1,
          "unsubscribed views after close");
  datafriend_view_release(kept);
  datafriend_view_release(view);
}
void numeric_attributes(void) {
  char *d = directory(), *copy = directory();
  DatafriendDatabase *db = open_namespace(d), *replica = open_namespace(copy);
  const uint32_t flag = UINT32_C(0x80000001), rank = UINT32_MAX, link = UINT32_C(0x70000003);
  unsigned calls = 0;
  DatafriendMatch clauses[] = {{datafriend_var(0), flag, datafriend_bool(true), false},
                        {datafriend_var(0), rank, datafriend_var(1), true}};
  DatafriendWatch *watch =
      datafriend_watch_query(db, (DatafriendQuerySpec){clauses, 2, false}, (DatafriendClosure){notified, &calls});
  REQUIRE(watch && !datafriend_view_size(watch->result), "subscribe before unknown column exists");
  DatafriendWatch *all = datafriend_watch_query(db, (DatafriendQuerySpec){NULL, 0, true}, (DatafriendClosure){0});
  DatafriendEdit edit = {0};
  for (uint32_t i = 0; i < 128; ++i) {
    REQUIRE(datafriend_set(&edit, i, flag, datafriend_bool(true)) &&
                datafriend_set(&edit, i, rank, datafriend_int(128 - i)) &&
                datafriend_set(&edit, i, UINT32_C(0x90000000) + i, datafriend_string_z("opaque")),
            "sparse numeric batch");
  }
  REQUIRE(datafriend_edit_apply(db, &edit) == DF_OK && datafriend_view_size(watch->result) == 128,
          "unknown numeric predicate/projection");
  DatafriendEntities ids = {0};
  REQUIRE(datafriend_view_entities(watch->result, rank, 0, &ids) == DF_OK && ids.count == 128 &&
              ids.data[0] == 127,
          "sort by uint32 max attribute");
  datafriend_entities_free(&ids);
  unsigned previous_calls = calls;
  REQUIRE(datafriend_set(&edit, 0, flag, datafriend_bool(false)) && datafriend_edit_apply(db, &edit) == DF_OK &&
              calls == previous_calls + 1 && datafriend_view_size(watch->result) == 127,
          "unknown predicate invalidation");
  REQUIRE(datafriend_set(&edit, 1, link, datafriend_entity(2)) && datafriend_edit_apply(db, &edit) == DF_OK,
          "unknown reference attribute");
  DatafriendMatch joined[] = {{datafriend_entity(1), link, datafriend_var(0), false}, {datafriend_var(0), rank, datafriend_var(1), true}};
  DatafriendWatch *join = datafriend_watch_query(db, (DatafriendQuerySpec){joined, 2, false}, (DatafriendClosure){0});
  REQUIRE(join && datafriend_view_size(join->result) == 1, "join through unknown attribute");
  records before = export_records(db);
  import_records(replica, export_op(db, 6), 7, false);
  REQUIRE(same_records(export_records(replica), before),
          "numeric entity codec preserves unknown IDs");
  import_records(replica, export_records(db), 13, false);
  REQUIRE(same_records(export_records(replica), before),
          "numeric fact import preserves unknown IDs");
  REQUIRE(datafriend_set(&edit, 999, UINT32_C(0x81234567), datafriend_bool(true)) &&
              datafriend_edit_delete(&edit, 999) && datafriend_edit_apply(db, &edit) == DF_OK,
          "delete attribute introduced in same batch");
  REQUIRE(same_records(export_records(db), before), "no pending unknown field survives delete");
  REQUIRE(datafriend_edit_delete(&edit, 1) && datafriend_edit_apply(db, &edit) == DF_OK &&
              !datafriend_view_size(join->result),
          "delete unknown indexed fields and update join");
  records deleted = export_records(db);
  datafriend_edit_free(&edit);
  datafriend_watch_remove(db, &join);
  datafriend_watch_remove(db, &watch);
  datafriend_watch_remove(db, &all);
  close_namespace(db);
  db = open_namespace(d);
  REQUIRE(same_records(export_records(db), deleted), "unknown numeric IDs survive reopen");
  close_namespace(db);
  close_namespace(replica);
}
void wire_api(void) {
  char *d = directory();
  DatafriendDatabase *db = open_namespace(d);
  DatafriendBuffer out = {0};
  REQUIRE(datafriend_api_version() == 2, "numeric binding ABI version");
  LittlebearBuffer w = request(1);
  littlebear_u8(&w, 1);
  littlebear_u32(&w, 0);
  littlebear_u32(&w, 0);
  REQUIRE(!datafriend_call(db, w.data, w.size, &out), "wire subscribe");
  LittlebearReader r = {littlebear_bytes_make(out.data, out.size), false};
  uint64_t id = littlebear_read_u64(&r);
  datafriend_free(out.data);
  for (size_t i = 0; i < w.size; ++i) {
    REQUIRE(datafriend_call(db, w.data, i, &out) == 1, "truncated subscription");
    datafriend_free(out.data);
  }
  littlebear_buffer_free(&w);
  w = request(9);
  littlebear_u64(&w, id);
  littlebear_u64(&w, 1);
  littlebear_u32(&w, attr("missing"));
  REQUIRE(!datafriend_call(db, w.data, w.size, &out) && out.size == 1 && !out.data[0], "absent pair");
  datafriend_free(out.data);
  for (size_t i = 0; i < w.size; ++i) {
    REQUIRE(datafriend_call(db, w.data, i, &out) == 1, "truncated lookup");
    datafriend_free(out.data);
  }
  littlebear_buffer_free(&w);
  void *view = datafriend_result(db, id, &out), *same_view = datafriend_result(db, id, &out);
  REQUIRE(view && same_view && datafriend_result_same(view, same_view), "wire shared result");
  datafriend_result_release(same_view);
  REQUIRE(!datafriend_result_changes(view, &out) && out.size == 10 && out.data[0] == 1, "initial reset");
  datafriend_free(out.data);
  REQUIRE(!datafriend_result_list(view, &out) && out.size == 4, "empty list");
  datafriend_free(out.data);
  // Wire IDs are 64-bit: reject overflow before narrowing into the native API.
  w = request(10);
  littlebear_u32(&w, 0);
  littlebear_u32(&w, 1);
  littlebear_u64(&w, (uint64_t)UINT32_MAX + 1);
  littlebear_u32(&w, attr("title"));
  littlebear_blob(&w, LIT("bad"));
  REQUIRE(datafriend_call(db, w.data, w.size, &out) == 1 && datafriend_view_size(view) == 0, "out-of-range entity");
  datafriend_free(out.data);
  littlebear_buffer_free(&w);
  // Multi-view edits retain their wire-level atomic transaction semantics.
  w = request(8);
  littlebear_u32(&w, 2);
  for (unsigned i = 0; i < 2; ++i) {
    littlebear_u64(&w, id);
    littlebear_u32(&w, 0);
    littlebear_u32(&w, 1);
    littlebear_u64(&w, i + 1);
    littlebear_u32(&w, attr("title"));
    littlebear_blob(&w, LIT("multi"));
  }
  uint64_t revision = datafriend_revision(db);
  REQUIRE(!datafriend_call(db, w.data, w.size, &out) && datafriend_revision(db) == revision + 1 &&
              datafriend_view_size(view) == 2,
          "multi-view atomic edit");
  datafriend_free(out.data);
  littlebear_buffer_free(&w);
  w = request(8);
  littlebear_u32(&w, 2);
  for (unsigned i = 0; i < 2; ++i) {
    littlebear_u64(&w, id);
    littlebear_u32(&w, 0);
    littlebear_u32(&w, 1);
    littlebear_u64(&w, i + 1);
    littlebear_u32(&w, attr("title"));
    littlebear_blob(&w, i ? filled(65535) : LIT("broken"));
  }
  REQUIRE(datafriend_call(db, w.data, w.size, &out) == 1 && has_value(view, 1, DF_ATTR_TITLE, LIT("multi")),
          "multi-view rollback");
  datafriend_free(out.data);
  littlebear_buffer_free(&w);
  w = request(11);
  REQUIRE(!datafriend_call(db, w.data, w.size, &out), "wire flush");
  datafriend_free(out.data);
  littlebear_buffer_free(&w);
  REQUIRE(!datafriend_close_checked(db, &out), "checked close");
  datafriend_free(out.data);
  REQUIRE(!datafriend_result_info(view, &out) && out.size == 8, "wire retained result");
  datafriend_free(out.data);
  datafriend_result_release(view);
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
