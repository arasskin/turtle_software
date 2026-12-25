#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend/queries.h"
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

static void put(df_edit *edit, unsigned id, unsigned attr, df_value value) {
  CHECK(df_edit_set(edit, id, attr, value));
}

static void apply(df_store *store, df_edit *edit) {
  CHECK(df_edit_apply(store, edit) == DF_OK);
  df_edit_free(edit);
  *edit = (df_edit){0};
  while (df_propagate(store)) {
  }
}

static void clause(df_edit *edit, unsigned query, unsigned id, unsigned index) {
  put(edit, id, DF_SAVED_CLAUSE_QUERY, df_entity(query));
  put(edit, id, DF_SAVED_CLAUSE_INDEX, df_int(index));
  put(edit, id, DF_SAVED_SUBJECT_VAR, df_int(0));
  put(edit, id, DF_SAVED_CLAUSE_FIELD, df_entity(FIELD));
  put(edit, id, DF_SAVED_VALUE_VAR, df_int(1));
  put(edit, id, DF_SAVED_PROJECTED, df_bool(true));
}

static void seed(df_store *store, int value) {
  df_edit e = {0};
  put(&e, FIELD, DF_SAVED_FIELD_TITLE, df_string_z("value"));
  put(&e, FIELD, DF_SAVED_FIELD_CODE, df_int(VALUE));
  put(&e, FIELD, DF_SAVED_FIELD_TYPE, df_string_z("int"));
  put(&e, BINDING, DF_SAVED_FIELD_CODE, df_int(LINK));
  put(&e, BINDING, DF_SAVED_FIELD_TYPE, df_string_z("entity"));
  put(&e, OWNER, LINK, df_entity(Q));
  put(&e, ROW, VALUE, df_int(value));
  for (unsigned id = Q; id <= OTHER; ++id) {
    put(&e, id, DF_SAVED_QUERY_SIZE, df_int(1));
    clause(&e, id, id + 100, 0);
  }
  apply(store, &e);
}

static int64_t read_value(df_saved_query *q) {
  df_value raw;
  int64_t result;
  CHECK(df_saved_query_result(q) && !df_saved_query_error(q));
  CHECK(df_view_get(df_saved_query_result(q), ROW, VALUE, &raw) == DF_OK);
  CHECK(df_value_int(raw, &result) == DF_OK);
  return result;
}

static void changed(void *ctx, unsigned id) {
  CHECK(id == Q || id == OTHER);
  ++*(unsigned *)ctx;
}

