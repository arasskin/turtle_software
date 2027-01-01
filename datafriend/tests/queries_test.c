#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_queries.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define CHECK(test)                                                                                \
  do {                                                                                             \
    if (!(test)) {                                                                                 \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #test);                                   \
      exit(1);                                                                                     \
    }                                                                                              \
  } while (0)

enum { Q = 101, OTHER = 102, FIELD = 10, BINDING = 11, ROW = 12, OWNER = 13 };
#define VALUE (DF_LOCAL | 2000u)
#define LINK (DF_LOCAL | 2001u)

static void put(DatafriendEdit *edit, unsigned id, unsigned attr, DatafriendValue value) {
  CHECK(datafriend_set(edit, id, attr, value));
}

static void apply(DatafriendDatabase *ns, DatafriendEdit *edit) {
  CHECK(datafriend_edit_apply(ns, edit) == DF_OK);
  datafriend_edit_free(edit);
  *edit = (DatafriendEdit){0};
  while (datafriend_propagate(ns)) {
  }
}

static void clause(DatafriendEdit *edit, unsigned query, unsigned id, unsigned index) {
  put(edit, id, DF_SAVED_CLAUSE_QUERY, datafriend_entity(query));
  put(edit, id, DF_SAVED_CLAUSE_INDEX, datafriend_int(index));
  put(edit, id, DF_SAVED_SUBJECT_VAR, datafriend_int(0));
  put(edit, id, DF_SAVED_CLAUSE_FIELD, datafriend_entity(FIELD));
  put(edit, id, DF_SAVED_VALUE_VAR, datafriend_int(1));
  put(edit, id, DF_SAVED_PROJECTED, datafriend_bool(true));
}

static void seed(DatafriendDatabase *ns, int value) {
  DatafriendEdit e = {0};
  put(&e, FIELD, DF_SAVED_FIELD_TITLE, datafriend_string_z("value"));
  put(&e, FIELD, DF_SAVED_FIELD_CODE, datafriend_int(VALUE));
  put(&e, FIELD, DF_SAVED_FIELD_TYPE, datafriend_string_z("int"));
  put(&e, BINDING, DF_SAVED_FIELD_CODE, datafriend_int(LINK));
  put(&e, BINDING, DF_SAVED_FIELD_TYPE, datafriend_string_z("entity"));
  put(&e, OWNER, LINK, datafriend_entity(Q));
  put(&e, ROW, VALUE, datafriend_int(value));
  for (unsigned id = Q; id <= OTHER; ++id) {
    put(&e, id, DF_SAVED_QUERY_SIZE, datafriend_int(1));
    clause(&e, id, id + 100, 0);
  }
  apply(ns, &e);
}

static int64_t read_value(DatafriendSavedQuery *q) {
  DatafriendValue raw;
  int64_t result;
  CHECK(datafriend_saved_query_result(q) && !datafriend_saved_query_error(q));
  CHECK(datafriend_view_get(datafriend_saved_query_result(q), ROW, VALUE, &raw) == DF_OK);
  CHECK(datafriend_value_int(raw, &result) == DF_OK);
  return result;
}

static void changed(void *ctx, unsigned id) {
  CHECK(id == Q || id == OTHER);
  ++*(unsigned *)ctx;
}

