#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend/spaces.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); abort(); } } while (0)
#define SPEC(clauses) (df_query_spec){clauses, sizeof(clauses) / sizeof(*(clauses)), false}
enum { TAGS = 90, COLOR, TITLE, RELATED, SCORES, OTHER, DOC = 7, PERSONAL = 0, FAVORITE = 9, WORK = 10 };
static df_store *store;
static df_edit edit;
typedef struct { unsigned calls; bool membership; } events;
static void changed(void *ctx, df_view *v) {
  events *e = ctx;
  df_changes changes;
  CHECK(df_view_changes(v, &changes));
  ++e->calls;
  e->membership = changes.membership;
}
static void commit(void) {
  if (df_edit_apply(store, &edit) != DF_OK) {
    fprintf(stderr, "%s\n", df_store_error(store));
    abort();
  }
}
static void set(uint32_t id, uint32_t field, df_value v) {
  CHECK(df_edit_set(&edit, id, field, v));
}
static void pair(uint32_t id, uint32_t field, df_value a, df_value b) {
  df_owned_value value = df_union(a, b);
  set(id, field, df_borrow(&value));
  df_value_release(&value);
}
static void tags(uint32_t id, unsigned mask) {
  const uint32_t ids[] = {PERSONAL, FAVORITE, WORK, UINT32_MAX};
  df_owned_value v = df_value_retain(df_empty());
  for (unsigned i = 0; i < 4; ++i)
    if (mask & (1u << i)) {
      df_owned_value next = df_add(df_borrow(&v), df_entity(ids[i]));
      df_value_release(&v);
      v = next;
    }
  set(id, TAGS, df_borrow(&v));
  df_value_release(&v);
}
static df_value get(df_view *v, uint32_t id, uint32_t field) {
  df_value value;
  CHECK(df_view_get(v, id, field, &value) == DF_OK);
  return value;
}
static void expect(df_view *v, uint32_t id, unsigned mask) {
  df_value value;
  CHECK(df_view_get(v, id, TAGS, &value) == (mask ? DF_OK : DF_ABSENT));
  const uint32_t ids[] = {PERSONAL, FAVORITE, WORK, UINT32_MAX};
  size_t n = 0;
  for (unsigned i = 0; i < 4; ++i) {
    bool present = (mask & (1u << i)) != 0;
    CHECK(df_contains(value, df_entity(ids[i])) == present);
    n += present;
  }
  CHECK(df_value_count(value) == n);
}