static void isolation(df_store *a, df_store *b) {
  unsigned na = 0, nb = 0;
  df_queries *left = df_queries_open(a, changed, &na);
  df_queries *right = df_queries_open(b, changed, &nb);
  CHECK(left && right && !df_queries_view(left, Q));
  df_query_catalog state;
  df_queries_catalog(left, &state);
  CHECK(!state.live && !state.active && df_view_size(state.definitions) == 2);
  df_view *snapshot = NULL;
  size_t initial = df_store_watch_count(a);
  CHECK(df_queries_once(left, Q, &snapshot) == DF_OK && df_view_size(snapshot) == 1);
  CHECK(df_store_watch_count(a) == initial && !df_queries_view(left, Q));
  CHECK(!df_queries_binding(left, OWNER, LINK));
  df_saved_query *x = df_queries_acquire(left, Q), *y = df_queries_acquire(right, Q);
  CHECK(x && y && x != y && read_value(x) == 17 && read_value(y) == 42);
  CHECK(!df_queries_close(&left) && left);
  size_t watches = df_store_watch_count(a);
  df_saved_query *shared = df_queries_acquire(left, Q);
  CHECK(shared == x && df_store_watch_count(a) == watches);
  df_saved_query_release(&shared);
  df_saved_query_release(&shared);
  df_edit e = {0};
  na = nb = 0;
  put(&e, ROW, VALUE, df_int(18));
  apply(a, &e);
  CHECK(df_queries_sync(right) && df_queries_sync(left));
  CHECK(na && !nb && read_value(x) == 18 && read_value(y) == 42);
  df_value raw;
  int64_t old;
  CHECK(df_view_get(snapshot, ROW, VALUE, &raw) == DF_OK && df_value_int(raw, &old) == DF_OK &&
        old == 17);
  df_view_release(snapshot);
  df_queries_catalog(left, &state);
  uint64_t revision = state.membership_revision;
  CHECK(state.live == 1 && state.active == 1 && df_queries_active_at(left, 0) == Q);
  CHECK(!df_queries_active_at(left, 1));

  // Leave one definition queued while its twin in the other store changes.
  CHECK(df_edit_unset(&e, Q, DF_SAVED_QUERY_SIZE));
  apply(a, &e);
  put(&e, ROW, VALUE, df_int(43));
  apply(b, &e);
  CHECK(df_queries_sync(right) && nb && read_value(y) == 43);
  CHECK(df_queries_sync(left) && !df_saved_query_result(x) && df_saved_query_error(x));
  CHECK(!df_queries_acquire(left, Q));
  df_queries_catalog(left, &state);
  CHECK(state.membership_revision != revision && !state.live && state.active == 1);
  CHECK(df_queries_once(left, Q, &snapshot) == DF_ABSENT && !snapshot);
  revision = state.binding_revision;
  put(&e, Q, DF_SAVED_QUERY_SIZE, df_int(1));
  put(&e, BINDING, DF_SAVED_FIELD_TYPE, df_string_z("query"));
  apply(a, &e);
  CHECK(df_queries_sync(left) && read_value(x) == 18);
  CHECK(df_queries_binding(left, OWNER, LINK) == Q && !df_queries_binding(right, OWNER, LINK));
  df_queries_catalog(left, &state);
  CHECK(revision != state.binding_revision);
  df_query_info info;
  CHECK(df_queries_inspect(left, Q, &info) && !info.error && info.consumers == 1);
  CHECK(info.count == 1 && info.attributes[0] == VALUE && info.clauses[0] == Q + 100 &&
        info.projected == 1);
  unsigned attr, descriptor;
  CHECK(df_queries_references_at(left, 0, &attr, &descriptor) && attr == LINK &&
        descriptor == BINDING);
  CHECK(!df_queries_references_at(left, 1, NULL, NULL));
  df_saved_query_release(&x);
  CHECK(df_queries_view(left, Q));
  // Teardown with both an automatic subscription and a pending definition.
  put(&e, Q, DF_SAVED_QUERY_SIZE, df_int(2));
  apply(a, &e);
  CHECK(df_queries_close(&left) && !left && !df_store_watch_count(a));
  CHECK(df_queries_close(&left));
  na = nb = 0;
  put(&e, ROW, VALUE, df_int(44));
  apply(b, &e);
  CHECK(df_queries_sync(right) && !na && nb && read_value(y) == 44);
  df_saved_query_release(&y);
  CHECK(!df_queries_view(right, Q));
  CHECK(df_queries_close(&right) && !df_store_watch_count(b));
}

