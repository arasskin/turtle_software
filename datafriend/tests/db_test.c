#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "attributes.h"
#include "datafriend_borrow.h"
#include "datafriend_network.h"
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <unistd.h>
#define CHECK(x)                                                                                   \
  do {                                                                                             \
    if (!(x)) {                                                                                    \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                                      \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)
static void clean(const char *path) {
  char file[256];
  const char *names[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (unsigned i = 0; i < 3; ++i) {
    snprintf(file, sizeof(file), "%s/%s", path, names[i]);
    unlink(file);
  }
  rmdir(path);
}
static int64_t number(DatafriendDatabase *s, uint32_t id, uint32_t a) {
  DatafriendValue b;
  int64_t n;
  CHECK(datafriend_get(s, id, a, &b) == DF_OK);
  CHECK(datafriend_value_int(b, &n) == DF_OK);
  return n;
}
typedef struct context {
  DatafriendDatabase *s;
  DatafriendWatch *remove, *added;
  unsigned calls;
  bool mutate;
} context;
static void count(void *p, DatafriendView *v) {
  context *c = p;
  CHECK(datafriend_view_valid(v));
  ++c->calls;
  if (!c->mutate)
    return;
  c->mutate = false;
  datafriend_watch_remove(c->s, &c->remove);
  uint32_t a = DF_ATTR_ORDER;
  c->added = datafriend_watch_entity(c->s, 1, &a, 1, (DatafriendClosure){0});
  CHECK(c->added);
  DatafriendEdit e = {0};
  CHECK(datafriend_set(&e, 1, a, datafriend_int(999)));
  CHECK(datafriend_edit_apply(c->s, &e) == DF_OK);
  CHECK(number(c->s, 1, a) == 999);
  datafriend_edit_free(&e);
}
static void opaque_values(void) {
  int64_t n;
  uint32_t id;
  bool flag;
  double real;
  CHECK(datafriend_value_int(datafriend_int(-17), &n) == DF_OK && n == -17);
  CHECK(datafriend_value_bool(datafriend_bool(true), &flag) == DF_OK && flag);
  CHECK(datafriend_value_entity(datafriend_entity(UINT32_MAX), &id) == DF_OK && id == UINT32_MAX);
  CHECK(datafriend_value_real(datafriend_real(-0.0), &real) == DF_OK && real == 0 && !signbit(real));
  CHECK(!datafriend_value_type(datafriend_real(INFINITY)) && !datafriend_value_type(datafriend_real(NAN)));
  CHECK(datafriend_read(datafriend_int(0), 0, NULL, 0) == DF_ERROR);
  CHECK(datafriend_read(datafriend_bytes_value(NULL, 0), 0, NULL, 0) == DF_OK);
  const uint8_t bad[] = {df_binary, 0, 0, 0, 2, 42};
  CHECK(!datafriend_value_type(datafriend_encoded(bad, sizeof bad)));
  CHECK(datafriend_read(datafriend_encoded(bad, sizeof bad), 0, NULL, 0) == DF_ERROR);
  const char bytes[] = {'a', 0, 'b'};
  DatafriendValue text = datafriend_string(bytes, sizeof bytes);
  CHECK(datafriend_value_type(text) == df_text_value && !datafriend_text_without_nul(text));
  CHECK(datafriend_size(text) == 3 && datafriend_read(text, 3, NULL, 0) == DF_OK);
  char buf[3] = {0};
  CHECK(datafriend_read(text, 1, buf, 2) == DF_OK && buf[0] == 0 && buf[1] == 'b');
  CHECK(datafriend_read(text, 2, buf, 2) == DF_ERROR);
  CHECK(datafriend_read(text, SIZE_MAX, buf, 1) == DF_ERROR);
  CHECK(datafriend_read(text, 1, buf, SIZE_MAX) == DF_ERROR);
  CHECK(datafriend_read(text, 0, NULL, 1) == DF_ERROR && buf[0] == 0 && buf[1] == 'b');

  char path[] = "/tmp/datafriend-values-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendOptions opts = {path, "values", DF_BUFFERED, 1 << 24};
  DatafriendBuffer err = {0};
  DatafriendDatabase *s = datafriend_database_open_standalone(&opts, &err);
  DatafriendEdit e = {0};
  CHECK(s && datafriend_set(&e, 1, 1, datafriend_bytes_value(bytes, sizeof bytes)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  DatafriendValue value;
  CHECK(datafriend_get(s, 1, 1, &value) == DF_OK && datafriend_value_type(value) == df_binary);
  DatafriendMatch m = {datafriend_entity(1), 1, value, true};
  DatafriendView *snapshot = datafriend_query_once(s, (DatafriendQuerySpec){&m, 1, false});
  CHECK(snapshot && datafriend_view_size(snapshot) == 1);
  CHECK(datafriend_set(&e, 2, 1, value) && datafriend_edit_retract(&e, 1, 1, value));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && datafriend_get(s, 1, 1, &value) == DF_ABSENT);
  CHECK(datafriend_view_get(snapshot, 1, 1, &value) == DF_OK);
  CHECK(datafriend_set(&e, 3, 1, value));
  datafriend_view_release(snapshot);
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  for (unsigned row = 2; row <= 3; ++row) {
    CHECK(datafriend_get(s, row, 1, &value) == DF_OK && datafriend_size(value) == sizeof bytes);
    CHECK(datafriend_read(value, 0, buf, sizeof buf) == DF_OK && !memcmp(bytes, buf, sizeof buf));
  }
  /* Unknown codecs must survive forwarding without typed interpretation. */
  const uint8_t custom[] = {91, 0, 2, 8};
  CHECK(datafriend_set(&e, 1, 1, datafriend_encoded(custom, sizeof custom)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && datafriend_get(s, 1, 1, &value) == DF_OK);
  CHECK(!datafriend_value_type(value) && datafriend_read(value, 0, buf, 1) == DF_ERROR);
  CHECK(datafriend_set(&e, 2, 1, value) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_get(s, 2, 1, &value) == DF_OK);
  DatafriendSlice wire = datafriend_borrow_encoded(value);
  CHECK(wire.size == sizeof custom && !memcmp(wire.data, custom, sizeof custom));
  datafriend_edit_free(&e);
  CHECK(datafriend_database_close(s, &err) == DF_OK);
  clean(path);
}
/* Start a fresh query each time so the planner must read the reverse index. */
static void check_sevens(DatafriendDatabase *s, bool zero, bool last) {
  DatafriendMatch m = {datafriend_var(0), DF_ATTR_ORDER, datafriend_int(7), true};
  DatafriendView *v = datafriend_query_once(s, (DatafriendQuerySpec){&m, 1, false});
  DatafriendValue value;
  CHECK(v && datafriend_view_size(v) == (size_t)zero + last);
  CHECK(datafriend_view_get(v, 0, DF_ATTR_ORDER, &value) == (zero ? DF_OK : DF_ABSENT));
  CHECK(datafriend_view_get(v, UINT32_MAX, DF_ATTR_ORDER, &value) == (last ? DF_OK : DF_ABSENT));
  datafriend_view_release(v);
}
static void reverse_index(void) {
  char path[] = "/tmp/datafriend-reverse-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendOptions opts = {path, "reverse", DF_BUFFERED, 1 << 24};
  DatafriendBuffer error = {0};
  DatafriendDatabase *s = datafriend_database_open_standalone(&opts, &error);
  DatafriendEdit e = {0};
  CHECK(s && datafriend_set(&e, 0, DF_ATTR_ORDER, datafriend_int(7)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  check_sevens(s, true, false);
  CHECK(datafriend_set(&e, UINT32_MAX, DF_ATTR_ORDER, datafriend_int(7)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  check_sevens(s, true, true);
  CHECK(datafriend_set(&e, 0, DF_ATTR_ORDER, datafriend_int(8)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  check_sevens(s, false, true);
  CHECK(datafriend_set(&e, 0, DF_ATTR_ORDER, datafriend_int(7)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  check_sevens(s, true, true);
  CHECK(datafriend_unset(&e, UINT32_MAX, DF_ATTR_ORDER));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  check_sevens(s, true, false);
  CHECK(datafriend_unset(&e, 0, DF_ATTR_ORDER));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  check_sevens(s, false, false);
  datafriend_edit_free(&e);
  CHECK(datafriend_database_close(s, &error) == DF_OK);
  datafriend_free(error.data);
  clean(path);
}
static void local_batches(void) {
  char path[] = "/tmp/datafriend-batches-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendOptions opts = {path, "batch", DF_ASYNC, 1 << 24};
  DatafriendBuffer err = {0};
  DatafriendEdit e = {0};
  const uint32_t y = DF_LOCAL | 1, link = DF_TRANSIENT | 2;
  DatafriendDatabase *s = datafriend_database_open_wire(&opts, &err);
  CHECK(s && datafriend_set(&e, 100, DF_ATTR_TITLE, datafriend_string_z("last")));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  context c = {.s = s};
  DatafriendMatch rows[] = {{datafriend_var(0), y, datafriend_var(1), true}};
  DatafriendWatch *w = datafriend_watch_query(s, (DatafriendQuerySpec){rows, 1, false}, (DatafriendClosure){count, &c});
  CHECK(w && c.calls == 1);
  uint64_t tx = datafriend_test_transaction_id(s), revision = datafriend_revision(s);
  CHECK(datafriend_local_batch_begin(s) == DF_OK && datafriend_local_batch_begin(s) == DF_ERROR);
  for (uint32_t i = 1; i <= 100; ++i) {
    CHECK(datafriend_set(&e, i, y, datafriend_int(i * 10)) && datafriend_edit_apply(s, &e) == DF_OK);
    CHECK(c.calls == i + 1 && datafriend_view_size(w->result) == i && number(s, i, y) == i * 10);
    CHECK(datafriend_test_transaction_id(s) == tx);
  }
  CHECK(datafriend_local_batch_end(s) == DF_OK && datafriend_test_transaction_id(s) == ++tx);
  CHECK(c.calls == 101 && datafriend_revision(s) == revision);
  CHECK(datafriend_local_batch_begin(s) == DF_OK && datafriend_local_batch_end(s) == DF_OK);
  CHECK(datafriend_test_transaction_id(s) == tx);
  /* A failed storage commit has to undo every published row in this pass. */
  CHECK(datafriend_local_batch_begin(s) == DF_OK);
  CHECK(datafriend_unset(&e, 2, y) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_set(&e, 1, y, datafriend_int(999)) && datafriend_set(&e, 1, link, datafriend_int(5)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && datafriend_view_size(w->result) == 99);
  datafriend_test_commit_failure(s);
  CHECK(datafriend_local_batch_end(s) == DF_ERROR && datafriend_test_transaction_id(s) == tx);
  CHECK(number(s, 1, y) == 10 && number(s, 2, y) == 20 && number(s, 1, link) == 5);
  CHECK(datafriend_view_size(w->result) == 100 && c.calls == 104);
  /* A shared edit from a callback must be able to acquire the writer. */
  CHECK(datafriend_local_batch_begin(s) == DF_OK);
  c.mutate = true;
  CHECK(datafriend_set(&e, 1, y, datafriend_int(11)) && datafriend_edit_apply(s, &e) == DF_OK);
  tx += 2;
  CHECK(datafriend_test_transaction_id(s) == tx && datafriend_revision(s) == revision + 1);
  CHECK(datafriend_set(&e, 2, y, datafriend_int(22)) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_database_flush(s) == DF_OK && datafriend_test_transaction_id(s) == ++tx);
  CHECK(datafriend_set(&e, 3, y, datafriend_int(33)) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_local_batch_end(s) == DF_OK && datafriend_test_transaction_id(s) == ++tx);
  datafriend_watch_remove(s, &w);
  datafriend_watch_remove(s, &c.added);
  datafriend_edit_free(&e);
  CHECK(datafriend_database_close(s, &err) == DF_OK);
  s = datafriend_database_open_wire(&opts, &err);
  CHECK(s && number(s, 1, y) == 11 && number(s, 2, y) == 22 && number(s, 3, y) == 33);
  CHECK(number(s, 1, DF_ATTR_ORDER) == 999 && number(s, 100, y) == 1000);
  CHECK(datafriend_database_close(s, &err) == DF_OK);
  clean(path);
}
static void large_values(void) {
  char path[] = "/tmp/datafriend-values-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendOptions opts = {path, "values", DF_BUFFERED, 1 << 26};
  DatafriendBuffer err = {0};
  DatafriendEdit e = {0};
  DatafriendValue encoded; DatafriendSlice payload;
  const uint32_t local = DF_LOCAL | 1, temp = DF_TRANSIENT | 2;
  const size_t max = DF_LOCAL_VALUE_MAX - 5, published = DF_PUBLISHED_VALUE_MAX - 5;
  uint8_t *data = calloc(1u << 24, 1);
  CHECK(data);
  data[max - 1] = 93;

  /* The high bits are ordinary attribute IDs in an unscoped namespace. */
  DatafriendDatabase *s = datafriend_database_open_standalone(&opts, &err);
  CHECK(s && datafriend_set(&e, 1, local, datafriend_bytes_value(data, published + 1)));
  CHECK(datafriend_edit_apply(s, &e) == DF_ERROR && datafriend_get(s, 1, local, &encoded) == DF_ABSENT);
  CHECK(datafriend_database_close(s, &err) == DF_OK);

  s = datafriend_database_open_wire(&opts, &err);
  CHECK(s && datafriend_set(&e, 1, local, datafriend_bytes_value(data, max)));
  CHECK(datafriend_set(&e, 1, temp, datafriend_string((char *)data, 432000)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && datafriend_revision(s) == 0);
  DatafriendMatch m = {datafriend_entity(1), temp, datafriend_string((char *)data, 432000), true};
  DatafriendView *view = datafriend_query_once(s, (DatafriendQuerySpec){&m, 1, false});
  CHECK(view && datafriend_view_size(view) == 1);
  datafriend_view_release(view);
  CHECK(!datafriend_set(&e, 1, local, datafriend_bytes_value(data, 1u << 24)));
  CHECK(datafriend_edit_apply(s, &e) == DF_ERROR);
  CHECK(!datafriend_set(&e, 1, local, datafriend_bytes_value(data, max + 1)));
  CHECK(datafriend_edit_apply(s, &e) == DF_ERROR);
  CHECK(datafriend_set(&e, 1, 1, datafriend_bytes_value(data, published)) && datafriend_edit_apply(s, &e) == DF_OK);
  uint32_t attrs[] = {1, DF_PRESENCE | 1};
  for (unsigned i = 0; i < 2; ++i) {
    CHECK(datafriend_unset(&e, 1, local));
    /* Only the destination knows the resolved policy. */
    CHECK(datafriend_set(&e, 1, attrs[i], datafriend_bytes_value(data, published + 1)));
    CHECK(datafriend_edit_apply(s, &e) == DF_ERROR && datafriend_revision(s) == 1);
  }
  CHECK(datafriend_database_close(s, &err) == DF_OK);
  s = datafriend_database_open_standalone(&opts, &err);
  CHECK(s && datafriend_get(s, 1, temp, &encoded) == DF_ABSENT);
  CHECK(datafriend_get(s, 1, local, &encoded) == DF_OK && datafriend_value_bytes(encoded, &payload) == DF_OK);
  CHECK(payload.size == max && !memcmp(payload.data, data, max));
  CHECK(datafriend_edit_retract(&e, 1, local, datafriend_bytes_value(data, max)) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_get(s, 1, local, &encoded) == DF_ABSENT);
  datafriend_edit_free(&e);
  free(data);
  CHECK(datafriend_database_close(s, &err) == DF_OK);
  clean(path);
}
static void scoped_facts(void) {
  char path[] = "/tmp/datafriend-scopes-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendOptions opts = {path, "scopes", DF_BUFFERED, 1 << 24};
  DatafriendBuffer err = {0};
  DatafriendEdit e = {0};
  const uint32_t width = DF_LOCAL | 1, scroll = DF_TRANSIENT | 1;
  DatafriendDatabase *s = datafriend_database_open_standalone(&opts, &err);
  CHECK(s && !datafriend_database_is_scoped(s) && datafriend_set(&e, 1, DF_ATTR_TITLE, datafriend_string_z("existing")));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && datafriend_database_close(s, &err) == DF_OK);
  s = datafriend_database_open_wire(&opts, &err);
  CHECK(s && datafriend_database_is_scoped(s) && !strcmp(datafriend_text_z(s, 1, DF_ATTR_TITLE), "existing"));
  context c = {0};
  DatafriendMatch matches[] = {{datafriend_entity(0), scroll, datafriend_var(0), true},
                        {datafriend_entity(0), width, datafriend_var(1), true},
                        {datafriend_entity(1), DF_ATTR_TITLE, datafriend_var(2), true}};
  DatafriendWatch *w = datafriend_watch_query(s, (DatafriendQuerySpec){matches, 3, false}, (DatafriendClosure){count, &c});
  CHECK(w && c.calls == 1);
  CHECK(datafriend_set(&e, 0, width, datafriend_int(380)) && datafriend_set(&e, 0, scroll, datafriend_int(2)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && c.calls == 2 && datafriend_view_size(w->result) == 3 &&
        datafriend_revision(s) == 0);
  CHECK(datafriend_set(&e, 0, scroll, datafriend_int(3)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && c.calls == 3 && datafriend_revision(s) == 0);
  CHECK(datafriend_set(&e, 0, scroll, datafriend_int(4)) && datafriend_set(&e, 0, width, datafriend_int(420)) &&
        datafriend_set(&e, 1, DF_ATTR_TITLE, datafriend_string_z("mixed")));
  datafriend_test_commit_failure(s);
  CHECK(datafriend_edit_apply(s, &e) == DF_ERROR);
  CHECK(number(s, 0, scroll) == 3 && number(s, 0, width) == 380 &&
        !strcmp(datafriend_view_text_z(w->result, 1, DF_ATTR_TITLE), "existing"));
  CHECK(datafriend_set(&e, 0, scroll, datafriend_int(4)) && datafriend_set(&e, 0, width, datafriend_int(420)) &&
        datafriend_set(&e, 1, DF_ATTR_TITLE, datafriend_string_z("mixed")));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && datafriend_revision(s) == 1 && number(s, 0, scroll) == 4);
  CHECK(datafriend_set(&e, 1, DF_SCOPE_MASK | 1, datafriend_int(8)) && datafriend_edit_apply(s, &e) == DF_ERROR);
  datafriend_watch_remove(s, &w);
  CHECK(datafriend_database_close(s, &err) == DF_OK);
  s = datafriend_database_open_standalone(&opts, &err);
  DatafriendValue v;
  CHECK(s && number(s, 0, width) == 420 && datafriend_get(s, 0, scroll, &v) == DF_ABSENT);
  CHECK(datafriend_set(&e, 0, scroll, datafriend_int(2)) && datafriend_edit_delete(&e, 0));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && datafriend_get(s, 0, width, &v) == DF_ABSENT &&
        datafriend_get(s, 0, scroll, &v) == DF_ABSENT);
  CHECK(datafriend_database_close(s, &err) == DF_OK);
  s = datafriend_database_open_wire(&opts, &err);
  CHECK(s && datafriend_get(s, 0, width, &v) == DF_ABSENT);
  CHECK(datafriend_database_close(s, &err) == DF_OK);
  clean(path);
  char legacy[] = "/tmp/datafriend-legacy-XXXXXX";
  CHECK(mkdtemp(legacy));
  opts.directory = legacy;
  s = datafriend_database_open_standalone(&opts, &err);
  CHECK(s && datafriend_set(&e, 0, scroll, datafriend_int(44)) && datafriend_edit_apply(s, &e) == DF_OK &&
        datafriend_database_close(s, &err) == DF_OK);
  CHECK(!datafriend_database_open_wire(&opts, &err) && err.size);
  datafriend_free(err.data);
  s = datafriend_database_open_standalone(&opts, &err);
  CHECK(s && number(s, 0, scroll) == 44 && datafriend_database_close(s, &err) == DF_OK);
  datafriend_edit_free(&e);
  clean(legacy);
}
static void expect_ids(DatafriendWatch *w, const uint32_t *ids, size_t n) {
  DatafriendEntities got = {0};
  CHECK(w && datafriend_view_entities(w->result, 0, 0, &got) == DF_OK);
  CHECK(got.count == n && (!n || !memcmp(ids, got.data, n * sizeof(*ids))));
  const uint32_t *borrowed;
  size_t count;
  CHECK(datafriend_range_ids(w->result, &borrowed, &count) == DF_OK && count == n);
  CHECK(!n || !memcmp(ids, borrowed, n * sizeof(*ids)));
  datafriend_entities_free(&got);
}
/* Re-enter from a range callback and remove the watch on the next turn. */
static void move_again(void *p, DatafriendView *v) {
  context *c = p;
  ++c->calls;
  if (c->calls == 2)
    CHECK(datafriend_range_set(c->remove, datafriend_int(40), datafriend_int(60)) == DF_OK);
  if (c->calls == 3) {
    CHECK(datafriend_view_valid(v));
    datafriend_watch_remove(c->s, &c->remove);
  }
}
static void moving_ranges(void) {
  char path[] = "/tmp/datafriend-scroll-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendBuffer error = {0};
  DatafriendDatabase *s = datafriend_database_open_wire(&(DatafriendOptions){path, "scroll", DF_BUFFERED, 1 << 24}, &error);
  const uint32_t y = DF_TRANSIENT | 1, title = DF_TRANSIENT | 2;
  CHECK(s && datafriend_range_set(NULL, datafriend_int(1), datafriend_int(2)) == DF_ERROR);
  DatafriendEdit e = {0};
  for (uint32_t i = 1; i <= 64; i++) {
    CHECK(datafriend_set(&e, i, y, datafriend_int(((i + 1) / 2) * 10)));
    CHECK(datafriend_set(&e, i, title, datafriend_string_z("row")));
  }
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  DatafriendMatch columns[] = {{datafriend_var(0), y, datafriend_var(1), true}, {datafriend_var(0), title, datafriend_var(2), true}};
  DatafriendWatch *source = datafriend_watch_query(s, (DatafriendQuerySpec){columns, 2, false}, (DatafriendClosure){0});
  CHECK(source && datafriend_range_set(source, datafriend_int(0), datafriend_int(1)) == DF_ERROR);
  DatafriendIndex *index = datafriend_order(source->result, y);
  context c = {0};
  DatafriendWatch *w = datafriend_watch_range(index, datafriend_int(10), datafriend_real(20), (DatafriendClosure){count, &c});
  CHECK(w && c.calls == 1);
  DatafriendView *v = w->result;
  uint64_t token = w->id;
  const char *kept = datafriend_view_text_z(v, 3, title);
  CHECK(kept && datafriend_range_set(w, datafriend_real(10), datafriend_real(29.99)) == DF_OK && c.calls == 1);
  CHECK(datafriend_range_set(w, datafriend_int(20), datafriend_int(30)) == DF_OK && c.calls == 2);
  CHECK(kept == datafriend_view_text_z(v, 3, title) && !datafriend_view_text_z(v, 1, title));
  CHECK(datafriend_view_order_changed(v, 0, 0));
  expect_ids(w, (uint32_t[]){3, 4, 5, 6}, 4);
  DatafriendBuffer delta = {0};
  CHECK(!datafriend_result_changes(v, &delta) && delta.size == 34 && !delta.data[0] && delta.data[1]);
  CHECK(delta.data[5] == 4 && delta.data[25] == 2);
  datafriend_free(delta.data);
  CHECK(datafriend_range_set(w, datafriend_real(NAN), datafriend_int(10)) == DF_ERROR);
  CHECK(datafriend_range_set(w, datafriend_int(0), datafriend_real(INFINITY)) == DF_ERROR);
  CHECK(datafriend_range_set(w, datafriend_int(20), datafriend_int(19)) == DF_ERROR);
  CHECK(datafriend_range_set(w, datafriend_bool(true), datafriend_int(23)) == DF_ERROR && c.calls == 2);
  expect_ids(w, (uint32_t[]){3, 4, 5, 6}, 4);
  DatafriendWatch *prev = datafriend_watch_relative(index, 4, -1, -1, (DatafriendClosure){0});
  CHECK(prev && datafriend_range_set(prev, datafriend_int(-2), datafriend_int(1)) == DF_ERROR);
  expect_ids(prev, (uint32_t[]){3}, 1);
  datafriend_watch_remove(s, &prev);
  /* A silent bounds change still determines which subsequent edits enter. */
  CHECK(datafriend_range_set(w, datafriend_int(19), datafriend_real(31.5)) == DF_OK && c.calls == 2);
  CHECK(datafriend_set(&e, 65, y, datafriend_int(-3)) && datafriend_set(&e, 65, title, datafriend_string_z("before")) &&
        datafriend_edit_apply(s, &e) == DF_OK && c.calls == 2);
  CHECK(datafriend_range_set(w, datafriend_int(20), datafriend_real(31.5)) == DF_OK && c.calls == 2);
  CHECK(datafriend_set(&e, 66, y, datafriend_real(31.5)) && datafriend_set(&e, 66, title, datafriend_string_z("edge")) &&
        datafriend_edit_apply(s, &e) == DF_OK && c.calls == 3);
  expect_ids(w, (uint32_t[]){3, 4, 5, 6, 66}, 5);
  CHECK(datafriend_range_set(w, datafriend_int(-30), datafriend_int(-29)) == DF_OK && c.calls == 4);
  CHECK(datafriend_range_set(w, datafriend_int(340), datafriend_int(341)) == DF_OK && c.calls == 4);
  expect_ids(w, NULL, 0);
  CHECK(datafriend_edit_delete(&e, 65) && datafriend_edit_delete(&e, 66) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_range_set(w, datafriend_int(10), datafriend_int(10)) == DF_OK && c.calls == 5);
  datafriend_watch_remove(s, &source);
  /* On any failed growth the caller still has the old range and result. */
  for (int n = 0; n < 64; ++n) {
    datafriend_test_allocation_failure(n);
    DatafriendStatus status = datafriend_range_set(w, datafriend_int(0), datafriend_int(400));
    datafriend_test_allocation_failure(-1);
    if (status == DF_OK)
      break;
    CHECK(c.calls == 5 && datafriend_view_size(v) == 4);
    expect_ids(w, (uint32_t[]){1, 2}, 2);
  }
  CHECK(c.calls == 6 && datafriend_view_size(v) == 128);
  /* Compare jumps, reversals, expansions and contractions with a full scan. */
  unsigned seed = 1;
  for (size_t i = 0; i < 1000; ++i) {
    seed = seed * 1664525u + 1013904223u;
    int low = (int)(seed % 380) - 30;
    int high = low + (int)((seed >> 10) % 200);
    uint32_t expected[64];
    size_t n = 0;
    for (uint32_t id = 1; id <= 64; id++) {
      int value = ((id + 1) / 2) * 10;
      if (value >= low && value <= high)
        expected[n++] = id;
    }
    CHECK(datafriend_range_set(w, datafriend_int(low), datafriend_int(high)) == DF_OK);
    expect_ids(w, expected, n);
    CHECK(datafriend_view_size(v) == n * 2 && w->id == token && w->result == v);
    for (size_t j = 0; j < n; ++j)
      CHECK(datafriend_view_text_z(v, expected[j], title));
  }
  CHECK(datafriend_database_watch_count(s) == 1 && !datafriend_revision(s));
  context nested = {.s = s};
  nested.remove = datafriend_watch_range(index, datafriend_int(0), datafriend_int(10), (DatafriendClosure){move_again, &nested});
  DatafriendBudget budget = {0};
  datafriend_database_set_budget(s, &budget);
  CHECK(datafriend_range_set(nested.remove, datafriend_int(20), datafriend_int(30)) == DF_OK);
  CHECK(nested.calls == 2 && datafriend_propagate(s));
  expect_ids(nested.remove, (uint32_t[]){7, 8, 9, 10, 11, 12}, 6);
  budget.remaining_us = 1000000;
  CHECK(!datafriend_propagate(s) && nested.calls == 3 && !nested.remove);
  datafriend_database_set_budget(s, NULL);
  datafriend_watch_remove(s, &w);
  datafriend_edit_free(&e);
  CHECK(datafriend_database_close(s, &error) == DF_OK);
  clean(path);
}
static void ranges(void) {
  char path[] = "/tmp/datafriend-range-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendBuffer err = {0};
  DatafriendDatabase *s = datafriend_database_open_wire(&(DatafriendOptions){path, "range", DF_BUFFERED, 1 << 24}, &err);
  CHECK(s);
  const uint32_t y = DF_LOCAL | 1, title = DF_ATTR_TITLE;
  DatafriendMatch m[] = {{datafriend_var(0), y, datafriend_var(1), true}, {datafriend_var(0), title, datafriend_var(2), true}};
  DatafriendQuerySpec spec = {m, 2, false};
  DatafriendWatch *source = datafriend_watch_query(s, spec, (DatafriendClosure){0});
  DatafriendWatch *alias = datafriend_watch_query(s, spec, (DatafriendClosure){0});
  DatafriendIndex *idx = datafriend_order(source->result, y);
  CHECK(idx && idx == datafriend_order(alias->result, y) && !datafriend_order(source->result, DF_ATTR_DONE));
  uint32_t at = 0;
  CHECK(datafriend_index_at(idx, 0, &at) == DF_ERROR);
  size_t rank;
  CHECK(datafriend_index_rank(idx, 1, &rank) == DF_ERROR);
  CHECK(datafriend_index_enable(idx) == DF_OK && datafriend_index_count(idx) == 0);
  CHECK(datafriend_index_rank(idx, 1, &rank) == DF_ABSENT);
  const uint32_t *not_range;
  size_t count_ids;
  CHECK(datafriend_range_ids(source->result, &not_range, &count_ids) == DF_ERROR);
  CHECK(!datafriend_watch_range(idx, datafriend_int(2), datafriend_int(1), (DatafriendClosure){0}));
  CHECK(!datafriend_watch_relative(idx, 1, 2, -1, (DatafriendClosure){0}));
  context c = {0}, p = {0};
  DatafriendWatch *fixed = datafriend_watch_range(idx, datafriend_int(10), datafriend_real(20.5), (DatafriendClosure){count, &c});
  DatafriendWatch *prev = datafriend_watch_relative(idx, 2, -1, -1, (DatafriendClosure){count, &p});
  DatafriendWatch *window = datafriend_watch_relative(idx, 2, -1, 1, (DatafriendClosure){0});
  CHECK(c.calls == 1 && p.calls == 1);
  CHECK(datafriend_index_at(idx, -1, &at) == DF_ABSENT);
  expect_ids(prev, NULL, 0);
  DatafriendEdit e = {0};
  for (uint32_t id = 1; id <= 4; ++id) {
    CHECK(datafriend_set(&e, id, y, id == 2 ? datafriend_real(20.5) : datafriend_int(id == 4 ? 10 : id * 10)));
    CHECK(datafriend_set(&e, id, title, datafriend_string_z("a")));
  }
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  expect_ids(fixed, (uint32_t[]){1, 4, 2}, 3);
  CHECK(datafriend_index_at(idx, 0, &at) == DF_OK && at == 1);
  CHECK(datafriend_index_at(idx, -1, &at) == DF_OK && at == 3);
  CHECK(datafriend_index_count(idx) == 4 && datafriend_index_rank(idx, 4, &rank) == DF_OK && rank == 1);
  CHECK(datafriend_index_at(idx, -3, &at) == DF_OK && at == 4);
  CHECK(datafriend_index_at(idx, 4, &at) == DF_ABSENT && datafriend_index_at(idx, INT64_MIN, &at) == DF_ABSENT);
  expect_ids(prev, (uint32_t[]){4}, 1);
  expect_ids(window, (uint32_t[]){4, 2, 3}, 3);
  CHECK(c.calls == 2 && p.calls == 2 && !datafriend_view_text_z(prev->result, 1, title));
  CHECK(datafriend_set(&e, 3, title, datafriend_string_z("outside")) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(c.calls == 2 && p.calls == 2);
  CHECK(datafriend_set(&e, 4, title, datafriend_string_z("inside")) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(c.calls == 3 && p.calls == 3 && !strcmp(datafriend_view_text_z(prev->result, 4, title), "inside"));
  CHECK(datafriend_set(&e, 4, title, datafriend_string_z("handled")) &&
        datafriend_edit_apply_except(s, &e, &prev->id, 1) == DF_OK);
  CHECK(c.calls == 4 && p.calls == 3 && !strcmp(datafriend_view_text_z(prev->result, 4, title), "handled"));
  CHECK(datafriend_set(&e, 2, y, datafriend_int(50)) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(p.calls == 4);
  expect_ids(prev, (uint32_t[]){3}, 1);
  expect_ids(window, (uint32_t[]){3, 2}, 2);
  CHECK(datafriend_index_at(idx, -1, &at) == DF_OK && at == 2);
  expect_ids(fixed, (uint32_t[]){1, 4}, 2);
  datafriend_test_commit_failure(s);
  CHECK(datafriend_edit_delete(&e, 2) && datafriend_edit_apply(s, &e) == DF_ERROR);
  expect_ids(prev, (uint32_t[]){3}, 1);
  CHECK(datafriend_edit_delete(&e, 2) && datafriend_edit_apply(s, &e) == DF_OK);
  expect_ids(prev, NULL, 0);
  CHECK(datafriend_set(&e, 2, y, datafriend_int(40)) && datafriend_set(&e, 2, title, datafriend_string_z("back")) &&
        datafriend_edit_apply(s, &e) == DF_OK);
  expect_ids(prev, (uint32_t[]){3}, 1);
  datafriend_watch_remove(s, &source);
  datafriend_watch_remove(s, &alias);
  CHECK(datafriend_unset(&e, 3, title) && datafriend_edit_apply(s, &e) == DF_OK);
  expect_ids(prev, (uint32_t[]){4}, 1);
  CHECK(datafriend_set(&e, 1, y, datafriend_int(INT64_MAX)) && datafriend_set(&e, 4, y, datafriend_real(0x1p63)) &&
        datafriend_edit_apply(s, &e) == DF_OK);
  DatafriendWatch *exact = datafriend_watch_range(idx, datafriend_int(INT64_MAX), datafriend_int(INT64_MAX), (DatafriendClosure){0});
  expect_ids(exact, (uint32_t[]){1}, 1);
  datafriend_watch_remove(s, &exact);
  /* Numeric keys may disappear without the entity leaving the source view. */
  CHECK(datafriend_set(&e, 1, y, datafriend_string_z("no position")) && datafriend_set(&e, 4, y, datafriend_int(-10)) &&
        datafriend_edit_apply(s, &e) == DF_OK);
  expect_ids(window, (uint32_t[]){4, 2}, 2);
  DatafriendWatch *next = datafriend_watch_relative(idx, 4, 1, 1, (DatafriendClosure){0});
  expect_ids(next, (uint32_t[]){2}, 1);
  CHECK(!datafriend_order(next->result, y));
  DatafriendView *snapshot = next->result;
  datafriend_view_retain(snapshot);
  datafriend_watch_remove(s, &next);
  CHECK(datafriend_set(&e, 1, y, datafriend_int(0)) && datafriend_edit_apply(s, &e) == DF_OK);
  expect_ids(prev, (uint32_t[]){1}, 1);
  DatafriendEntities retained = {0};
  CHECK(datafriend_view_entities(snapshot, 0, 0, &retained) == DF_OK && retained.count == 1 &&
        retained.data[0] == 2);
  datafriend_entities_free(&retained);
  datafriend_view_release(snapshot);
  datafriend_watch_remove(s, &window);
  datafriend_watch_remove(s, &prev);
  datafriend_watch_remove(s, &fixed);
  CHECK(!datafriend_database_watch_count(s));
  source = datafriend_watch_query(s, spec, (DatafriendClosure){0});
  idx = datafriend_order(source->result, y);
  CHECK(datafriend_index_enable(idx) == DF_OK && datafriend_index_count(idx) == 3);
  CHECK(datafriend_index_rank(idx, 4, &rank) == DF_OK && rank == 0);
  for (uint32_t id = 1; id <= 5000; ++id) {
    CHECK(datafriend_set(&e, id, y, datafriend_int(id)));
    CHECK(datafriend_set(&e, id, title, datafriend_string_z("test")));
  }
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  context many = {0};
  for (uint32_t id = 1; id <= 5000; ++id)
    CHECK(datafriend_watch_relative(idx, id, -1, -1, (DatafriendClosure){count, &many}));
  CHECK(many.calls == 5000);
  CHECK(datafriend_set(&e, 1234, title, datafriend_string_z("edited")) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(many.calls == 5001);
  CHECK(datafriend_set(&e, 1234, y, datafriend_int(6000)) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(many.calls == 5003);
  for (uint32_t id = 1; id <= 5000; ++id)
    CHECK(datafriend_set(&e, id, y, datafriend_int(6000 - id)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && many.calls == 10003);
  datafriend_edit_free(&e);
  CHECK(datafriend_database_close(s, &err) == DF_OK);
  clean(path);
}
typedef struct {
  DatafriendDatabase *ns;
  uint32_t input, output;
  unsigned calls;
  int64_t limit;
  unsigned *direct;
} reaction;

static void react(void *ctx, DatafriendView *v) {
  reaction *r = ctx;
  if (!datafriend_view_size(v))
    return;
  ++r->calls;
  int64_t value = number(r->ns, 0, r->input);
  if (!r->output || value >= r->limit)
    return;
  DatafriendEdit e = {0};
  CHECK(datafriend_set(&e, 0, r->output, datafriend_int(value + 1)));
  CHECK(datafriend_edit_apply(r->ns, &e) == DF_OK);
  if (r->direct)
    CHECK(*r->direct == 1);
  datafriend_edit_free(&e);
}
static void propagation(void) {
  char path[] = "/tmp/datafriend-callback-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendBuffer err = {0};
  DatafriendOptions opts = {path, "callbacks", DF_BUFFERED, 1 << 24};
  DatafriendDatabase *s = datafriend_database_open_wire(&opts, &err);
  CHECK(s);
  DatafriendBudget budget = {1000000};
  datafriend_database_set_budget(s, &budget);
  uint32_t a = DF_TRANSIENT | 1, b = DF_TRANSIENT | 2;
  reaction first = {.ns = s, .input = a, .output = b, .limit = 10};
  reaction second = {.ns = s, .input = b};
  context sibling = {0}, removed = {0};
  DatafriendWatch *x = datafriend_watch_entity(s, 0, &a, 1, (DatafriendClosure){react, &first});
  DatafriendWatch *y = datafriend_watch_entity(s, 0, &b, 1, (DatafriendClosure){react, &second});
  DatafriendWatch *z = datafriend_watch_entity(s, 0, &b, 1, (DatafriendClosure){count, &sibling});
  DatafriendWatch *gone = datafriend_watch_entity(s, 0, &b, 1, (DatafriendClosure){count, &removed});
  CHECK(x && y && z && gone && sibling.calls == 1 && removed.calls == 1);
  DatafriendEdit e = {0};
  first.direct = &second.calls;
  CHECK(datafriend_set(&e, 0, a, datafriend_int(1)) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(first.calls == 1 && second.calls == 1 && sibling.calls == 2 && removed.calls == 2);
  first.direct = NULL;
  /* Only the follow-up callbacks are delayed. The write is already committed. */
  budget.remaining_us = 0;
  CHECK(datafriend_set(&e, 0, a, datafriend_int(2)) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(number(s, 0, b) == 3 && first.calls == 2 && second.calls == 1 && datafriend_propagate(s));
  datafriend_watch_remove(s, &gone);
  budget.remaining_us = 1000000;
  CHECK(!datafriend_propagate(s) && second.calls == 2 && sibling.calls == 3 && removed.calls == 2);
  CHECK(!datafriend_propagate(s) && second.calls == 2);
  datafriend_watch_remove(s, &y);
  datafriend_watch_remove(s, &z);
  /* A feedback loop must yield without growing the C stack indefinitely. */
  first.output = a;
  first.limit = INT64_MAX;
  budget.remaining_us = 100;
  CHECK(datafriend_set(&e, 0, a, datafriend_int(0)) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(!budget.remaining_us && datafriend_propagate(s));
  int64_t stopped = number(s, 0, a);
  CHECK(stopped > 0);
  first.limit = stopped + 500;
  budget.remaining_us = 1000000;
  CHECK(!datafriend_propagate(s) && number(s, 0, a) == first.limit);
  CHECK(datafriend_revision(s) == 0);
  datafriend_watch_remove(s, &x);
  datafriend_edit_free(&e);
  CHECK(datafriend_database_close(s, &err) == DF_OK);
  clean(path);
}
static void namespaces(void) {
  char path[] = "/tmp/datafriend-namespaces-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendBuffer err = {0};
  DatafriendStorage *db = datafriend_storage_open_wire(path, DF_ASYNC, 1 << 24, &err);
  CHECK(db && !datafriend_database_open(db, "", &err));
  datafriend_free(err.data);
  DatafriendDatabase *a = datafriend_database_open(db, "calendar", &err);
  DatafriendDatabase *b = datafriend_database_open(db, "calendar-2", &err);
  CHECK(a && b && a != b && datafriend_database_is_scoped(a) && datafriend_database_is_scoped(b));
  CHECK(datafriend_database_open(db, "calendar", &err) == a);
  CHECK(datafriend_database_close(a, &err) == DF_ERROR);
  datafriend_free(err.data);
  const uint32_t shared = DF_ATTR_ORDER, local = DF_LOCAL | 1, temp = DF_TRANSIENT | 1;
  DatafriendEdit e = {0};
  CHECK(datafriend_edit_create_entity(&e, a) == 1 && datafriend_edit_apply(b, &e) == DF_ERROR);
  for (unsigned i = 0; i < 2; ++i) {
    DatafriendDatabase *s = i ? b : a;
    CHECK(datafriend_edit_create_entity(&e, s) == 1);
    CHECK(datafriend_set(&e, 1, shared, datafriend_int(10 + i)));
    CHECK(datafriend_set(&e, 1, local, datafriend_int(20 + i)));
    CHECK(datafriend_set(&e, 1, temp, datafriend_int(30 + i)));
    CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  }
  CHECK(number(a, 1, temp) == 30 && number(b, 1, temp) == 31);
  CHECK(datafriend_edit_create_entity(&e, b) == 2 && datafriend_edit_apply(b, &e) == DF_OK);
  DatafriendView *snapshot = datafriend_query_once(a, (DatafriendQuerySpec){.all = true});
  CHECK(snapshot && datafriend_view_size(snapshot) == 3);
  /* The callback edits b while a still has the environment's only writer. */
  context c = {.s = b};
  DatafriendWatch *w = datafriend_watch_entity(a, 1, &local, 1, (DatafriendClosure){count, &c});
  CHECK(w && c.calls == 1 && datafriend_local_batch_begin(a) == DF_OK);
  CHECK(datafriend_local_batch_begin(b) == DF_ERROR && datafriend_storage_close(db, &err) == DF_ERROR);
  datafriend_free(err.data);
  c.mutate = true;
  CHECK(datafriend_set(&e, 1, local, datafriend_int(22)) && datafriend_edit_apply(a, &e) == DF_OK);
  CHECK(c.calls == 2 && number(b, 1, shared) == 999 && number(a, 1, shared) == 10);
  CHECK(datafriend_revision(a) == 1 && datafriend_revision(b) == 2);
  CHECK(datafriend_set(&e, 1, local, datafriend_int(23)) && datafriend_edit_apply(a, &e) == DF_OK);
  datafriend_test_commit_failure(a);
  CHECK(datafriend_set(&e, 1, shared, datafriend_int(77)) && datafriend_edit_apply(b, &e) == DF_ERROR);
  CHECK(number(a, 1, local) == 22 && number(b, 1, shared) == 999);
  CHECK(datafriend_local_batch_end(a) == DF_OK);
  datafriend_watch_remove(a, &w);
  datafriend_watch_remove(b, &c.added);
  CHECK(datafriend_database_flush(b) == DF_OK && datafriend_test_flush_attempts(a) > 0);
  DatafriendNetwork *network = datafriend_network_open("127.0.0.1", 7777, &err);
  char key[65] = {0};
  memset(key, 'a', 64);
  DatafriendDatabase *remote = datafriend_database_open(db, key, &err);
  CHECK(network && remote && datafriend_network_follow(network, remote, &err));
  CHECK(datafriend_storage_close(db, &err) == DF_ERROR && number(a, 1, local) == 22);
  datafriend_free(err.data);
  datafriend_network_close(network);
  CHECK(datafriend_storage_close(db, &err) == DF_OK);
  DatafriendValue value;
  CHECK(datafriend_view_get(snapshot, 1, temp, &value) == DF_OK);
  datafriend_view_release(snapshot);
  DatafriendOptions o = {path, "calendar", DF_BUFFERED, 1 << 24};
  CHECK(!datafriend_database_open_standalone(&o, &err));
  datafriend_free(err.data);
  db = datafriend_storage_open_wire(path, DF_BUFFERED, 1 << 24, &err);
  CHECK(db);
  b = datafriend_database_open(db, "calendar-2", &err);
  a = datafriend_database_open(db, "calendar", &err);
  CHECK(a && b && number(a, 1, local) == 22 && number(b, 1, local) == 21);
  CHECK(number(a, 1, shared) == 10 && number(b, 1, shared) == 999);
  CHECK(datafriend_get(a, 1, temp, &value) == DF_ABSENT);
  CHECK(datafriend_edit_create_entity(&e, b) == 3);
  datafriend_edit_clear(&e);
  CHECK(datafriend_edit_create_entity(&e, a) == 2 && datafriend_edit_delete(&e, 1) && datafriend_edit_apply(a, &e) == DF_OK);
  CHECK(number(b, 1, shared) == 999 && number(b, 1, local) == 21);
  for (unsigned i = 0; i < 300; ++i) {
    char name[32];
    snprintf(name, sizeof(name), "workspace-%u", i);
    DatafriendDatabase *s = datafriend_database_open(db, name, &err);
    CHECK(s && datafriend_set(&e, 1, shared, datafriend_int(i)) && datafriend_edit_apply(s, &e) == DF_OK);
  }
  datafriend_edit_free(&e);
  CHECK(datafriend_storage_close(db, &err) == DF_OK);
  db = datafriend_storage_open_wire(path, DF_BUFFERED, 1 << 24, &err);
  CHECK(db && number(datafriend_database_open(db, "workspace-299", &err), 1, shared) == 299);
  CHECK(number(datafriend_database_open(db, "workspace-0", &err), 1, shared) == 0);
  CHECK(datafriend_get(datafriend_database_open(db, "calendar", &err), 1, shared, &value) == DF_ABSENT);
  CHECK(datafriend_storage_close(db, &err) == DF_OK);
  clean(path);

  DatafriendDatabase *legacy = datafriend_database_open_wire(&o, &err);
  CHECK(legacy && datafriend_database_close(legacy, &err) == DF_OK);
  CHECK(!datafriend_storage_open_wire(path, DF_BUFFERED, 1 << 24, &err));
  datafriend_free(err.data);
  legacy = datafriend_database_open_standalone(&o, &err);
  CHECK(legacy && datafriend_database_close(legacy, &err) == DF_OK);
  clean(path);
}
int main(void) {
  opaque_values();
  reverse_index();
  namespaces();
  propagation();
  ranges();
  moving_ranges();
  large_values();
  scoped_facts();
  local_batches();
  char path[] = "/tmp/datafriend-db-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendOptions options = {path, "native", DF_BUFFERED, 1 << 24};
  DatafriendBuffer error = {0};
  DatafriendDatabase *s = datafriend_database_open_standalone(&options, &error);
  if (!s)
    fprintf(stderr, "%.*s\n", (int)error.size, error.data);
  CHECK(s);
  datafriend_free(error.data);
  DatafriendMatch q[] = {{datafriend_var(0), DF_ATTR_TITLE, datafriend_var(1), true},
                  {datafriend_var(0), DF_ATTR_ORDER, datafriend_var(2), true}};
  DatafriendQuerySpec spec = {q, 2, false};
  context c = {s, NULL, NULL, 0, false};
  DatafriendWatch *w = datafriend_watch_query(s, spec, (DatafriendClosure){count, &c});
  CHECK(w && c.calls == 1);
  c.remove = datafriend_watch_query(s, spec, (DatafriendClosure){0});
  CHECK(c.remove && c.remove->result == w->result);
  DatafriendEdit e = {0};
  uint32_t id = datafriend_edit_create_entity(&e, s);
  CHECK(id == 1);
  char text[] = "first";
  CHECK(datafriend_set(&e, id, DF_ATTR_TITLE, datafriend_string_z(text)));
  text[0] = 'X'; /* Builder owns its input. */
  CHECK(datafriend_set(&e, id, DF_ATTR_ORDER, datafriend_int(7)));
  c.mutate = true;
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && c.calls == 3 && !c.remove && c.added);
  CHECK(number(s, 1, DF_ATTR_ORDER) == 999);
  DatafriendValue b; DatafriendSlice t;
  CHECK(datafriend_get(s, 1, DF_ATTR_TITLE, &b) == DF_OK);
  CHECK(datafriend_value_text(b, &t) == DF_OK && t.size == 5 && !memcmp(t.data, "first", 5));
  CHECK(datafriend_borrow_encoded(b).size == 10 && t.data[5] == 0);
  CHECK(datafriend_text_z(s, 1, DF_ATTR_TITLE) == (const char *)t.data);
  CHECK(datafriend_view_text_z(w->result, 1, DF_ATTR_TITLE) == (const char *)t.data);
  CHECK(!datafriend_view_text_z(w->result, 1, DF_ATTR_ORDER));
  DatafriendView *snapshot = datafriend_query_once(s, spec);
  CHECK(snapshot && snapshot != w->result);
  CHECK(datafriend_database_watch_count(s) == 2);
  CHECK(datafriend_edit_retract(&e, 1, DF_ATTR_TITLE, datafriend_string_z("wrong")));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && c.calls == 3);
  CHECK(datafriend_set(&e, 1, DF_ATTR_ORDER, datafriend_int(8)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && c.calls == 4);
  CHECK(datafriend_view_order_changed(w->result, DF_ATTR_ORDER, 0));
  uint32_t only;
  CHECK(datafriend_view_single_change(w->result, DF_ATTR_ORDER, &only) && only == 1);
  CHECK(!datafriend_view_single_change(w->result, DF_ATTR_TITLE, &only));
  CHECK(!datafriend_view_order_changed(w->result, 0, 0));
  int64_t n;
  CHECK(datafriend_view_get(snapshot, 1, DF_ATTR_ORDER, &b) == DF_OK);
  CHECK(datafriend_value_int(b, &n) == DF_OK && n == 999);
  /* Populating a nonempty view must not count as a change in the next edit. */
  context filtered = {0};
  DatafriendMatch filter[] = {{datafriend_var(0), DF_ATTR_TITLE, datafriend_var(1), true},
                       {datafriend_var(0), DF_ATTR_ORDER, datafriend_int(8), false}};
  DatafriendWatch *subset =
      datafriend_watch_query(s, (DatafriendQuerySpec){filter, 2, false}, (DatafriendClosure){count, &filtered});
  CHECK(subset && filtered.calls == 1);
  CHECK(datafriend_set(&e, 0, DF_ATTR_TITLE, datafriend_string_z("outside filter")));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && filtered.calls == 1);
  CHECK(datafriend_unset(&e, 0, DF_ATTR_TITLE));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && filtered.calls == 1);
  datafriend_watch_remove(s, &subset);
  /* Set/unset/delete/retract are evaluated in batch order. */
  CHECK(datafriend_unset(&e, 1, DF_ATTR_ORDER));
  CHECK(datafriend_set(&e, 1, DF_ATTR_ORDER, datafriend_int(9)));
  CHECK(datafriend_edit_delete(&e, 1));
  CHECK(datafriend_set(&e, 1, DF_ATTR_ORDER, datafriend_int(10)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(number(s, 1, DF_ATTR_ORDER) == 10);
  CHECK(datafriend_get(s, 1, DF_ATTR_TITLE, &b) == DF_ABSENT);
  CHECK(!datafriend_view_text_z(w->result, 1, DF_ATTR_TITLE));
  CHECK(datafriend_view_order_changed(w->result, 0, 0));
  CHECK(!strcmp(datafriend_view_text_z(snapshot, 1, DF_ATTR_TITLE), "first"));
  CHECK(datafriend_set(&e, 1, DF_ATTR_TITLE, datafriend_string_z("")));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(!strcmp(datafriend_view_text_z(w->result, 1, DF_ATTR_TITLE), ""));
  CHECK(datafriend_set(&e, 1, DF_ATTR_TITLE, datafriend_string("a\0b", 3)));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_view_get(w->result, 1, DF_ATTR_TITLE, &b) == DF_OK && datafriend_borrow_encoded(b).size == 8);
  CHECK(datafriend_value_text(b, &t) == DF_OK && t.size == 3 && !memcmp(t.data, "a\0b", 4));
  CHECK(datafriend_set(&e, 1, DF_ATTR_TITLE, datafriend_string_z("restored")));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  /* Counter and fields roll back together on a failed commit. */
  id = datafriend_edit_reserve_entities(&e, s, 64);
  CHECK(id == 2);
  CHECK(datafriend_set(&e, id, DF_ATTR_ORDER, datafriend_int(20)));
  datafriend_test_commit_failure(s);
  CHECK(datafriend_edit_apply(s, &e) == DF_ERROR);
  CHECK(datafriend_get(s, 2, DF_ATTR_ORDER, &b) == DF_ABSENT);
  CHECK(datafriend_edit_create_entity(&e, s) == 2);
  CHECK(datafriend_edit_apply(s, &e) == DF_OK); /* Counter-only create persists. */
  CHECK(datafriend_edit_create_entity(&e, s) == 3);
  datafriend_edit_clear(&e);
  /* Another batch cannot silently take a reserved ID. */
  CHECK(datafriend_edit_reserve_entities(&e, s, 16) == 3);
  DatafriendEdit other = {0};
  CHECK(datafriend_edit_create_entity(&other, s) == 3);
  CHECK(datafriend_edit_apply(s, &other) == DF_OK);
  CHECK(datafriend_edit_apply(s, &e) == DF_ERROR);
  datafriend_edit_free(&other);
  /* Enumeration reuses Datafriend-owned buffers once capacity is sufficient. */
  DatafriendEntities ids = {0};
  CHECK(datafriend_view_entities(w->result, DF_ATTR_ORDER, 0, &ids) == DF_OK);
  CHECK(ids.count == 1 && ids.data[0] == 1);
  datafriend_test_allocation_failure(0);
  CHECK(datafriend_view_entities(w->result, DF_ATTR_ORDER, 0, &ids) == DF_OK);
  datafriend_test_allocation_failure(-1);
  datafriend_entities_free(&ids);
  /* Every allocation failure leaves committed values readable through the
   * same retained watch and makes a later edit usable again. */
  bool succeeded = false;
  for (int fail = 0; fail < 160; ++fail) {
    CHECK(datafriend_set(&e, 1, DF_ATTR_ORDER, datafriend_int(100)));
    datafriend_test_allocation_failure(fail);
    DatafriendStatus status = datafriend_edit_apply(s, &e);
    datafriend_test_allocation_failure(-1);
    CHECK(datafriend_view_valid(w->result));
    CHECK(number(s, 1, DF_ATTR_ORDER) == (status == DF_OK ? 100 : 10));
    if (status == DF_OK) {
      succeeded = true;
      break;
    }
  }
  CHECK(succeeded);
  /* Native joins and constants use the same planner as the wire adapter. */
  CHECK(datafriend_set(&e, 1, DF_ATTR_PARENT, datafriend_entity(5)));
  CHECK(datafriend_set(&e, 5, DF_ATTR_TITLE, datafriend_string_z("parent")));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  DatafriendMatch join[] = {{datafriend_entity(1), DF_ATTR_PARENT, datafriend_var(0), false},
                     {datafriend_var(0), DF_ATTR_TITLE, datafriend_string_z("parent"), true}};
  DatafriendView *joined = datafriend_query_once(s, (DatafriendQuerySpec){join, 2, false});
  CHECK(joined);
  CHECK(datafriend_view_get(joined, 5, DF_ATTR_TITLE, &b) == DF_OK);
  datafriend_view_release(joined);
  /* Invalid values fail the entire batch. */
  CHECK(datafriend_set(&e, 1, DF_ATTR_ORDER, datafriend_int(200)));
  CHECK(!datafriend_set(&e, 1, 0, datafriend_int(0)));
  CHECK(datafriend_edit_apply(s, &e) == DF_ERROR && number(s, 1, DF_ATTR_ORDER) == 100);
  datafriend_edit_free(&e);
  datafriend_view_retain(w->result);
  DatafriendView *retained = w->result;
  datafriend_watch_remove(s, &w);
  datafriend_watch_remove(s, &c.added);
  CHECK(datafriend_database_watch_count(s) == 0);
  CHECK(datafriend_database_close(s, &error) == DF_OK);
  datafriend_free(error.data);
  CHECK(datafriend_view_get(retained, 1, DF_ATTR_ORDER, &b) == DF_OK);
  datafriend_view_release(retained);
  datafriend_view_release(snapshot);
  s = datafriend_database_open_standalone(&options, &error);
  CHECK(s);
  datafriend_free(error.data);
  CHECK(datafriend_edit_create_entity(&e, s) == 6);
  CHECK(datafriend_edit_reserve_entities(&e, s, 32) == 7);
  CHECK(datafriend_edit_create_entity(&e, s) == 39);
  datafriend_edit_clear(&e);
  CHECK(datafriend_edit_reserve_entities(&e, s, 0) == 0 && datafriend_edit_apply(s, &e) == DF_ERROR);
  CHECK(datafriend_edit_reserve_entities(&e, s, UINT32_MAX) == 0 && datafriend_edit_apply(s, &e) == DF_ERROR);
  /* Reserve through the penultimate ID without materializing any rows. */
  CHECK(datafriend_edit_reserve_entities(&e, s, UINT32_MAX - 6) == 6);
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_database_close(s, &error) == DF_OK);
  datafriend_free(error.data);
  s = datafriend_database_open_standalone(&options, &error);
  CHECK(s);
  datafriend_free(error.data);
  CHECK(!datafriend_edit_reserve_entities(&e, s, 2) && datafriend_edit_apply(s, &e) == DF_ERROR);
  CHECK(datafriend_edit_create_entity(&e, s) == UINT32_MAX && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(!datafriend_edit_create_entity(&e, s) && datafriend_edit_apply(s, &e) == DF_ERROR);
  datafriend_edit_free(&e);
  CHECK(datafriend_database_close(s, &error) == DF_OK);
  datafriend_free(error.data);
  clean(path);
  puts("PASS direct C API: atomic batches, IDs, snapshots, watches, joins, allocation failures");
  return 0;
}