static void isolation(DatafriendDatabase *a, DatafriendDatabase *b) {
  unsigned na = 0, nb = 0;
  DatafriendQueries *left = datafriend_queries_open(a, changed, &na);
  DatafriendQueries *right = datafriend_queries_open(b, changed, &nb);
  CHECK(left && right && !datafriend_queries_view(left, Q));
  DatafriendQueryCatalog state;
  datafriend_queries_catalog(left, &state);
  CHECK(!state.live && !state.active && datafriend_view_size(state.definitions) == 2);
  DatafriendView *snapshot = NULL;
  size_t initial = datafriend_database_watch_count(a);
  CHECK(datafriend_queries_once(left, Q, &snapshot) == DF_OK && datafriend_view_size(snapshot) == 1);
  CHECK(datafriend_database_watch_count(a) == initial && !datafriend_queries_view(left, Q));
  CHECK(!datafriend_queries_binding(left, OWNER, LINK));
  DatafriendSavedQuery *x = datafriend_queries_acquire(left, Q), *y = datafriend_queries_acquire(right, Q);
  CHECK(x && y && x != y && read_value(x) == 17 && read_value(y) == 42);
  CHECK(!datafriend_queries_close(&left) && left);
  size_t watches = datafriend_database_watch_count(a);
  DatafriendSavedQuery *shared = datafriend_queries_acquire(left, Q);
  CHECK(shared == x && datafriend_database_watch_count(a) == watches);
  datafriend_saved_query_release(&shared);
  datafriend_saved_query_release(&shared);
  DatafriendEdit e = {0};
  na = nb = 0;
  put(&e, ROW, VALUE, datafriend_int(18));
  apply(a, &e);
  CHECK(datafriend_queries_sync(right) && datafriend_queries_sync(left));
  CHECK(na && !nb && read_value(x) == 18 && read_value(y) == 42);
  DatafriendValue raw;
  int64_t old;
  CHECK(datafriend_view_get(snapshot, ROW, VALUE, &raw) == DF_OK && datafriend_value_int(raw, &old) == DF_OK &&
        old == 17);
  datafriend_view_release(snapshot);
  datafriend_queries_catalog(left, &state);
  uint64_t revision = state.membership_revision;
  CHECK(state.live == 1 && state.active == 1 && datafriend_queries_active_at(left, 0) == Q);
  CHECK(!datafriend_queries_active_at(left, 1));

  // Leave one definition queued while its twin in the other namespace changes.
  CHECK(datafriend_unset(&e, Q, DF_SAVED_QUERY_SIZE));
  apply(a, &e);
  put(&e, ROW, VALUE, datafriend_int(43));
  apply(b, &e);
  CHECK(datafriend_queries_sync(right) && nb && read_value(y) == 43);
  CHECK(datafriend_queries_sync(left) && !datafriend_saved_query_result(x) && datafriend_saved_query_error(x));
  CHECK(!datafriend_queries_acquire(left, Q));
  datafriend_queries_catalog(left, &state);
  CHECK(state.membership_revision != revision && !state.live && state.active == 1);
  CHECK(datafriend_queries_once(left, Q, &snapshot) == DF_ABSENT && !snapshot);
  revision = state.binding_revision;
  put(&e, Q, DF_SAVED_QUERY_SIZE, datafriend_int(1));
  put(&e, BINDING, DF_SAVED_FIELD_TYPE, datafriend_string_z("query"));
  apply(a, &e);
  CHECK(datafriend_queries_sync(left) && read_value(x) == 18);
  CHECK(datafriend_queries_binding(left, OWNER, LINK) == Q && !datafriend_queries_binding(right, OWNER, LINK));
  datafriend_queries_catalog(left, &state);
  CHECK(revision != state.binding_revision);
  DatafriendQueryInfo info;
  CHECK(datafriend_queries_inspect(left, Q, &info) && !info.error && info.consumers == 1);
  CHECK(info.count == 1 && info.attributes[0] == VALUE && info.clauses[0] == Q + 100 &&
        info.projected == 1);
  unsigned attr, descriptor;
  CHECK(datafriend_queries_references_at(left, 0, &attr, &descriptor) && attr == LINK &&
        descriptor == BINDING);
  CHECK(!datafriend_queries_references_at(left, 1, NULL, NULL));
  datafriend_saved_query_release(&x);
  CHECK(datafriend_queries_view(left, Q));
  // Teardown with both an automatic subscription and a pending definition.
  put(&e, Q, DF_SAVED_QUERY_SIZE, datafriend_int(2));
  apply(a, &e);
  CHECK(datafriend_queries_close(&left) && !left && !datafriend_database_watch_count(a));
  CHECK(datafriend_queries_close(&left));
  na = nb = 0;
  put(&e, ROW, VALUE, datafriend_int(44));
  apply(b, &e);
  CHECK(datafriend_queries_sync(right) && !na && nb && read_value(y) == 44);
  datafriend_saved_query_release(&y);
  CHECK(!datafriend_queries_view(right, Q));
  CHECK(datafriend_queries_close(&right) && !datafriend_database_watch_count(b));
}

