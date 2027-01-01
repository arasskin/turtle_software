#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_spaces.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); abort(); } } while (0)
#define SPEC(clauses) (DatafriendQuerySpec){clauses, sizeof(clauses) / sizeof(*(clauses)), false}
enum { TAGS = 90, COLOR, TITLE, RELATED, SCORES, OTHER, DOC = 7, PERSONAL = 0, FAVORITE = 9, WORK = 10 };
static DatafriendDatabase *ns;
static DatafriendEdit edit;
typedef struct { unsigned calls; bool membership; } events;
static void changed(void *ctx, DatafriendView *v) {
  events *e = ctx;
  DatafriendChanges changes;
  CHECK(datafriend_view_changes(v, &changes));
  ++e->calls;
  e->membership = changes.membership;
}
static void commit(void) {
  if (datafriend_edit_apply(ns, &edit) != DF_OK) {
    fprintf(stderr, "%s\n", datafriend_database_error(ns));
    abort();
  }
}
static void set(uint32_t id, uint32_t field, DatafriendValue v) {
  CHECK(datafriend_set(&edit, id, field, v));
}
static void pair(uint32_t id, uint32_t field, DatafriendValue a, DatafriendValue b) {
  DatafriendOwnedValue value = datafriend_union(a, b);
  set(id, field, datafriend_borrow(&value));
  datafriend_value_release(&value);
}
static void tags(uint32_t id, unsigned mask) {
  const uint32_t ids[] = {PERSONAL, FAVORITE, WORK, UINT32_MAX};
  DatafriendOwnedValue v = datafriend_value_retain(datafriend_empty());
  for (unsigned i = 0; i < 4; ++i)
    if (mask & (1u << i)) {
      DatafriendOwnedValue next = datafriend_add(datafriend_borrow(&v), datafriend_entity(ids[i]));
      datafriend_value_release(&v);
      v = next;
    }
  set(id, TAGS, datafriend_borrow(&v));
  datafriend_value_release(&v);
}
static DatafriendValue get(DatafriendView *v, uint32_t id, uint32_t field) {
  DatafriendValue value;
  CHECK(datafriend_view_get(v, id, field, &value) == DF_OK);
  return value;
}
static void expect(DatafriendView *v, uint32_t id, unsigned mask) {
  DatafriendValue value;
  CHECK(datafriend_view_get(v, id, TAGS, &value) == (mask ? DF_OK : DF_ABSENT));
  const uint32_t ids[] = {PERSONAL, FAVORITE, WORK, UINT32_MAX};
  size_t n = 0;
  for (unsigned i = 0; i < 4; ++i) {
    bool present = (mask & (1u << i)) != 0;
    CHECK(datafriend_contains(value, datafriend_entity(ids[i])) == present);
    n += present;
  }
  CHECK(datafriend_value_count(value) == n);
}