static void red_tags(void) {
  df_match red[] = {{df_var(0), TAGS, df_var(1), true},
                    {df_var(1), COLOR, df_string_z("red"), false}};
  df_match full[] = {{df_var(0), TAGS, df_var(1), false}, red[1],
                     {df_var(0), TAGS, df_var(2), DF_PULL}};
  df_match personal[] = {{df_var(0), TAGS, df_entity(PERSONAL), true}};
  df_match work[] = {{df_var(0), TAGS, df_entity(WORK), true}};
  df_match title[] = {{df_var(0), TAGS, df_entity(PERSONAL), false},
                      {df_var(0), TITLE, df_var(1), true}};
  events r = {0}, p = {0}, f = {0}, t = {0};
  df_watch *filtered = df_watch_query(store, SPEC(red), (df_closure){changed, &r});
  df_watch *one = df_watch_query(store, SPEC(personal), (df_closure){changed, &p});
  df_watch *another = df_watch_query(store, SPEC(work), (df_closure){0});
  df_watch *names = df_watch_query(store, SPEC(title), (df_closure){changed, &t});
  CHECK(filtered && one && another && names && r.calls == 1 && p.calls == 1);
  const df_attribute field = {.id = TAGS, .type = df_reference, .cardinality = df_many};
  CHECK(df_declare_attribute(&edit, &field));
  tags(DOC, 7);
  set(PERSONAL, COLOR, df_string_z("red"));
  set(FAVORITE, COLOR, df_string_z("blue"));
  set(WORK, COLOR, df_string_z("red"));
  set(DOC, TITLE, df_string_z("First"));
  commit();
  CHECK(r.calls == 2 && r.membership && p.calls == 2 && t.calls == 2);
  expect(filtered->result, DOC, 5);
  expect(one->result, DOC, 1);
  expect(another->result, DOC, 4);
  CHECK(df_store_prefer_view(store, true) == DF_OK);
  df_view *aggregate = df_store_view(store);
  df_value value;
  CHECK(df_view_get(aggregate, DOC, TAGS, &value) == DF_UNKNOWN);
  CHECK(df_store_get(store, DOC, TAGS, &value) == DF_OK && df_value_count(value) == 3);
  df_watch *complete = df_watch_query(store, SPEC(full), (df_closure){changed, &f});
  CHECK(complete && f.calls == 1);
  expect(aggregate, DOC, 7);
  df_view *snapshot = df_query_once(store, SPEC(red));
  CHECK(snapshot);
  tags(DOC, 5);
  commit();
  CHECK(r.calls == 2 && p.calls == 2 && f.calls == 2 && !f.membership);
  expect(complete->result, DOC, 5);
  set(DOC, TITLE, df_string_z("Second"));
  commit();
  CHECK(t.calls == 3 && !strcmp(df_view_text_z(names->result, DOC, TITLE), "Second"));
  set(PERSONAL, COLOR, df_string_z("blue"));
  commit();
  CHECK(r.calls == 3 && !r.membership && f.calls == 2);
  expect(filtered->result, DOC, 4);
  expect(snapshot, DOC, 5);
  tags(DOC, 6);
  commit();
  CHECK(p.calls == 3 && p.membership && t.calls == 4 && !df_view_size(names->result));
  CHECK(r.calls == 3 && f.calls == 3);
  tags(DOC, 2);
  commit();
  CHECK(r.calls == 4 && r.membership && !df_view_size(filtered->result));
  CHECK(!df_view_size(complete->result) && !df_view_size(another->result));
  tags(DOC, 7);
  set(PERSONAL, COLOR, df_string_z("red"));
  commit();
  expect(filtered->result, DOC, 5);
  expect(complete->result, DOC, 7);
  CHECK(p.calls == 4 && t.calls == 5);
  df_watch_remove(store, &complete);
  CHECK(df_view_get(aggregate, DOC, TAGS, &value) == DF_UNKNOWN);
  df_watch_remove(store, &one);
  df_watch_remove(store, &another);
  df_watch_remove(store, &names);
  df_watch_remove(store, &filtered);
  df_view_release(snapshot);
  CHECK(df_store_prefer_view(store, false) == DF_OK);
}
static void paths(void) {
  df_match fixed[] = {{df_entity(DOC), TAGS, df_var(0), true},
                      {df_var(0), COLOR, df_string_z("red"), false}};
  df_match nested[] = {{df_var(2), TITLE, df_var(3), DF_PULL},
                       {df_var(1), RELATED, df_var(2), DF_PULL},
                       {df_entity(DOC), TAGS, df_var(1), DF_PULL},
                       {df_entity(DOC), TAGS, df_entity(PERSONAL), true}};
  df_match required[] = {{df_entity(DOC), TAGS, df_var(0), true},
                         {df_var(0), RELATED, df_var(1), true},
                         {df_var(1), TITLE, df_var(2), true}};
  df_watch *red = df_watch_query(store, SPEC(fixed), (df_closure){0});
  df_watch *all = df_watch_query(store, SPEC(nested), (df_closure){0});
  df_watch *join = df_watch_query(store, SPEC(required), (df_closure){0});
  CHECK(red && all && join);
  expect(red->result, DOC, 5);
  expect(all->result, DOC, 7);
  CHECK(!df_view_size(join->result));
  pair(PERSONAL, RELATED, df_entity(20), df_entity(21));
  set(WORK, RELATED, df_entity(22));
  set(20, TITLE, df_string_z("A"));
  set(22, TITLE, df_string_z("C"));
  commit();
  CHECK(!strcmp(df_view_text_z(all->result, 20, TITLE), "A"));
  CHECK(!strcmp(df_view_text_z(all->result, 22, TITLE), "C"));
  CHECK(!df_view_text_z(all->result, 21, TITLE));
  CHECK(df_value_count(get(all->result, PERSONAL, RELATED)) == 2);
  CHECK(df_equal_values(get(join->result, PERSONAL, RELATED), df_entity(20)));
  expect(join->result, DOC, 5);
  set(21, TITLE, df_string_z("B"));
  commit();
  CHECK(df_value_count(get(join->result, PERSONAL, RELATED)) == 2);
  CHECK(!strcmp(df_view_text_z(all->result, 21, TITLE), "B"));
  tags(DOC, 1);
  commit();
  expect(red->result, DOC, 1);
  CHECK(!df_view_text_z(all->result, 22, TITLE));
  CHECK(df_edit_unset(&edit, 20, TITLE));
  commit();
  expect(join->result, DOC, 1);
  CHECK(df_equal_values(get(join->result, PERSONAL, RELATED), df_entity(21)));
  tags(DOC, 7);
  df_test_commit_failure(store);
  CHECK(df_edit_apply(store, &edit) == DF_ERROR);
  expect(red->result, DOC, 1);
  tags(DOC, 7);
  commit();
  expect(red->result, DOC, 5);
  set(WORK, COLOR, df_string_z("blue"));
  commit();
  expect(red->result, DOC, 1);
  df_watch_remove(store, &red);
  df_watch_remove(store, &all);
  df_watch_remove(store, &join);
}
static void range_coverage(void) {
  set(DOC, SCORES, df_int(42));
  commit();
  df_match clauses[] = {{df_var(0), TAGS, df_entity(PERSONAL), true},
                        {df_var(0), SCORES, df_var(1), true}};
  df_watch *source = df_watch_query(store, SPEC(clauses), (df_closure){0});
  CHECK(source);
  df_index *order = df_order(source->result, SCORES);
  df_watch *window = df_watch_range(order, df_int(40), df_int(50), (df_closure){0});
  CHECK(window);
  df_watch_remove(store, &source);
  expect(window->result, DOC, 1);
  df_value value;
  CHECK(df_view_get(df_store_view(store), DOC, TAGS, &value) == DF_UNKNOWN);
  CHECK(df_view_get(df_store_view(store), DOC, SCORES, &value) == DF_OK);
  tags(DOC, 6);
  commit();
  CHECK(!df_view_size(window->result));
  tags(DOC, 7);
  commit();
  expect(window->result, DOC, 1);
  df_watch_remove(store, &window);
}
static void integers(void) {
  pair(DOC, SCORES, df_int(INT64_MIN), df_int(7));
  pair(DOC, OTHER, df_int(7), df_int(INT64_MAX));
  commit();
  df_match same[] = {{df_var(0), SCORES, df_var(1), true}, {df_var(0), OTHER, df_var(1), true}};
  df_match both[] = {{df_var(0), SCORES, df_int(INT64_MIN), true},
                     {df_var(0), SCORES, df_int(7), true}};
  df_watch *w = df_watch_query(store, SPEC(same), (df_closure){0});
  CHECK(w && df_equal_values(get(w->result, DOC, SCORES), df_int(7)));
  df_view *two = df_query_once(store, SPEC(both));
  CHECK(two && df_value_count(get(two, DOC, SCORES)) == 2);
  df_view_release(two);
  pair(DOC, OTHER, df_int(7), df_int(INT64_MIN));
  commit();
  CHECK(df_value_count(get(w->result, DOC, SCORES)) == 2);
  set(DOC, SCORES, df_int(INT64_MAX));
  commit();
  CHECK(!df_view_size(w->result));
  df_watch_remove(store, &w);
}
/* An independent four-bit model checks the live reverse index against all
 * document/tag pairs after mixed replacements, removals and predicate edits. */