static void limits_and_index(DatafriendDatabase *ns) {
  enum { BASE = 1000, N = 257 };
  DatafriendEdit e = {0};
  for (unsigned i = 0; i < N; ++i) {
    put(&e, BASE + i, DF_SAVED_QUERY_SIZE, datafriend_int(1));
    clause(&e, BASE + i, 2000 + i, 0);
  }
  apply(ns, &e);
  DatafriendQueries *lib = datafriend_queries_open(ns, NULL, NULL);
  CHECK(lib);
  size_t baseline = datafriend_database_watch_count(ns);
  DatafriendSavedQuery *handles[N];
  for (unsigned i = 0; i < N; i++) {
    handles[i] = datafriend_queries_acquire(lib, BASE + i);
    CHECK(handles[i] && read_value(handles[i]) == 44);
  }
  for (unsigned i = 0; i < N; i++) {
    unsigned j = i * 37 % N;
    CHECK(datafriend_queries_view(lib, BASE + j) == datafriend_saved_query_result(handles[j]));
    datafriend_saved_query_release(&handles[j]);
    CHECK(!datafriend_queries_view(lib, BASE + j));
  }
  CHECK(datafriend_database_watch_count(ns) == baseline);
  DatafriendSavedQuery *q = datafriend_queries_acquire(lib, BASE);
  put(&e, BASE, DF_SAVED_QUERY_SIZE, datafriend_int(32));
  for (unsigned i = 1; i < 32; ++i)
    clause(&e, BASE, 3000 + i, i);
  put(&e, 2000, DF_SAVED_VALUE_VAR, datafriend_int(63));
  apply(ns, &e);
  CHECK(datafriend_queries_sync(lib) && read_value(q) == 44);
  put(&e, 2000, DF_SAVED_VALUE_VAR, datafriend_int(64));
  apply(ns, &e);
  CHECK(datafriend_queries_sync(lib) && datafriend_saved_query_error(q) && !datafriend_saved_query_result(q));
  put(&e, 2000, DF_SAVED_VALUE_VAR, datafriend_int(1));
  put(&e, BASE, DF_SAVED_QUERY_SIZE, datafriend_int(33));
  apply(ns, &e);
  CHECK(datafriend_queries_sync(lib) && datafriend_saved_query_error(q) && !datafriend_saved_query_result(q));
  put(&e, BASE, DF_SAVED_QUERY_SIZE, datafriend_int(32));
  apply(ns, &e);
  CHECK(datafriend_queries_sync(lib) && read_value(q) == 44);
  datafriend_saved_query_release(&q);
  CHECK(datafriend_queries_close(&lib) && !datafriend_database_watch_count(ns));
}

// Compare incremental updates against independently tracked final references.
// Keep explicit holds only during churn, so automatic teardown is observable.
static void churn(DatafriendDatabase *ns) {
  enum { N = 512, BASE = 10000 };
  unsigned expected[N] = {0}, random = 7;
  bool present = true;
  DatafriendEdit e = {0};
  CHECK(datafriend_unset(&e, OWNER, LINK));
  put(&e, BINDING, DF_SAVED_FIELD_TYPE, datafriend_string_z("query"));
  apply(ns, &e);
  DatafriendQueries *lib = datafriend_queries_open(ns, NULL, NULL);
  CHECK(lib);
  size_t idle = datafriend_database_watch_count(ns);
  for (unsigned i = 0; i < 1000; i++) {
    DatafriendSavedQuery *x = datafriend_queries_acquire(lib, Q);
    DatafriendSavedQuery *y = datafriend_queries_acquire(lib, Q);
    CHECK(x && x == y);
    datafriend_saved_query_release(&x);
    CHECK(read_value(y) == 44);
    datafriend_saved_query_release(&y);
    CHECK(datafriend_database_watch_count(ns) == idle);
  }
  for (unsigned frame = 0; frame < 800; frame++) {
    if (frame % 37 == 0) {
      present = !present;
      if (present)
        put(&e, Q, DF_SAVED_QUERY_SIZE, datafriend_int(1));
      else
        CHECK(datafriend_unset(&e, Q, DF_SAVED_QUERY_SIZE));
    }
    for (unsigned j = 0; j < 7; ++j) {
      random = random * 1664525u + 1013904223u;
      unsigned i = (random >> 8) % N;
      expected[i] = random % 3 == 0 ? 0 : random % 2 ? Q : OTHER;
      if (expected[i])
        put(&e, BASE + i, LINK, datafriend_entity(expected[i]));
      else
        CHECK(datafriend_unset(&e, BASE + i, LINK));
      if (j == 2)
        apply(ns, &e);
    }
    apply(ns, &e);
    CHECK(datafriend_queries_sync(lib));
    unsigned count = 0, others = 0;
    for (unsigned i = 0; i < N; ++i) {
      unsigned target = expected[i] == Q && !present ? 0 : expected[i];
      CHECK(datafriend_queries_binding(lib, BASE + i, LINK) == target);
      count += target == Q;
      others += target == OTHER;
    }
    CHECK(!!datafriend_queries_view(lib, Q) == !!count);
    CHECK(!!datafriend_queries_view(lib, OTHER) == !!others);
  }
  for (unsigned i = 0; i < N; ++i)
    CHECK(datafriend_unset(&e, BASE + i, LINK));
  put(&e, Q, DF_SAVED_QUERY_SIZE, datafriend_int(1));
  apply(ns, &e);
  CHECK(datafriend_queries_sync(lib) && datafriend_database_watch_count(ns) == idle);
  CHECK(datafriend_queries_close(&lib) && !datafriend_database_watch_count(ns));
  put(&e, OWNER, LINK, datafriend_entity(Q));
  apply(ns, &e);
}