static void red_tags(void) {
  DatafriendMatch red[] = {{datafriend_var(0), TAGS, datafriend_var(1), true},
                    {datafriend_var(1), COLOR, datafriend_string_z("red"), false}};
  DatafriendMatch full[] = {{datafriend_var(0), TAGS, datafriend_var(1), false}, red[1],
                     {datafriend_var(0), TAGS, datafriend_var(2), DF_PULL}};
  DatafriendMatch personal[] = {{datafriend_var(0), TAGS, datafriend_entity(PERSONAL), true}};
  DatafriendMatch work[] = {{datafriend_var(0), TAGS, datafriend_entity(WORK), true}};
  DatafriendMatch title[] = {{datafriend_var(0), TAGS, datafriend_entity(PERSONAL), false},
                      {datafriend_var(0), TITLE, datafriend_var(1), true}};
  events r = {0}, p = {0}, f = {0}, t = {0};
  DatafriendWatch *filtered = datafriend_watch_query(ns, SPEC(red), (DatafriendClosure){changed, &r});
  DatafriendWatch *one = datafriend_watch_query(ns, SPEC(personal), (DatafriendClosure){changed, &p});
  DatafriendWatch *another = datafriend_watch_query(ns, SPEC(work), (DatafriendClosure){0});
  DatafriendWatch *names = datafriend_watch_query(ns, SPEC(title), (DatafriendClosure){changed, &t});
  CHECK(filtered && one && another && names && r.calls == 1 && p.calls == 1);
  const DatafriendAttribute fields[] = {
      {.id = TAGS, .type = df_reference, .cardinality = df_many},
      {.id = COLOR, .type = df_text_value}, {.id = TITLE, .type = df_text_value},
      {.id = RELATED, .type = df_reference, .cardinality = df_many},
      {.id = SCORES, .type = df_integer_value, .cardinality = df_many},
      {.id = OTHER, .type = df_integer_value, .cardinality = df_many},
  };
  CHECK(datafriend_ensure_schema(&edit, ns, fields, sizeof fields / sizeof fields[0]));
  tags(DOC, 7);
  set(PERSONAL, COLOR, datafriend_string_z("red"));
  set(FAVORITE, COLOR, datafriend_string_z("blue"));
  set(WORK, COLOR, datafriend_string_z("red"));
  set(DOC, TITLE, datafriend_string_z("First"));
  commit();
  CHECK(r.calls == 2 && r.membership && p.calls == 2 && t.calls == 2);
  expect(filtered->result, DOC, 5);
  expect(one->result, DOC, 1);
  expect(another->result, DOC, 4);
  CHECK(datafriend_database_prefer_view(ns, true) == DF_OK);
  DatafriendView *aggregate = datafriend_database_view(ns);
  DatafriendValue value;
  CHECK(datafriend_view_get(aggregate, DOC, TAGS, &value) == DF_UNKNOWN);
  CHECK(datafriend_get(ns, DOC, TAGS, &value) == DF_OK && datafriend_value_count(value) == 3);
  DatafriendWatch *complete = datafriend_watch_query(ns, SPEC(full), (DatafriendClosure){changed, &f});
  CHECK(complete && f.calls == 1);
  expect(aggregate, DOC, 7);
  DatafriendView *snapshot = datafriend_query_once(ns, SPEC(red));
  CHECK(snapshot);
  tags(DOC, 5);
  commit();
  CHECK(r.calls == 2 && p.calls == 2 && f.calls == 2 && !f.membership);
  expect(complete->result, DOC, 5);
  set(DOC, TITLE, datafriend_string_z("Second"));
  commit();
  CHECK(t.calls == 3 && !strcmp(datafriend_view_text_z(names->result, DOC, TITLE), "Second"));
  set(PERSONAL, COLOR, datafriend_string_z("blue"));
  commit();
  CHECK(r.calls == 3 && !r.membership && f.calls == 2);
  expect(filtered->result, DOC, 4);
  expect(snapshot, DOC, 5);
  tags(DOC, 6);
  commit();
  CHECK(p.calls == 3 && p.membership && t.calls == 4 && !datafriend_view_size(names->result));
  CHECK(r.calls == 3 && f.calls == 3);
  tags(DOC, 2);
  commit();
  CHECK(r.calls == 4 && r.membership && !datafriend_view_size(filtered->result));
  CHECK(!datafriend_view_size(complete->result) && !datafriend_view_size(another->result));
  tags(DOC, 7);
  set(PERSONAL, COLOR, datafriend_string_z("red"));
  commit();
  expect(filtered->result, DOC, 5);
  expect(complete->result, DOC, 7);
  CHECK(p.calls == 4 && t.calls == 5);
  datafriend_watch_remove(ns, &complete);
  CHECK(datafriend_view_get(aggregate, DOC, TAGS, &value) == DF_UNKNOWN);
  datafriend_watch_remove(ns, &one);
  datafriend_watch_remove(ns, &another);
  datafriend_watch_remove(ns, &names);
  datafriend_watch_remove(ns, &filtered);
  datafriend_view_release(snapshot);
  CHECK(datafriend_database_prefer_view(ns, false) == DF_OK);
}
static void paths(void) {
  DatafriendMatch fixed[] = {{datafriend_entity(DOC), TAGS, datafriend_var(0), true},
                      {datafriend_var(0), COLOR, datafriend_string_z("red"), false}};
  DatafriendMatch nested[] = {{datafriend_var(2), TITLE, datafriend_var(3), DF_PULL},
                       {datafriend_var(1), RELATED, datafriend_var(2), DF_PULL},
                       {datafriend_entity(DOC), TAGS, datafriend_var(1), DF_PULL},
                       {datafriend_entity(DOC), TAGS, datafriend_entity(PERSONAL), true}};
  DatafriendMatch required[] = {{datafriend_entity(DOC), TAGS, datafriend_var(0), true},
                         {datafriend_var(0), RELATED, datafriend_var(1), true},
                         {datafriend_var(1), TITLE, datafriend_var(2), true}};
  DatafriendWatch *red = datafriend_watch_query(ns, SPEC(fixed), (DatafriendClosure){0});
  DatafriendWatch *all = datafriend_watch_query(ns, SPEC(nested), (DatafriendClosure){0});
  DatafriendWatch *join = datafriend_watch_query(ns, SPEC(required), (DatafriendClosure){0});
  CHECK(red && all && join);
  expect(red->result, DOC, 5);
  expect(all->result, DOC, 7);
  CHECK(!datafriend_view_size(join->result));
  pair(PERSONAL, RELATED, datafriend_entity(20), datafriend_entity(21));
  set(WORK, RELATED, datafriend_entity(22));
  set(20, TITLE, datafriend_string_z("A"));
  set(22, TITLE, datafriend_string_z("C"));
  commit();
  CHECK(!strcmp(datafriend_view_text_z(all->result, 20, TITLE), "A"));
  CHECK(!strcmp(datafriend_view_text_z(all->result, 22, TITLE), "C"));
  CHECK(!datafriend_view_text_z(all->result, 21, TITLE));
  CHECK(datafriend_value_count(get(all->result, PERSONAL, RELATED)) == 2);
  CHECK(datafriend_equal_values(get(join->result, PERSONAL, RELATED), datafriend_entity(20)));
  expect(join->result, DOC, 5);
  set(21, TITLE, datafriend_string_z("B"));
  commit();
  CHECK(datafriend_value_count(get(join->result, PERSONAL, RELATED)) == 2);
  CHECK(!strcmp(datafriend_view_text_z(all->result, 21, TITLE), "B"));
  tags(DOC, 1);
  commit();
  expect(red->result, DOC, 1);
  CHECK(!datafriend_view_text_z(all->result, 22, TITLE));
  CHECK(datafriend_unset(&edit, 20, TITLE));
  commit();
  expect(join->result, DOC, 1);
  CHECK(datafriend_equal_values(get(join->result, PERSONAL, RELATED), datafriend_entity(21)));
  tags(DOC, 7);
  datafriend_test_commit_failure(ns);
  CHECK(datafriend_edit_apply(ns, &edit) == DF_ERROR);
  expect(red->result, DOC, 1);
  tags(DOC, 7);
  commit();
  expect(red->result, DOC, 5);
  set(WORK, COLOR, datafriend_string_z("blue"));
  commit();
  expect(red->result, DOC, 1);
  datafriend_watch_remove(ns, &red);
  datafriend_watch_remove(ns, &all);
  datafriend_watch_remove(ns, &join);
}
static void range_coverage(void) {
  set(DOC, SCORES, datafriend_int(42));
  commit();
  DatafriendMatch clauses[] = {{datafriend_var(0), TAGS, datafriend_entity(PERSONAL), true},
                        {datafriend_var(0), SCORES, datafriend_var(1), true}};
  DatafriendWatch *source = datafriend_watch_query(ns, SPEC(clauses), (DatafriendClosure){0});
  CHECK(source);
  DatafriendIndex *order = datafriend_order(source->result, SCORES);
  DatafriendWatch *window = datafriend_watch_range(order, datafriend_int(40), datafriend_int(50), (DatafriendClosure){0});
  CHECK(window);
  datafriend_watch_remove(ns, &source);
  expect(window->result, DOC, 1);
  DatafriendValue value;
  CHECK(datafriend_view_get(datafriend_database_view(ns), DOC, TAGS, &value) == DF_UNKNOWN);
  CHECK(datafriend_view_get(datafriend_database_view(ns), DOC, SCORES, &value) == DF_OK);
  tags(DOC, 6);
  commit();
  CHECK(!datafriend_view_size(window->result));
  tags(DOC, 7);
  commit();
  expect(window->result, DOC, 1);
  datafriend_watch_remove(ns, &window);
}
static void integers(void) {
  pair(DOC, SCORES, datafriend_int(INT64_MIN), datafriend_int(7));
  pair(DOC, OTHER, datafriend_int(7), datafriend_int(INT64_MAX));
  commit();
  DatafriendMatch same[] = {{datafriend_var(0), SCORES, datafriend_var(1), true}, {datafriend_var(0), OTHER, datafriend_var(1), true}};
  DatafriendMatch both[] = {{datafriend_var(0), SCORES, datafriend_int(INT64_MIN), true},
                     {datafriend_var(0), SCORES, datafriend_int(7), true}};
  DatafriendWatch *w = datafriend_watch_query(ns, SPEC(same), (DatafriendClosure){0});
  CHECK(w && datafriend_equal_values(get(w->result, DOC, SCORES), datafriend_int(7)));
  DatafriendView *two = datafriend_query_once(ns, SPEC(both));
  CHECK(two && datafriend_value_count(get(two, DOC, SCORES)) == 2);
  datafriend_view_release(two);
  pair(DOC, OTHER, datafriend_int(7), datafriend_int(INT64_MIN));
  commit();
  CHECK(datafriend_value_count(get(w->result, DOC, SCORES)) == 2);
  set(DOC, SCORES, datafriend_int(INT64_MAX));
  commit();
  CHECK(!datafriend_view_size(w->result));
  datafriend_watch_remove(ns, &w);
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
  DatafriendWatch *probes[4];
  for (unsigned i = 0; i < 4; ++i) {
    DatafriendMatch m = {datafriend_var(0), TAGS, datafriend_entity(ids[i]), true};
    probes[i] = datafriend_watch_query(ns, (DatafriendQuerySpec){&m, 1, false}, (DatafriendClosure){0});
    CHECK(probes[i]);
  }
  DatafriendMatch matches[] = {{datafriend_var(1), COLOR, datafriend_string_z("marked"), false},
                        {datafriend_var(0), TAGS, datafriend_var(1), true}};
  DatafriendMatch pull[] = {matches[0], matches[1], {datafriend_var(0), TAGS, datafriend_var(2), DF_PULL}};
  DatafriendWatch *joined = datafriend_watch_query(ns, SPEC(matches), (DatafriendClosure){0});
  DatafriendWatch *whole = datafriend_watch_query(ns, SPEC(pull), (DatafriendClosure){0});
  CHECK(joined && whole);
  for (unsigned step = 0; step < 180; ++step) {
    for (unsigned j = 0; j < 3; ++j) {
      unsigned doc = random_word() % COUNT;
      masks[doc] = random_word() & 15;
      tags(100 + doc, masks[doc]);
    }
    unsigned color = random_word() % 4;
    colors ^= 1u << color;
    set(ids[color], COLOR, colors & (1u << color) ? datafriend_string_z("marked") : datafriend_empty());
    commit();
    for (unsigned j = 0; j < COUNT; ++j) {
      unsigned matched = colors & masks[j];
      expect(joined->result, 100 + j, matched);
      expect(whole->result, 100 + j, matched ? masks[j] : 0);
      for (unsigned k = 0; k < 4; ++k)
        expect(probes[k]->result, 100 + j, masks[j] & (1u << k));
    }
  }
  datafriend_watch_remove(ns, &joined);
  datafriend_watch_remove(ns, &whole);
  for (unsigned i = 0; i < 4; ++i) datafriend_watch_remove(ns, probes + i);
}
int main(void) {
  char path[] = "/tmp/df-members-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendBuffer error = {0};
  DatafriendOptions options = {path, "members", DF_BUFFERED, 1 << 24};
  ns = datafriend_database_open_scoped(&options, &error);
  CHECK(ns);
  red_tags();
  paths();
  range_coverage();
  integers();
  model();
  CHECK(datafriend_database_close(ns, &error) == DF_OK);
  ns = datafriend_database_open_scoped(&options, &error);
  DatafriendMatch probe[] = {{datafriend_var(0), TAGS, datafriend_entity(WORK), true}};
  DatafriendView *result = datafriend_query_once(ns, SPEC(probe));
  CHECK(result);
  expect(result, DOC, 4);
  datafriend_view_release(result);
  datafriend_edit_free(&edit);
  CHECK(datafriend_database_close(ns, &error) == DF_OK);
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