static void limits_and_index(df_store *store) {
  enum { BASE = 1000, N = 257 };
  df_edit e = {0};
  for (unsigned i = 0; i < N; ++i) {
    put(&e, BASE + i, DF_SAVED_QUERY_SIZE, df_int(1));
    clause(&e, BASE + i, 2000 + i, 0);
  }
  apply(store, &e);
  df_queries *lib = df_queries_open(store, NULL, NULL);
  CHECK(lib);
  size_t baseline = df_store_watch_count(store);
  df_saved_query *handles[N];
  for (unsigned i = 0; i < N; i++) {
    handles[i] = df_queries_acquire(lib, BASE + i);
    CHECK(handles[i] && read_value(handles[i]) == 44);
  }
  for (unsigned i = 0; i < N; i++) {
    unsigned j = i * 37 % N;
    CHECK(df_queries_view(lib, BASE + j) == df_saved_query_result(handles[j]));
    df_saved_query_release(&handles[j]);
    CHECK(!df_queries_view(lib, BASE + j));
  }
  CHECK(df_store_watch_count(store) == baseline);
  df_saved_query *q = df_queries_acquire(lib, BASE);
  put(&e, BASE, DF_SAVED_QUERY_SIZE, df_int(32));
  for (unsigned i = 1; i < 32; ++i)
    clause(&e, BASE, 3000 + i, i);
  put(&e, 2000, DF_SAVED_VALUE_VAR, df_int(63));
  apply(store, &e);
  CHECK(df_queries_sync(lib) && read_value(q) == 44);
  put(&e, 2000, DF_SAVED_VALUE_VAR, df_int(64));
  apply(store, &e);
  CHECK(df_queries_sync(lib) && df_saved_query_error(q) && !df_saved_query_result(q));
  put(&e, 2000, DF_SAVED_VALUE_VAR, df_int(1));
  put(&e, BASE, DF_SAVED_QUERY_SIZE, df_int(33));
  apply(store, &e);
  CHECK(df_queries_sync(lib) && df_saved_query_error(q) && !df_saved_query_result(q));
  put(&e, BASE, DF_SAVED_QUERY_SIZE, df_int(32));
  apply(store, &e);
  CHECK(df_queries_sync(lib) && read_value(q) == 44);
  df_saved_query_release(&q);
  CHECK(df_queries_close(&lib) && !df_store_watch_count(store));
}

// Compare incremental updates against independently tracked final references.
// Keep explicit holds only during churn, so automatic teardown is observable.
static void churn(df_store *store) {
  enum { N = 512, BASE = 10000 };
  unsigned expected[N] = {0}, random = 7;
  bool present = true;
  df_edit e = {0};
  CHECK(df_edit_unset(&e, OWNER, LINK));
  put(&e, BINDING, DF_SAVED_FIELD_TYPE, df_string_z("query"));
  apply(store, &e);
  df_queries *lib = df_queries_open(store, NULL, NULL);
  CHECK(lib);
  size_t idle = df_store_watch_count(store);
  for (unsigned i = 0; i < 1000; i++) {
    df_saved_query *x = df_queries_acquire(lib, Q);
    df_saved_query *y = df_queries_acquire(lib, Q);
    CHECK(x && x == y);
    df_saved_query_release(&x);
    CHECK(read_value(y) == 44);
    df_saved_query_release(&y);
    CHECK(df_store_watch_count(store) == idle);
  }
  for (unsigned frame = 0; frame < 800; frame++) {
    if (frame % 37 == 0) {
      present = !present;
      if (present)
        put(&e, Q, DF_SAVED_QUERY_SIZE, df_int(1));
      else
        CHECK(df_edit_unset(&e, Q, DF_SAVED_QUERY_SIZE));
    }
    for (unsigned j = 0; j < 7; ++j) {
      random = random * 1664525u + 1013904223u;
      unsigned i = (random >> 8) % N;
      expected[i] = random % 3 == 0 ? 0 : random % 2 ? Q : OTHER;
      if (expected[i])
        put(&e, BASE + i, LINK, df_entity(expected[i]));
      else
        CHECK(df_edit_unset(&e, BASE + i, LINK));
      if (j == 2)
        apply(store, &e);
    }
    apply(store, &e);
    CHECK(df_queries_sync(lib));
    unsigned count = 0, others = 0;
    for (unsigned i = 0; i < N; ++i) {
      unsigned target = expected[i] == Q && !present ? 0 : expected[i];
      CHECK(df_queries_binding(lib, BASE + i, LINK) == target);
      count += target == Q;
      others += target == OTHER;
    }
    CHECK(!!df_queries_view(lib, Q) == !!count);
    CHECK(!!df_queries_view(lib, OTHER) == !!others);
  }
  for (unsigned i = 0; i < N; ++i)
    CHECK(df_edit_unset(&e, BASE + i, LINK));
  put(&e, Q, DF_SAVED_QUERY_SIZE, df_int(1));
  apply(store, &e);
  CHECK(df_queries_sync(lib) && df_store_watch_count(store) == idle);
  CHECK(df_queries_close(&lib) && !df_store_watch_count(store));
  put(&e, OWNER, LINK, df_entity(Q));
  apply(store, &e);
}