static void references(DatafriendDatabase *ns) {
  DatafriendEdit e = {0};
  put(&e, BINDING, DF_SAVED_FIELD_TYPE, datafriend_string_z("query"));
  put(&e, 0, LINK, datafriend_entity(OTHER));
  apply(ns, &e);
  DatafriendQueries *lib = datafriend_queries_open(ns, NULL, NULL);
  CHECK(lib);
  DatafriendView *q = datafriend_queries_view(lib, Q), *other = datafriend_queries_view(lib, OTHER);
  CHECK(q && other);
  size_t steady = datafriend_database_watch_count(ns);
  // Several edits may propagate before one sync. Preserve both shared plans.
  put(&e, OWNER, LINK, datafriend_entity(OTHER));
  apply(ns, &e);
  put(&e, 0, LINK, datafriend_entity(Q));
  apply(ns, &e);
  CHECK(datafriend_queries_sync(lib) && datafriend_queries_binding(lib, 0, LINK) == Q);
  CHECK(datafriend_queries_view(lib, Q) == q && datafriend_queries_view(lib, OTHER) == other);
  CHECK(datafriend_unset(&e, Q, DF_SAVED_QUERY_SIZE));
  apply(ns, &e);
  CHECK(datafriend_queries_sync(lib) && !datafriend_queries_view(lib, Q) && !datafriend_queries_binding(lib, 0, LINK));
  put(&e, Q, DF_SAVED_QUERY_SIZE, datafriend_int(1));
  apply(ns, &e);
  CHECK(datafriend_queries_sync(lib) && datafriend_queries_binding(lib, 0, LINK) == Q);
  CHECK(datafriend_queries_view(lib, Q) && datafriend_database_watch_count(ns) == steady);

  // Timings include edit, propagation and sync. Avoid machine-specific cutoffs.
  for (unsigned n = 0; n <= 4096; n += 4096) {
    for (unsigned i = 0; i < n; i++)
      put(&e, 5000 + i, LINK, datafriend_entity(Q));
    put(&e, 4999, LINK, datafriend_entity(Q));
    apply(ns, &e);
    CHECK(datafriend_queries_sync(lib));
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (unsigned i = 0; i < 200; ++i) {
      unsigned target = i % 2 ? Q : OTHER;
      put(&e, 4999, LINK, datafriend_entity(target));
      apply(ns, &e);
      CHECK(datafriend_queries_sync(lib) && datafriend_queries_binding(lib, 4999, LINK) == target);
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    double us = (end.tv_sec - start.tv_sec) * 1e6 + (end.tv_nsec - start.tv_nsec) / 1e3;
    printf("%u references: %.1f us per replacement\n", n + 3, us / 200);
    CHECK(datafriend_database_watch_count(ns) == steady);
  }
  put(&e, BINDING, DF_SAVED_FIELD_TYPE, datafriend_string_z("entity"));
  apply(ns, &e);
  CHECK(datafriend_queries_sync(lib) && !datafriend_queries_view(lib, Q) && !datafriend_queries_view(lib, OTHER));
  CHECK(datafriend_queries_close(&lib) && !datafriend_database_watch_count(ns));
}

int main(void) {
  char path[] = "saved-queries-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendBuffer error = {0};
  DatafriendStorage *db = datafriend_storage_open_wire(path, DF_BUFFERED, 1 << 25, &error);
  if (!db)
    fprintf(stderr, "%.*s\n", (int)error.size, error.data);
  CHECK(db);
  DatafriendDatabase *a = datafriend_database_open(db, "left", &error);
  DatafriendDatabase *b = datafriend_database_open(db, "right", &error);
  CHECK(a && b && a != b);
  seed(a, 17);
  seed(b, 42);
  isolation(a, b);
  limits_and_index(b);
  churn(b);
  references(b);
  CHECK(datafriend_storage_close(db, &error) == DF_OK);
  datafriend_free(error.data);
  const char *files[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (unsigned i = 0; i < sizeof files / sizeof *files; i++) {
    char file[96];
    snprintf(file, sizeof file, "%s/%s", path, files[i]);
    unlink(file);
  }
  CHECK(!rmdir(path));
  puts("Saved queries passed");
  return 0;
}
