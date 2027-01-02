#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_db.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); abort(); } } while (0)
#define SPEC(a) (DatafriendQuerySpec){a, sizeof(a)/sizeof(*a), false}

enum { TITLE = 1, ACTIVE, PARENT, LINKS };
static const uint32_t attributes[] = {TITLE, ACTIVE, PARENT, LINKS};
static unsigned reads;
static int fail;
static char text[32];
static DatafriendOwnedValue links;

/* Reuse the same character buffer even for a nested read. */
static DatafriendStatus read_cell(const void *user, uint32_t row, uint32_t attribute, DatafriendValue *out) {
  CHECK(user == &reads && row < 4);
  ++reads;
  if (fail == (int)attribute) return DF_ERROR;
  if (fail < 0) { *out = datafriend_var(3); return DF_OK; }
  snprintf(text, sizeof text, "row %u", row);
  if (attribute == TITLE) *out = datafriend_string_z(text);
  else if (attribute == ACTIVE) *out = datafriend_bool(row % 2 == 0);
  else if (attribute == PARENT && row) *out = datafriend_entity(row - 1);
  else if (attribute == LINKS && !row) *out = datafriend_borrow(&links);
  else return DF_ABSENT;
  return DF_OK;
}

static DatafriendRelation rows = {&reads, 4, read_cell, attributes, 4};
static DatafriendDatabase *db;

static void compare(DatafriendQuerySpec spec) {
  DatafriendView *stored = datafriend_query_once(db, spec);
  DatafriendView *scan = datafriend_relation_query_once(rows, spec);
  CHECK(stored && scan && datafriend_view_size(stored) == datafriend_view_size(scan));
  for (uint32_t i = 0; i < 4; ++i) {
    for (uint32_t a = TITLE; a <= LINKS; ++a) {
      DatafriendValue x, y;
      DatafriendStatus status = datafriend_view_get(stored, i, a, &x);
      CHECK(status == datafriend_view_get(scan, i, a, &y));
      CHECK(status == DF_ABSENT || datafriend_equal_values(x, y));
    }
  }
  datafriend_view_release(stored);
  datafriend_view_release(scan);
}

int main(void) {
  char path[] = "/tmp/datafriend-relation-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendOptions opts = {path, "relation", DF_BUFFERED, 1 << 24};
  DatafriendBuffer error = {0};
  db = datafriend_database_open_standalone(&opts, &error);
  CHECK(db);
  links = datafriend_union(datafriend_entity(1), datafriend_entity(2));
  DatafriendEdit edit = {0};
  for (uint32_t i = 0; i < 4; ++i) {
    for (uint32_t a = TITLE; a <= LINKS; ++a) {
      DatafriendValue v;
      if (read_cell(&reads, i, a, &v) == DF_OK) CHECK(datafriend_set(&edit, i, a, v));
    }
  }
  CHECK(datafriend_edit_apply(db, &edit) == DF_OK);
  datafriend_edit_free(&edit);
  DatafriendValue x = datafriend_var(0), y = datafriend_var(1), z = datafriend_var(2);
  DatafriendMatch point[] = {{datafriend_entity(0), TITLE, x, true}};
  reads = 0;
  compare(SPEC(point));
  CHECK(reads == 1);
  point[0].entity = datafriend_entity(4);
  compare(SPEC(point));
  CHECK(reads == 1);
  DatafriendMatch filtered[] = {{x, ACTIVE, datafriend_bool(true), false}, {x, TITLE, y, true}};
  reads = 0;
  compare(SPEC(filtered));
  CHECK(reads == 6);
  DatafriendMatch joined[] = {{x, PARENT, y, true}, {y, TITLE, z, true}, {x, TITLE, datafriend_var(3), true}};
  compare(SPEC(joined));
  DatafriendMatch member[] = {{datafriend_entity(0), LINKS, x, true}, {x, ACTIVE, datafriend_bool(true), true}};
  compare(SPEC(member));
  DatafriendMatch pulls[] = {{z, TITLE, datafriend_var(3), DF_PULL}, {y, PARENT, z, DF_PULL},
                             {datafriend_entity(0), LINKS, y, DF_PULL}, {datafriend_entity(0), TITLE, x, true}};
  compare(SPEC(pulls));
  compare((DatafriendQuerySpec){.all = true});
  DatafriendRelation empty = rows;
  empty.count = 0;
  reads = 0;
  DatafriendView *view = datafriend_relation_query_once(empty, SPEC(joined));
  CHECK(view && !datafriend_view_size(view) && !reads);
  datafriend_view_release(view);
  fail = TITLE;
  CHECK(!datafriend_relation_query_once(rows, SPEC(filtered)));
  fail = PARENT;
  CHECK(!datafriend_relation_query_once(rows, SPEC(pulls)));
  CHECK(!datafriend_relation_query_once(rows, (DatafriendQuerySpec){.all = true}));
  CHECK(!datafriend_relation_query_once(rows, (DatafriendQuerySpec){0}));
  fail = -1;
  CHECK(!datafriend_relation_query_once(rows, SPEC(filtered)));
  fail = 0;
  DatafriendRelation plain = rows;
  plain.attributes = NULL;
  CHECK(!datafriend_relation_query_once(plain, (DatafriendQuerySpec){.all = true}));
  view = datafriend_relation_query_once(plain, SPEC(joined));
  CHECK(view && datafriend_view_size(view) == 7);
  datafriend_view_release(view);
  for (int i = 0; i < 64; ++i) {
    datafriend_test_allocation_failure(i);
    view = datafriend_relation_query_once(rows, SPEC(member));
    datafriend_test_allocation_failure(-1);
    if (!view) continue;
    CHECK(datafriend_view_size(view) == 2);
    datafriend_view_release(view);
  }
  view = datafriend_relation_query_once(rows, (DatafriendQuerySpec){.all = true});
  datafriend_value_release(&links);
  memset(text, 0, sizeof text);
  CHECK(view && !strcmp(datafriend_view_text_z(view, 0, TITLE), "row 0"));
  DatafriendValue set;
  CHECK(datafriend_view_get(view, 0, LINKS, &set) == DF_OK && datafriend_value_count(set) == 2);
  datafriend_view_release(view);
  CHECK(datafriend_database_close(db, &error) == DF_OK);
  const char *names[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (unsigned i = 0; i < 3; ++i) {
    char file[256];
    snprintf(file, sizeof file, "%s/%s", path, names[i]);
    unlink(file);
  }
  rmdir(path);
  puts("PASS read-only relation queries");
  return 0;
}