static void references(df_store *store) {
  df_edit e = {0};
  put(&e, BINDING, DF_SAVED_FIELD_TYPE, df_string_z("query"));
  put(&e, 0, LINK, df_entity(OTHER));
  apply(store, &e);
  df_queries *lib = df_queries_open(store, NULL, NULL);
  CHECK(lib);
  df_view *q = df_queries_view(lib, Q), *other = df_queries_view(lib, OTHER);
  CHECK(q && other);
  size_t steady = df_store_watch_count(store);
  // Several edits may propagate before one sync. Preserve both shared plans.
  put(&e, OWNER, LINK, df_entity(OTHER));
  apply(store, &e);
  put(&e, 0, LINK, df_entity(Q));
  apply(store, &e);
  CHECK(df_queries_sync(lib) && df_queries_binding(lib, 0, LINK) == Q);
  CHECK(df_queries_view(lib, Q) == q && df_queries_view(lib, OTHER) == other);
  CHECK(df_edit_unset(&e, Q, DF_SAVED_QUERY_SIZE));
  apply(store, &e);
  CHECK(df_queries_sync(lib) && !df_queries_view(lib, Q) && !df_queries_binding(lib, 0, LINK));
  put(&e, Q, DF_SAVED_QUERY_SIZE, df_int(1));
  apply(store, &e);
  CHECK(df_queries_sync(lib) && df_queries_binding(lib, 0, LINK) == Q);
  CHECK(df_queries_view(lib, Q) && df_store_watch_count(store) == steady);

  // Timings include edit, propagation and sync. Avoid machine-specific cutoffs.
  for (unsigned n = 0; n <= 4096; n += 4096) {
    for (unsigned i = 0; i < n; i++)
      put(&e, 5000 + i, LINK, df_entity(Q));
    put(&e, 4999, LINK, df_entity(Q));
    apply(store, &e);
    CHECK(df_queries_sync(lib));
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (unsigned i = 0; i < 200; ++i) {
      unsigned target = i % 2 ? Q : OTHER;
      put(&e, 4999, LINK, df_entity(target));
      apply(store, &e);
      CHECK(df_queries_sync(lib) && df_queries_binding(lib, 4999, LINK) == target);
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    double us = (end.tv_sec - start.tv_sec) * 1e6 + (end.tv_nsec - start.tv_nsec) / 1e3;
    printf("%u references: %.1f us per replacement\n", n + 3, us / 200);
    CHECK(df_store_watch_count(store) == steady);
  }
  put(&e, BINDING, DF_SAVED_FIELD_TYPE, df_string_z("entity"));
  apply(store, &e);
  CHECK(df_queries_sync(lib) && !df_queries_view(lib, Q) && !df_queries_view(lib, OTHER));
  CHECK(df_queries_close(&lib) && !df_store_watch_count(store));
}

int main(void) {
  char path[] = "saved-queries-XXXXXX";
  CHECK(mkdtemp(path));
  df_buffer error = {0};
  df_database *db = df_database_open(path, DF_BUFFERED, 1 << 25, &error);
  if (!db)
    fprintf(stderr, "%.*s\n", (int)error.size, error.data);
  CHECK(db);
  df_store *a = df_namespace_open(db, "left", &error);
  df_store *b = df_namespace_open(db, "right", &error);
  CHECK(a && b && a != b);
  seed(a, 17);
  seed(b, 42);
  isolation(a, b);
  limits_and_index(b);
  churn(b);
  references(b);
  CHECK(df_database_close(db, &error) == DF_OK);
  df_free(error.data);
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