static uint32_t random_word(void) {
  static uint32_t state = 0x41233979;
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}
static void model(void) {
  enum { COUNT = 24 };
  const uint32_t ids[] = {PERSONAL, FAVORITE, WORK, UINT32_MAX};
  unsigned masks[COUNT] = {0}, colors = 0;
  df_watch *probes[4];
  for (unsigned i = 0; i < 4; ++i) {
    df_match m = {df_var(0), TAGS, df_entity(ids[i]), true};
    probes[i] = df_watch_query(store, (df_query_spec){&m, 1, false}, (df_closure){0});
    CHECK(probes[i]);
  }
  df_match matches[] = {{df_var(1), COLOR, df_string_z("marked"), false},
                        {df_var(0), TAGS, df_var(1), true}};
  df_match pull[] = {matches[0], matches[1], {df_var(0), TAGS, df_var(2), DF_PULL}};
  df_watch *joined = df_watch_query(store, SPEC(matches), (df_closure){0});
  df_watch *whole = df_watch_query(store, SPEC(pull), (df_closure){0});
  CHECK(joined && whole);
  for (unsigned step = 0; step < 180; ++step) {
    for (unsigned j = 0; j < 3; ++j) {
      unsigned doc = random_word() % COUNT;
      masks[doc] = random_word() & 15;
      tags(100 + doc, masks[doc]);
    }
    unsigned color = random_word() % 4;
    colors ^= 1u << color;
    set(ids[color], COLOR, colors & (1u << color) ? df_string_z("marked") : df_empty());
    commit();
    for (unsigned j = 0; j < COUNT; ++j) {
      unsigned matched = colors & masks[j];
      expect(joined->result, 100 + j, matched);
      expect(whole->result, 100 + j, matched ? masks[j] : 0);
      for (unsigned k = 0; k < 4; ++k)
        expect(probes[k]->result, 100 + j, masks[j] & (1u << k));
    }
  }
  df_watch_remove(store, &joined);
  df_watch_remove(store, &whole);
  for (unsigned i = 0; i < 4; ++i) df_watch_remove(store, probes + i);
}
int main(void) {
  char path[] = "/tmp/df-members-XXXXXX";
  CHECK(mkdtemp(path));
  df_buffer error = {0};
  df_options options = {path, "members", DF_BUFFERED, 1 << 24};
  store = df_store_open_scoped(&options, &error);
  CHECK(store);
  red_tags();
  paths();
  range_coverage();
  integers();
  model();
  CHECK(df_store_close(store, &error) == DF_OK);
  store = df_store_open_scoped(&options, &error);
  df_match probe[] = {{df_var(0), TAGS, df_entity(WORK), true}};
  df_view *result = df_query_once(store, SPEC(probe));
  CHECK(result);
  expect(result, DOC, 4);
  df_view_release(result);
  df_edit_free(&edit);
  CHECK(df_store_close(store, &error) == DF_OK);
  char file[256];
  const char *names[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (unsigned i = 0; i < 3; ++i) {
    snprintf(file, sizeof file, "%s/%s", path, names[i]);
    unlink(file);
  }
  rmdir(path);
  puts("PASS member matching, projections, joins, pulls, routing and recovery");
  return 0;
}
