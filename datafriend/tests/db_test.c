#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "attributes.h"
#include "datafriend/borrow.h"
#include "datafriend/network.h"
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
static int64_t number(df_store *s, uint32_t id, uint32_t a) {
  df_value b;
  int64_t n;
  CHECK(df_store_get(s, id, a, &b) == DF_OK);
  CHECK(df_value_int(b, &n) == DF_OK);
  return n;
}
typedef struct context {
  df_store *s;
  df_watch *remove, *added;
  unsigned calls;
  bool mutate;
} context;
static void count(void *p, df_view *v) {
  context *c = p;
  CHECK(df_view_valid(v));
  ++c->calls;
  if (!c->mutate)
    return;
  c->mutate = false;
  df_watch_remove(c->s, &c->remove);
  uint32_t a = DF_ATTR_ORDER;
  c->added = df_watch_entity(c->s, 1, &a, 1, (df_closure){0});
  CHECK(c->added);
  df_edit e = {0};
  CHECK(df_edit_set(&e, 1, a, df_int(999)));
  CHECK(df_edit_apply(c->s, &e) == DF_OK);
  CHECK(number(c->s, 1, a) == 999);
  df_edit_free(&e);
}
static void opaque_values(void) {
  int64_t n;
  uint32_t id;
  bool flag;
  double real;
  CHECK(df_value_int(df_int(-17), &n) == DF_OK && n == -17);
  CHECK(df_value_bool(df_bool(true), &flag) == DF_OK && flag);
  CHECK(df_value_entity(df_entity(UINT32_MAX), &id) == DF_OK && id == UINT32_MAX);
  CHECK(df_value_real(df_real(-0.0), &real) == DF_OK && real == 0 && !signbit(real));
  CHECK(!df_value_type(df_real(INFINITY)) && !df_value_type(df_real(NAN)));
  CHECK(df_read(df_int(0), 0, NULL, 0) == DF_ERROR);
  CHECK(df_read(df_bytes_value(NULL, 0), 0, NULL, 0) == DF_OK);
  const uint8_t bad[] = {df_binary, 0, 0, 0, 2, 42};
  CHECK(!df_value_type(df_encoded(bad, sizeof bad)));
  CHECK(df_read(df_encoded(bad, sizeof bad), 0, NULL, 0) == DF_ERROR);
  const char bytes[] = {'a', 0, 'b'};
  df_value text = df_string(bytes, sizeof bytes);
  CHECK(df_value_type(text) == df_text_value && !df_text_without_nul(text));
  CHECK(df_size(text) == 3 && df_read(text, 3, NULL, 0) == DF_OK);
  char buf[3] = {0};
  CHECK(df_read(text, 1, buf, 2) == DF_OK && buf[0] == 0 && buf[1] == 'b');
  CHECK(df_read(text, 2, buf, 2) == DF_ERROR);
  CHECK(df_read(text, SIZE_MAX, buf, 1) == DF_ERROR);
  CHECK(df_read(text, 1, buf, SIZE_MAX) == DF_ERROR);
  CHECK(df_read(text, 0, NULL, 1) == DF_ERROR && buf[0] == 0 && buf[1] == 'b');

  char path[] = "/tmp/datafriend-values-XXXXXX";
  CHECK(mkdtemp(path));
  df_options opts = {path, "values", DF_BUFFERED, 1 << 24};
  df_buffer err = {0};
  df_store *s = df_store_open(&opts, &err);
  df_edit e = {0};
  CHECK(s && df_edit_set(&e, 1, 1, df_bytes_value(bytes, sizeof bytes)));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  df_value value;
  CHECK(df_store_get(s, 1, 1, &value) == DF_OK && df_value_type(value) == df_binary);
  df_match m = {df_entity(1), 1, value, true};
  df_view *snapshot = df_query_once(s, (df_query_spec){&m, 1, false});
  CHECK(snapshot && df_view_size(snapshot) == 1);
  CHECK(df_edit_set(&e, 2, 1, value) && df_edit_retract(&e, 1, 1, value));
  CHECK(df_edit_apply(s, &e) == DF_OK && df_store_get(s, 1, 1, &value) == DF_ABSENT);
  CHECK(df_view_get(snapshot, 1, 1, &value) == DF_OK);
  CHECK(df_edit_set(&e, 3, 1, value));
  df_view_release(snapshot);
  CHECK(df_edit_apply(s, &e) == DF_OK);
  for (unsigned row = 2; row <= 3; ++row) {
    CHECK(df_store_get(s, row, 1, &value) == DF_OK && df_size(value) == sizeof bytes);
    CHECK(df_read(value, 0, buf, sizeof buf) == DF_OK && !memcmp(bytes, buf, sizeof buf));
  }
  /* Unknown codecs must survive forwarding without typed interpretation. */
  const uint8_t custom[] = {91, 0, 2, 8};
  CHECK(df_edit_set(&e, 1, 1, df_encoded(custom, sizeof custom)));
  CHECK(df_edit_apply(s, &e) == DF_OK && df_store_get(s, 1, 1, &value) == DF_OK);
  CHECK(!df_value_type(value) && df_read(value, 0, buf, 1) == DF_ERROR);
  CHECK(df_edit_set(&e, 2, 1, value) && df_edit_apply(s, &e) == DF_OK);
  CHECK(df_store_get(s, 2, 1, &value) == DF_OK);
  df_slice wire = df_borrow_encoded(value);
  CHECK(wire.size == sizeof custom && !memcmp(wire.data, custom, sizeof custom));
  df_edit_free(&e);
  CHECK(df_store_close(s, &err) == DF_OK);
  clean(path);
}
/* Start a fresh query each time so the planner must read the reverse index. */
static void check_sevens(df_store *s, bool zero, bool last) {
  df_match m = {df_var(0), DF_ATTR_ORDER, df_int(7), true};
  df_view *v = df_query_once(s, (df_query_spec){&m, 1, false});
  df_value value;
  CHECK(v && df_view_size(v) == (size_t)zero + last);
  CHECK(df_view_get(v, 0, DF_ATTR_ORDER, &value) == (zero ? DF_OK : DF_ABSENT));
  CHECK(df_view_get(v, UINT32_MAX, DF_ATTR_ORDER, &value) == (last ? DF_OK : DF_ABSENT));
  df_view_release(v);
}
static void reverse_index(void) {
  char path[] = "/tmp/datafriend-reverse-XXXXXX";
  CHECK(mkdtemp(path));
  df_options opts = {path, "reverse", DF_BUFFERED, 1 << 24};
  df_buffer error = {0};
  df_store *s = df_store_open(&opts, &error);
  df_edit e = {0};
  CHECK(s && df_edit_set(&e, 0, DF_ATTR_ORDER, df_int(7)));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  check_sevens(s, true, false);
  CHECK(df_edit_set(&e, UINT32_MAX, DF_ATTR_ORDER, df_int(7)));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  check_sevens(s, true, true);
  CHECK(df_edit_set(&e, 0, DF_ATTR_ORDER, df_int(8)));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  check_sevens(s, false, true);
  CHECK(df_edit_set(&e, 0, DF_ATTR_ORDER, df_int(7)));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  check_sevens(s, true, true);
  CHECK(df_edit_unset(&e, UINT32_MAX, DF_ATTR_ORDER));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  check_sevens(s, true, false);
  CHECK(df_edit_unset(&e, 0, DF_ATTR_ORDER));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  check_sevens(s, false, false);
  df_edit_free(&e);
  CHECK(df_store_close(s, &error) == DF_OK);
  df_free(error.data);
  clean(path);
}
static void local_batches(void) {
  char path[] = "/tmp/datafriend-batches-XXXXXX";
  CHECK(mkdtemp(path));
  df_options opts = {path, "batch", DF_ASYNC, 1 << 24};
  df_buffer err = {0};
  df_edit e = {0};
  const uint32_t y = DF_LOCAL | 1, link = DF_TRANSIENT | 2;
  df_store *s = df_store_open_scoped(&opts, &err);
  CHECK(s && df_edit_set(&e, 100, DF_ATTR_TITLE, df_string_z("last")));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  context c = {.s = s};
  df_match rows[] = {{df_var(0), y, df_var(1), true}};
  df_watch *w = df_watch_query(s, (df_query_spec){rows, 1, false}, (df_closure){count, &c});
  CHECK(w && c.calls == 1);
  uint64_t tx = df_test_transaction_id(s), revision = df_revision(s);
  CHECK(df_local_batch_begin(s) == DF_OK && df_local_batch_begin(s) == DF_ERROR);
  for (uint32_t i = 1; i <= 100; ++i) {
    CHECK(df_edit_set(&e, i, y, df_int(i * 10)) && df_edit_apply(s, &e) == DF_OK);
    CHECK(c.calls == i + 1 && df_view_size(w->result) == i && number(s, i, y) == i * 10);
    CHECK(df_test_transaction_id(s) == tx);
  }
  CHECK(df_local_batch_end(s) == DF_OK && df_test_transaction_id(s) == ++tx);
  CHECK(c.calls == 101 && df_revision(s) == revision);
  CHECK(df_local_batch_begin(s) == DF_OK && df_local_batch_end(s) == DF_OK);
  CHECK(df_test_transaction_id(s) == tx);
  /* A failed storage commit has to undo every published row in this pass. */
  CHECK(df_local_batch_begin(s) == DF_OK);
  CHECK(df_edit_unset(&e, 2, y) && df_edit_apply(s, &e) == DF_OK);
  CHECK(df_edit_set(&e, 1, y, df_int(999)) && df_edit_set(&e, 1, link, df_int(5)));
  CHECK(df_edit_apply(s, &e) == DF_OK && df_view_size(w->result) == 99);
  df_test_commit_failure(s);
  CHECK(df_local_batch_end(s) == DF_ERROR && df_test_transaction_id(s) == tx);
  CHECK(number(s, 1, y) == 10 && number(s, 2, y) == 20 && number(s, 1, link) == 5);
  CHECK(df_view_size(w->result) == 100 && c.calls == 104);
  /* A shared edit from a callback must be able to acquire the writer. */
  CHECK(df_local_batch_begin(s) == DF_OK);
  c.mutate = true;
  CHECK(df_edit_set(&e, 1, y, df_int(11)) && df_edit_apply(s, &e) == DF_OK);
  tx += 2;
  CHECK(df_test_transaction_id(s) == tx && df_revision(s) == revision + 1);
  CHECK(df_edit_set(&e, 2, y, df_int(22)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(df_store_flush(s) == DF_OK && df_test_transaction_id(s) == ++tx);
  CHECK(df_edit_set(&e, 3, y, df_int(33)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(df_local_batch_end(s) == DF_OK && df_test_transaction_id(s) == ++tx);
  df_watch_remove(s, &w);
  df_watch_remove(s, &c.added);
  df_edit_free(&e);
  CHECK(df_store_close(s, &err) == DF_OK);
  s = df_store_open_scoped(&opts, &err);
  CHECK(s && number(s, 1, y) == 11 && number(s, 2, y) == 22 && number(s, 3, y) == 33);
  CHECK(number(s, 1, DF_ATTR_ORDER) == 999 && number(s, 100, y) == 1000);
  CHECK(df_store_close(s, &err) == DF_OK);
  clean(path);
}
static void large_values(void) {
  char path[] = "/tmp/datafriend-values-XXXXXX";
  CHECK(mkdtemp(path));
  df_options opts = {path, "values", DF_BUFFERED, 1 << 26};
  df_buffer err = {0};
  df_edit e = {0};
  df_value encoded; df_slice payload;
  const uint32_t local = DF_LOCAL | 1, temp = DF_TRANSIENT | 2;
  const size_t max = DF_LOCAL_VALUE_MAX - 5, published = DF_PUBLISHED_VALUE_MAX - 5;
  uint8_t *data = calloc(1u << 24, 1);
  CHECK(data);
  data[max - 1] = 93;

  /* The high bits are ordinary attribute IDs in an unscoped store. */
  df_store *s = df_store_open(&opts, &err);
  CHECK(s && df_edit_set(&e, 1, local, df_bytes_value(data, published + 1)));
  CHECK(df_edit_apply(s, &e) == DF_ERROR && df_store_get(s, 1, local, &encoded) == DF_ABSENT);
  CHECK(df_store_close(s, &err) == DF_OK);

  s = df_store_open_scoped(&opts, &err);
  CHECK(s && df_edit_set(&e, 1, local, df_bytes_value(data, max)));
  CHECK(df_edit_set(&e, 1, temp, df_string((char *)data, 432000)));
  CHECK(df_edit_apply(s, &e) == DF_OK && df_revision(s) == 0);
  df_match m = {df_entity(1), temp, df_string((char *)data, 432000), true};
  df_view *view = df_query_once(s, (df_query_spec){&m, 1, false});
  CHECK(view && df_view_size(view) == 1);
  df_view_release(view);
  CHECK(!df_edit_set(&e, 1, local, df_bytes_value(data, 1u << 24)));
  CHECK(df_edit_apply(s, &e) == DF_ERROR);
  CHECK(!df_edit_set(&e, 1, local, df_bytes_value(data, max + 1)));
  CHECK(df_edit_apply(s, &e) == DF_ERROR);
  CHECK(df_edit_set(&e, 1, 1, df_bytes_value(data, published)) && df_edit_apply(s, &e) == DF_OK);
  uint32_t attrs[] = {1, DF_PRESENCE | 1};
  for (unsigned i = 0; i < 2; ++i) {
    CHECK(df_edit_unset(&e, 1, local));
    /* Only the destination knows the resolved policy. */
    CHECK(df_edit_set(&e, 1, attrs[i], df_bytes_value(data, published + 1)));
    CHECK(df_edit_apply(s, &e) == DF_ERROR && df_revision(s) == 1);
  }
  CHECK(df_store_close(s, &err) == DF_OK);
  s = df_store_open(&opts, &err);
  CHECK(s && df_store_get(s, 1, temp, &encoded) == DF_ABSENT);
  CHECK(df_store_get(s, 1, local, &encoded) == DF_OK && df_value_bytes(encoded, &payload) == DF_OK);
  CHECK(payload.size == max && !memcmp(payload.data, data, max));
  CHECK(df_edit_retract(&e, 1, local, df_bytes_value(data, max)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(df_store_get(s, 1, local, &encoded) == DF_ABSENT);
  df_edit_free(&e);
  free(data);
  CHECK(df_store_close(s, &err) == DF_OK);
  clean(path);
}
static void scoped_facts(void) {
  char path[] = "/tmp/datafriend-scopes-XXXXXX";
  CHECK(mkdtemp(path));
  df_options opts = {path, "scopes", DF_BUFFERED, 1 << 24};
  df_buffer err = {0};
  df_edit e = {0};
  const uint32_t width = DF_LOCAL | 1, scroll = DF_TRANSIENT | 1;
  df_store *s = df_store_open(&opts, &err);
  CHECK(s && !df_store_is_scoped(s) && df_edit_set(&e, 1, DF_ATTR_TITLE, df_string_z("existing")));
  CHECK(df_edit_apply(s, &e) == DF_OK && df_store_close(s, &err) == DF_OK);
  s = df_store_open_scoped(&opts, &err);
  CHECK(s && df_store_is_scoped(s) && !strcmp(df_store_text_z(s, 1, DF_ATTR_TITLE), "existing"));
  context c = {0};
  df_match matches[] = {{df_entity(0), scroll, df_var(0), true},
                        {df_entity(0), width, df_var(1), true},
                        {df_entity(1), DF_ATTR_TITLE, df_var(2), true}};
  df_watch *w = df_watch_query(s, (df_query_spec){matches, 3, false}, (df_closure){count, &c});
  CHECK(w && c.calls == 1);
  CHECK(df_edit_set(&e, 0, width, df_int(380)) && df_edit_set(&e, 0, scroll, df_int(2)));
  CHECK(df_edit_apply(s, &e) == DF_OK && c.calls == 2 && df_view_size(w->result) == 3 &&
        df_revision(s) == 0);
  CHECK(df_edit_set(&e, 0, scroll, df_int(3)));
  CHECK(df_edit_apply(s, &e) == DF_OK && c.calls == 3 && df_revision(s) == 0);
  CHECK(df_edit_set(&e, 0, scroll, df_int(4)) && df_edit_set(&e, 0, width, df_int(420)) &&
        df_edit_set(&e, 1, DF_ATTR_TITLE, df_string_z("mixed")));
  df_test_commit_failure(s);
  CHECK(df_edit_apply(s, &e) == DF_ERROR);
  CHECK(number(s, 0, scroll) == 3 && number(s, 0, width) == 380 &&
        !strcmp(df_view_text_z(w->result, 1, DF_ATTR_TITLE), "existing"));
  CHECK(df_edit_set(&e, 0, scroll, df_int(4)) && df_edit_set(&e, 0, width, df_int(420)) &&
        df_edit_set(&e, 1, DF_ATTR_TITLE, df_string_z("mixed")));
  CHECK(df_edit_apply(s, &e) == DF_OK && df_revision(s) == 1 && number(s, 0, scroll) == 4);
  CHECK(df_edit_set(&e, 1, DF_SCOPE_MASK | 1, df_int(8)) && df_edit_apply(s, &e) == DF_ERROR);
  df_watch_remove(s, &w);
  CHECK(df_store_close(s, &err) == DF_OK);
  s = df_store_open(&opts, &err);
  df_value v;
  CHECK(s && number(s, 0, width) == 420 && df_store_get(s, 0, scroll, &v) == DF_ABSENT);
  CHECK(df_edit_set(&e, 0, scroll, df_int(2)) && df_edit_delete(&e, 0));
  CHECK(df_edit_apply(s, &e) == DF_OK && df_store_get(s, 0, width, &v) == DF_ABSENT &&
        df_store_get(s, 0, scroll, &v) == DF_ABSENT);
  CHECK(df_store_close(s, &err) == DF_OK);
  s = df_store_open_scoped(&opts, &err);
  CHECK(s && df_store_get(s, 0, width, &v) == DF_ABSENT);
  CHECK(df_store_close(s, &err) == DF_OK);
  clean(path);
  char legacy[] = "/tmp/datafriend-legacy-XXXXXX";
  CHECK(mkdtemp(legacy));
  opts.directory = legacy;
  s = df_store_open(&opts, &err);
  CHECK(s && df_edit_set(&e, 0, scroll, df_int(44)) && df_edit_apply(s, &e) == DF_OK &&
        df_store_close(s, &err) == DF_OK);
  CHECK(!df_store_open_scoped(&opts, &err) && err.size);
  df_free(err.data);
  s = df_store_open(&opts, &err);
  CHECK(s && number(s, 0, scroll) == 44 && df_store_close(s, &err) == DF_OK);
  df_edit_free(&e);
  clean(legacy);
}
static void expect_ids(df_watch *w, const uint32_t *ids, size_t n) {
  df_entities got = {0};
  CHECK(w && df_view_entities(w->result, 0, 0, &got) == DF_OK);
  CHECK(got.count == n && (!n || !memcmp(ids, got.data, n * sizeof(*ids))));
  const uint32_t *borrowed;
  size_t count;
  CHECK(df_range_ids(w->result, &borrowed, &count) == DF_OK && count == n);
  CHECK(!n || !memcmp(ids, borrowed, n * sizeof(*ids)));
  df_entities_free(&got);
}
/* Re-enter from a range callback and remove the watch on the next turn. */
static void move_again(void *p, df_view *v) {
  context *c = p;
  ++c->calls;
  if (c->calls == 2)
    CHECK(df_range_set(c->remove, df_int(40), df_int(60)) == DF_OK);
  if (c->calls == 3) {
    CHECK(df_view_valid(v));
    df_watch_remove(c->s, &c->remove);
  }
}
static void moving_ranges(void) {
  char path[] = "/tmp/datafriend-scroll-XXXXXX";
  CHECK(mkdtemp(path));
  df_buffer error = {0};
  df_store *s = df_store_open_scoped(&(df_options){path, "scroll", DF_BUFFERED, 1 << 24}, &error);
  const uint32_t y = DF_TRANSIENT | 1, title = DF_TRANSIENT | 2;
  CHECK(s && df_range_set(NULL, df_int(1), df_int(2)) == DF_ERROR);
  df_edit e = {0};
  for (uint32_t i = 1; i <= 64; i++) {
    CHECK(df_edit_set(&e, i, y, df_int(((i + 1) / 2) * 10)));
    CHECK(df_edit_set(&e, i, title, df_string_z("row")));
  }
  CHECK(df_edit_apply(s, &e) == DF_OK);
  df_match columns[] = {{df_var(0), y, df_var(1), true}, {df_var(0), title, df_var(2), true}};
  df_watch *source = df_watch_query(s, (df_query_spec){columns, 2, false}, (df_closure){0});
  CHECK(source && df_range_set(source, df_int(0), df_int(1)) == DF_ERROR);
  df_index *index = df_order(source->result, y);
  context c = {0};
  df_watch *w = df_watch_range(index, df_int(10), df_real(20), (df_closure){count, &c});
  CHECK(w && c.calls == 1);
  df_view *v = w->result;
  uint64_t token = w->id;
  const char *kept = df_view_text_z(v, 3, title);
  CHECK(kept && df_range_set(w, df_real(10), df_real(29.99)) == DF_OK && c.calls == 1);
  CHECK(df_range_set(w, df_int(20), df_int(30)) == DF_OK && c.calls == 2);
  CHECK(kept == df_view_text_z(v, 3, title) && !df_view_text_z(v, 1, title));
  CHECK(df_view_order_changed(v, 0, 0));
  expect_ids(w, (uint32_t[]){3, 4, 5, 6}, 4);
  df_buffer delta = {0};
  CHECK(!df_result_changes(v, &delta) && delta.size == 34 && !delta.data[0] && delta.data[1]);
  CHECK(delta.data[5] == 4 && delta.data[25] == 2);
  df_free(delta.data);
  CHECK(df_range_set(w, df_real(NAN), df_int(10)) == DF_ERROR);
  CHECK(df_range_set(w, df_int(0), df_real(INFINITY)) == DF_ERROR);
  CHECK(df_range_set(w, df_int(20), df_int(19)) == DF_ERROR);
  CHECK(df_range_set(w, df_bool(true), df_int(23)) == DF_ERROR && c.calls == 2);
  expect_ids(w, (uint32_t[]){3, 4, 5, 6}, 4);
  df_watch *prev = df_watch_relative(index, 4, -1, -1, (df_closure){0});
  CHECK(prev && df_range_set(prev, df_int(-2), df_int(1)) == DF_ERROR);
  expect_ids(prev, (uint32_t[]){3}, 1);
  df_watch_remove(s, &prev);
  /* A silent bounds change still determines which subsequent edits enter. */
  CHECK(df_range_set(w, df_int(19), df_real(31.5)) == DF_OK && c.calls == 2);
  CHECK(df_edit_set(&e, 65, y, df_int(-3)) && df_edit_set(&e, 65, title, df_string_z("before")) &&
        df_edit_apply(s, &e) == DF_OK && c.calls == 2);
  CHECK(df_range_set(w, df_int(20), df_real(31.5)) == DF_OK && c.calls == 2);
  CHECK(df_edit_set(&e, 66, y, df_real(31.5)) && df_edit_set(&e, 66, title, df_string_z("edge")) &&
        df_edit_apply(s, &e) == DF_OK && c.calls == 3);
  expect_ids(w, (uint32_t[]){3, 4, 5, 6, 66}, 5);
  CHECK(df_range_set(w, df_int(-30), df_int(-29)) == DF_OK && c.calls == 4);
  CHECK(df_range_set(w, df_int(340), df_int(341)) == DF_OK && c.calls == 4);
  expect_ids(w, NULL, 0);
  CHECK(df_edit_delete(&e, 65) && df_edit_delete(&e, 66) && df_edit_apply(s, &e) == DF_OK);
  CHECK(df_range_set(w, df_int(10), df_int(10)) == DF_OK && c.calls == 5);
  df_watch_remove(s, &source);
  /* On any failed growth the caller still has the old range and result. */
  for (int n = 0; n < 64; ++n) {
    df_test_allocation_failure(n);
    df_status status = df_range_set(w, df_int(0), df_int(400));
    df_test_allocation_failure(-1);
    if (status == DF_OK)
      break;
    CHECK(c.calls == 5 && df_view_size(v) == 4);
    expect_ids(w, (uint32_t[]){1, 2}, 2);
  }
  CHECK(c.calls == 6 && df_view_size(v) == 128);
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
    CHECK(df_range_set(w, df_int(low), df_int(high)) == DF_OK);
    expect_ids(w, expected, n);
    CHECK(df_view_size(v) == n * 2 && w->id == token && w->result == v);
    for (size_t j = 0; j < n; ++j)
      CHECK(df_view_text_z(v, expected[j], title));
  }
  CHECK(df_store_watch_count(s) == 1 && !df_revision(s));
  context nested = {.s = s};
  nested.remove = df_watch_range(index, df_int(0), df_int(10), (df_closure){move_again, &nested});
  df_budget budget = {0};
  df_store_set_budget(s, &budget);
  CHECK(df_range_set(nested.remove, df_int(20), df_int(30)) == DF_OK);
  CHECK(nested.calls == 2 && df_propagate(s));
  expect_ids(nested.remove, (uint32_t[]){7, 8, 9, 10, 11, 12}, 6);
  budget.remaining_us = 1000000;
  CHECK(!df_propagate(s) && nested.calls == 3 && !nested.remove);
  df_store_set_budget(s, NULL);
  df_watch_remove(s, &w);
  df_edit_free(&e);
  CHECK(df_store_close(s, &error) == DF_OK);
  clean(path);
}
static void ranges(void) {
  char path[] = "/tmp/datafriend-range-XXXXXX";
  CHECK(mkdtemp(path));
  df_buffer err = {0};
  df_store *s = df_store_open_scoped(&(df_options){path, "range", DF_BUFFERED, 1 << 24}, &err);
  CHECK(s);
  const uint32_t y = DF_LOCAL | 1, title = DF_ATTR_TITLE;
  df_match m[] = {{df_var(0), y, df_var(1), true}, {df_var(0), title, df_var(2), true}};
  df_query_spec spec = {m, 2, false};
  df_watch *source = df_watch_query(s, spec, (df_closure){0});
  df_watch *alias = df_watch_query(s, spec, (df_closure){0});
  df_index *idx = df_order(source->result, y);
  CHECK(idx && idx == df_order(alias->result, y) && !df_order(source->result, DF_ATTR_DONE));
  uint32_t at = 0;
  CHECK(df_index_at(idx, 0, &at) == DF_ERROR);
  size_t rank;
  CHECK(df_index_rank(idx, 1, &rank) == DF_ERROR);
  CHECK(df_index_enable(idx) == DF_OK && df_index_count(idx) == 0);
  CHECK(df_index_rank(idx, 1, &rank) == DF_ABSENT);
  const uint32_t *not_range;
  size_t count_ids;
  CHECK(df_range_ids(source->result, &not_range, &count_ids) == DF_ERROR);
  CHECK(!df_watch_range(idx, df_int(2), df_int(1), (df_closure){0}));
  CHECK(!df_watch_relative(idx, 1, 2, -1, (df_closure){0}));
  context c = {0}, p = {0};
  df_watch *fixed = df_watch_range(idx, df_int(10), df_real(20.5), (df_closure){count, &c});
  df_watch *prev = df_watch_relative(idx, 2, -1, -1, (df_closure){count, &p});
  df_watch *window = df_watch_relative(idx, 2, -1, 1, (df_closure){0});
  CHECK(c.calls == 1 && p.calls == 1);
  CHECK(df_index_at(idx, -1, &at) == DF_ABSENT);
  expect_ids(prev, NULL, 0);
  df_edit e = {0};
  for (uint32_t id = 1; id <= 4; ++id) {
    CHECK(df_edit_set(&e, id, y, id == 2 ? df_real(20.5) : df_int(id == 4 ? 10 : id * 10)));
    CHECK(df_edit_set(&e, id, title, df_string_z("a")));
  }
  CHECK(df_edit_apply(s, &e) == DF_OK);
  expect_ids(fixed, (uint32_t[]){1, 4, 2}, 3);
  CHECK(df_index_at(idx, 0, &at) == DF_OK && at == 1);
  CHECK(df_index_at(idx, -1, &at) == DF_OK && at == 3);
  CHECK(df_index_count(idx) == 4 && df_index_rank(idx, 4, &rank) == DF_OK && rank == 1);
  CHECK(df_index_at(idx, -3, &at) == DF_OK && at == 4);
  CHECK(df_index_at(idx, 4, &at) == DF_ABSENT && df_index_at(idx, INT64_MIN, &at) == DF_ABSENT);
  expect_ids(prev, (uint32_t[]){4}, 1);
  expect_ids(window, (uint32_t[]){4, 2, 3}, 3);
  CHECK(c.calls == 2 && p.calls == 2 && !df_view_text_z(prev->result, 1, title));
  CHECK(df_edit_set(&e, 3, title, df_string_z("outside")) && df_edit_apply(s, &e) == DF_OK);
  CHECK(c.calls == 2 && p.calls == 2);
  CHECK(df_edit_set(&e, 4, title, df_string_z("inside")) && df_edit_apply(s, &e) == DF_OK);
  CHECK(c.calls == 3 && p.calls == 3 && !strcmp(df_view_text_z(prev->result, 4, title), "inside"));
  CHECK(df_edit_set(&e, 4, title, df_string_z("handled")) &&
        df_edit_apply_except(s, &e, &prev->id, 1) == DF_OK);
  CHECK(c.calls == 4 && p.calls == 3 && !strcmp(df_view_text_z(prev->result, 4, title), "handled"));
  CHECK(df_edit_set(&e, 2, y, df_int(50)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(p.calls == 4);
  expect_ids(prev, (uint32_t[]){3}, 1);
  expect_ids(window, (uint32_t[]){3, 2}, 2);
  CHECK(df_index_at(idx, -1, &at) == DF_OK && at == 2);
  expect_ids(fixed, (uint32_t[]){1, 4}, 2);
  df_test_commit_failure(s);
  CHECK(df_edit_delete(&e, 2) && df_edit_apply(s, &e) == DF_ERROR);
  expect_ids(prev, (uint32_t[]){3}, 1);
  CHECK(df_edit_delete(&e, 2) && df_edit_apply(s, &e) == DF_OK);
  expect_ids(prev, NULL, 0);
  CHECK(df_edit_set(&e, 2, y, df_int(40)) && df_edit_set(&e, 2, title, df_string_z("back")) &&
        df_edit_apply(s, &e) == DF_OK);
  expect_ids(prev, (uint32_t[]){3}, 1);
  df_watch_remove(s, &source);
  df_watch_remove(s, &alias);
  CHECK(df_edit_unset(&e, 3, title) && df_edit_apply(s, &e) == DF_OK);
  expect_ids(prev, (uint32_t[]){4}, 1);
  CHECK(df_edit_set(&e, 1, y, df_int(INT64_MAX)) && df_edit_set(&e, 4, y, df_real(0x1p63)) &&
        df_edit_apply(s, &e) == DF_OK);
  df_watch *exact = df_watch_range(idx, df_int(INT64_MAX), df_int(INT64_MAX), (df_closure){0});
  expect_ids(exact, (uint32_t[]){1}, 1);
  df_watch_remove(s, &exact);
  /* Numeric keys may disappear without the entity leaving the source view. */
  CHECK(df_edit_set(&e, 1, y, df_string_z("no position")) && df_edit_set(&e, 4, y, df_int(-10)) &&
        df_edit_apply(s, &e) == DF_OK);
  expect_ids(window, (uint32_t[]){4, 2}, 2);
  df_watch *next = df_watch_relative(idx, 4, 1, 1, (df_closure){0});
  expect_ids(next, (uint32_t[]){2}, 1);
  CHECK(!df_order(next->result, y));
  df_view *snapshot = next->result;
  df_view_retain(snapshot);
  df_watch_remove(s, &next);
  CHECK(df_edit_set(&e, 1, y, df_int(0)) && df_edit_apply(s, &e) == DF_OK);
  expect_ids(prev, (uint32_t[]){1}, 1);
  df_entities retained = {0};
  CHECK(df_view_entities(snapshot, 0, 0, &retained) == DF_OK && retained.count == 1 &&
        retained.data[0] == 2);
  df_entities_free(&retained);
  df_view_release(snapshot);
  df_watch_remove(s, &window);
  df_watch_remove(s, &prev);
  df_watch_remove(s, &fixed);
  CHECK(!df_store_watch_count(s));
  source = df_watch_query(s, spec, (df_closure){0});
  idx = df_order(source->result, y);
  CHECK(df_index_enable(idx) == DF_OK && df_index_count(idx) == 3);
  CHECK(df_index_rank(idx, 4, &rank) == DF_OK && rank == 0);
  for (uint32_t id = 1; id <= 5000; ++id) {
    CHECK(df_edit_set(&e, id, y, df_int(id)));
    CHECK(df_edit_set(&e, id, title, df_string_z("test")));
  }
  CHECK(df_edit_apply(s, &e) == DF_OK);
  context many = {0};
  for (uint32_t id = 1; id <= 5000; ++id)
    CHECK(df_watch_relative(idx, id, -1, -1, (df_closure){count, &many}));
  CHECK(many.calls == 5000);
  CHECK(df_edit_set(&e, 1234, title, df_string_z("edited")) && df_edit_apply(s, &e) == DF_OK);
  CHECK(many.calls == 5001);
  CHECK(df_edit_set(&e, 1234, y, df_int(6000)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(many.calls == 5003);
  for (uint32_t id = 1; id <= 5000; ++id)
    CHECK(df_edit_set(&e, id, y, df_int(6000 - id)));
  CHECK(df_edit_apply(s, &e) == DF_OK && many.calls == 10003);
  df_edit_free(&e);
  CHECK(df_store_close(s, &err) == DF_OK);
  clean(path);
}
typedef struct {
  df_store *store;
  uint32_t input, output;
  unsigned calls;
  int64_t limit;
  unsigned *direct;
} reaction;

static void react(void *ctx, df_view *v) {
  reaction *r = ctx;
  if (!df_view_size(v))
    return;
  ++r->calls;
  int64_t value = number(r->store, 0, r->input);
  if (!r->output || value >= r->limit)
    return;
  df_edit e = {0};
  CHECK(df_edit_set(&e, 0, r->output, df_int(value + 1)));
  CHECK(df_edit_apply(r->store, &e) == DF_OK);
  if (r->direct)
    CHECK(*r->direct == 1);
  df_edit_free(&e);
}
static void propagation(void) {
  char path[] = "/tmp/datafriend-callback-XXXXXX";
  CHECK(mkdtemp(path));
  df_buffer err = {0};
  df_options opts = {path, "callbacks", DF_BUFFERED, 1 << 24};
  df_store *s = df_store_open_scoped(&opts, &err);
  CHECK(s);
  df_budget budget = {1000000};
  df_store_set_budget(s, &budget);
  uint32_t a = DF_TRANSIENT | 1, b = DF_TRANSIENT | 2;
  reaction first = {.store = s, .input = a, .output = b, .limit = 10};
  reaction second = {.store = s, .input = b};
  context sibling = {0}, removed = {0};
  df_watch *x = df_watch_entity(s, 0, &a, 1, (df_closure){react, &first});
  df_watch *y = df_watch_entity(s, 0, &b, 1, (df_closure){react, &second});
  df_watch *z = df_watch_entity(s, 0, &b, 1, (df_closure){count, &sibling});
  df_watch *gone = df_watch_entity(s, 0, &b, 1, (df_closure){count, &removed});
  CHECK(x && y && z && gone && sibling.calls == 1 && removed.calls == 1);
  df_edit e = {0};
  first.direct = &second.calls;
  CHECK(df_edit_set(&e, 0, a, df_int(1)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(first.calls == 1 && second.calls == 1 && sibling.calls == 2 && removed.calls == 2);
  first.direct = NULL;
  /* Only the follow-up callbacks are delayed. The write is already committed. */
  budget.remaining_us = 0;
  CHECK(df_edit_set(&e, 0, a, df_int(2)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(number(s, 0, b) == 3 && first.calls == 2 && second.calls == 1 && df_propagate(s));
  df_watch_remove(s, &gone);
  budget.remaining_us = 1000000;
  CHECK(!df_propagate(s) && second.calls == 2 && sibling.calls == 3 && removed.calls == 2);
  CHECK(!df_propagate(s) && second.calls == 2);
  df_watch_remove(s, &y);
  df_watch_remove(s, &z);
  /* A feedback loop must yield without growing the C stack indefinitely. */
  first.output = a;
  first.limit = INT64_MAX;
  budget.remaining_us = 100;
  CHECK(df_edit_set(&e, 0, a, df_int(0)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(!budget.remaining_us && df_propagate(s));
  int64_t stopped = number(s, 0, a);
  CHECK(stopped > 0);
  first.limit = stopped + 500;
  budget.remaining_us = 1000000;
  CHECK(!df_propagate(s) && number(s, 0, a) == first.limit);
  CHECK(df_revision(s) == 0);
  df_watch_remove(s, &x);
  df_edit_free(&e);
  CHECK(df_store_close(s, &err) == DF_OK);
  clean(path);
}
static void namespaces(void) {
  char path[] = "/tmp/datafriend-namespaces-XXXXXX";
  CHECK(mkdtemp(path));
  df_buffer err = {0};
  df_database *db = df_database_open(path, DF_ASYNC, 1 << 24, &err);
  CHECK(db && !df_namespace_open(db, "", &err));
  df_free(err.data);
  df_store *a = df_namespace_open(db, "calendar", &err);
  df_store *b = df_namespace_open(db, "calendar-2", &err);
  CHECK(a && b && a != b && df_store_is_scoped(a) && df_store_is_scoped(b));
  CHECK(df_namespace_open(db, "calendar", &err) == a);
  CHECK(df_store_close(a, &err) == DF_ERROR);
  df_free(err.data);
  const uint32_t shared = DF_ATTR_ORDER, local = DF_LOCAL | 1, temp = DF_TRANSIENT | 1;
  df_edit e = {0};
  CHECK(df_edit_create(&e, a) == 1 && df_edit_apply(b, &e) == DF_ERROR);
  for (unsigned i = 0; i < 2; ++i) {
    df_store *s = i ? b : a;
    CHECK(df_edit_create(&e, s) == 1);
    CHECK(df_edit_set(&e, 1, shared, df_int(10 + i)));
    CHECK(df_edit_set(&e, 1, local, df_int(20 + i)));
    CHECK(df_edit_set(&e, 1, temp, df_int(30 + i)));
    CHECK(df_edit_apply(s, &e) == DF_OK);
  }
  CHECK(number(a, 1, temp) == 30 && number(b, 1, temp) == 31);
  CHECK(df_edit_create(&e, b) == 2 && df_edit_apply(b, &e) == DF_OK);
  df_view *snapshot = df_query_once(a, (df_query_spec){.all = true});
  CHECK(snapshot && df_view_size(snapshot) == 3);
  /* The callback edits b while a still has the environment's only writer. */
  context c = {.s = b};
  df_watch *w = df_watch_entity(a, 1, &local, 1, (df_closure){count, &c});
  CHECK(w && c.calls == 1 && df_local_batch_begin(a) == DF_OK);
  CHECK(df_local_batch_begin(b) == DF_ERROR && df_database_close(db, &err) == DF_ERROR);
  df_free(err.data);
  c.mutate = true;
  CHECK(df_edit_set(&e, 1, local, df_int(22)) && df_edit_apply(a, &e) == DF_OK);
  CHECK(c.calls == 2 && number(b, 1, shared) == 999 && number(a, 1, shared) == 10);
  CHECK(df_revision(a) == 1 && df_revision(b) == 2);
  CHECK(df_edit_set(&e, 1, local, df_int(23)) && df_edit_apply(a, &e) == DF_OK);
  df_test_commit_failure(a);
  CHECK(df_edit_set(&e, 1, shared, df_int(77)) && df_edit_apply(b, &e) == DF_ERROR);
  CHECK(number(a, 1, local) == 22 && number(b, 1, shared) == 999);
  CHECK(df_local_batch_end(a) == DF_OK);
  df_watch_remove(a, &w);
  df_watch_remove(b, &c.added);
  CHECK(df_store_flush(b) == DF_OK && df_test_flush_attempts(a) > 0);
  df_network *network = df_network_open("127.0.0.1", 7777, &err);
  char key[65] = {0};
  memset(key, 'a', 64);
  df_store *remote = df_namespace_open(db, key, &err);
  CHECK(network && remote && df_network_follow(network, remote, &err));
  CHECK(df_database_close(db, &err) == DF_ERROR && number(a, 1, local) == 22);
  df_free(err.data);
  df_network_close(network);
  CHECK(df_database_close(db, &err) == DF_OK);
  df_value value;
  CHECK(df_view_get(snapshot, 1, temp, &value) == DF_OK);
  df_view_release(snapshot);
  df_options o = {path, "calendar", DF_BUFFERED, 1 << 24};
  CHECK(!df_store_open(&o, &err));
  df_free(err.data);
  db = df_database_open(path, DF_BUFFERED, 1 << 24, &err);
  CHECK(db);
  b = df_namespace_open(db, "calendar-2", &err);
  a = df_namespace_open(db, "calendar", &err);
  CHECK(a && b && number(a, 1, local) == 22 && number(b, 1, local) == 21);
  CHECK(number(a, 1, shared) == 10 && number(b, 1, shared) == 999);
  CHECK(df_store_get(a, 1, temp, &value) == DF_ABSENT);
  CHECK(df_edit_create(&e, b) == 3);
  df_edit_clear(&e);
  CHECK(df_edit_create(&e, a) == 2 && df_edit_delete(&e, 1) && df_edit_apply(a, &e) == DF_OK);
  CHECK(number(b, 1, shared) == 999 && number(b, 1, local) == 21);
  for (unsigned i = 0; i < 300; ++i) {
    char name[32];
    snprintf(name, sizeof(name), "workspace-%u", i);
    df_store *s = df_namespace_open(db, name, &err);
    CHECK(s && df_edit_set(&e, 1, shared, df_int(i)) && df_edit_apply(s, &e) == DF_OK);
  }
  df_edit_free(&e);
  CHECK(df_database_close(db, &err) == DF_OK);
  db = df_database_open(path, DF_BUFFERED, 1 << 24, &err);
  CHECK(db && number(df_namespace_open(db, "workspace-299", &err), 1, shared) == 299);
  CHECK(number(df_namespace_open(db, "workspace-0", &err), 1, shared) == 0);
  CHECK(df_store_get(df_namespace_open(db, "calendar", &err), 1, shared, &value) == DF_ABSENT);
  CHECK(df_database_close(db, &err) == DF_OK);
  clean(path);

  df_store *legacy = df_store_open_scoped(&o, &err);
  CHECK(legacy && df_store_close(legacy, &err) == DF_OK);
  CHECK(!df_database_open(path, DF_BUFFERED, 1 << 24, &err));
  df_free(err.data);
  legacy = df_store_open(&o, &err);
  CHECK(legacy && df_store_close(legacy, &err) == DF_OK);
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
  df_options options = {path, "native", DF_BUFFERED, 1 << 24};
  df_buffer error = {0};
  df_store *s = df_store_open(&options, &error);
  if (!s)
    fprintf(stderr, "%.*s\n", (int)error.size, error.data);
  CHECK(s);
  df_free(error.data);
  df_match q[] = {{df_var(0), DF_ATTR_TITLE, df_var(1), true},
                  {df_var(0), DF_ATTR_ORDER, df_var(2), true}};
  df_query_spec spec = {q, 2, false};
  context c = {s, NULL, NULL, 0, false};
  df_watch *w = df_watch_query(s, spec, (df_closure){count, &c});
  CHECK(w && c.calls == 1);
  c.remove = df_watch_query(s, spec, (df_closure){0});
  CHECK(c.remove && c.remove->result == w->result);
  df_edit e = {0};
  uint32_t id = df_edit_create(&e, s);
  CHECK(id == 1);
  char text[] = "first";
  CHECK(df_edit_set(&e, id, DF_ATTR_TITLE, df_string_z(text)));
  text[0] = 'X'; /* Builder owns its input. */
  CHECK(df_edit_set(&e, id, DF_ATTR_ORDER, df_int(7)));
  c.mutate = true;
  CHECK(df_edit_apply(s, &e) == DF_OK && c.calls == 3 && !c.remove && c.added);
  CHECK(number(s, 1, DF_ATTR_ORDER) == 999);
  df_value b; df_slice t;
  CHECK(df_store_get(s, 1, DF_ATTR_TITLE, &b) == DF_OK);
  CHECK(df_value_text(b, &t) == DF_OK && t.size == 5 && !memcmp(t.data, "first", 5));
  CHECK(df_borrow_encoded(b).size == 10 && t.data[5] == 0);
  CHECK(df_store_text_z(s, 1, DF_ATTR_TITLE) == (const char *)t.data);
  CHECK(df_view_text_z(w->result, 1, DF_ATTR_TITLE) == (const char *)t.data);
  CHECK(!df_view_text_z(w->result, 1, DF_ATTR_ORDER));
  df_view *snapshot = df_query_once(s, spec);
  CHECK(snapshot && snapshot != w->result);
  CHECK(df_store_watch_count(s) == 2);
  CHECK(df_edit_retract(&e, 1, DF_ATTR_TITLE, df_string_z("wrong")));
  CHECK(df_edit_apply(s, &e) == DF_OK && c.calls == 3);
  CHECK(df_edit_set(&e, 1, DF_ATTR_ORDER, df_int(8)));
  CHECK(df_edit_apply(s, &e) == DF_OK && c.calls == 4);
  CHECK(df_view_order_changed(w->result, DF_ATTR_ORDER, 0));
  uint32_t only;
  CHECK(df_view_single_change(w->result, DF_ATTR_ORDER, &only) && only == 1);
  CHECK(!df_view_single_change(w->result, DF_ATTR_TITLE, &only));
  CHECK(!df_view_order_changed(w->result, 0, 0));
  int64_t n;
  CHECK(df_view_get(snapshot, 1, DF_ATTR_ORDER, &b) == DF_OK);
  CHECK(df_value_int(b, &n) == DF_OK && n == 999);
  /* Populating a nonempty view must not count as a change in the next edit. */
  context filtered = {0};
  df_match filter[] = {{df_var(0), DF_ATTR_TITLE, df_var(1), true},
                       {df_var(0), DF_ATTR_ORDER, df_int(8), false}};
  df_watch *subset =
      df_watch_query(s, (df_query_spec){filter, 2, false}, (df_closure){count, &filtered});
  CHECK(subset && filtered.calls == 1);
  CHECK(df_edit_set(&e, 0, DF_ATTR_TITLE, df_string_z("outside filter")));
  CHECK(df_edit_apply(s, &e) == DF_OK && filtered.calls == 1);
  CHECK(df_edit_unset(&e, 0, DF_ATTR_TITLE));
  CHECK(df_edit_apply(s, &e) == DF_OK && filtered.calls == 1);
  df_watch_remove(s, &subset);
  /* Set/unset/delete/retract are evaluated in batch order. */
  CHECK(df_edit_unset(&e, 1, DF_ATTR_ORDER));
  CHECK(df_edit_set(&e, 1, DF_ATTR_ORDER, df_int(9)));
  CHECK(df_edit_delete(&e, 1));
  CHECK(df_edit_set(&e, 1, DF_ATTR_ORDER, df_int(10)));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  CHECK(number(s, 1, DF_ATTR_ORDER) == 10);
  CHECK(df_store_get(s, 1, DF_ATTR_TITLE, &b) == DF_ABSENT);
  CHECK(!df_view_text_z(w->result, 1, DF_ATTR_TITLE));
  CHECK(df_view_order_changed(w->result, 0, 0));
  CHECK(!strcmp(df_view_text_z(snapshot, 1, DF_ATTR_TITLE), "first"));
  CHECK(df_edit_set(&e, 1, DF_ATTR_TITLE, df_string_z("")));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  CHECK(!strcmp(df_view_text_z(w->result, 1, DF_ATTR_TITLE), ""));
  CHECK(df_edit_set(&e, 1, DF_ATTR_TITLE, df_string("a\0b", 3)));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  CHECK(df_view_get(w->result, 1, DF_ATTR_TITLE, &b) == DF_OK && df_borrow_encoded(b).size == 8);
  CHECK(df_value_text(b, &t) == DF_OK && t.size == 3 && !memcmp(t.data, "a\0b", 4));
  CHECK(df_edit_set(&e, 1, DF_ATTR_TITLE, df_string_z("restored")));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  /* Counter and fields roll back together on a failed commit. */
  id = df_edit_create(&e, s);
  CHECK(id == 2);
  CHECK(df_edit_set(&e, id, DF_ATTR_ORDER, df_int(20)));
  df_test_commit_failure(s);
  CHECK(df_edit_apply(s, &e) == DF_ERROR);
  CHECK(df_store_get(s, 2, DF_ATTR_ORDER, &b) == DF_ABSENT);
  CHECK(df_edit_create(&e, s) == 2);
  CHECK(df_edit_apply(s, &e) == DF_OK); /* Counter-only create persists. */
  CHECK(df_edit_create(&e, s) == 3);
  df_edit_clear(&e);
  /* Another batch cannot silently take a reserved ID. */
  CHECK(df_edit_create(&e, s) == 3);
  df_edit other = {0};
  CHECK(df_edit_create(&other, s) == 3);
  CHECK(df_edit_apply(s, &other) == DF_OK);
  CHECK(df_edit_apply(s, &e) == DF_ERROR);
  df_edit_free(&other);
  /* Enumeration reuses Datafriend-owned buffers once capacity is sufficient. */
  df_entities ids = {0};
  CHECK(df_view_entities(w->result, DF_ATTR_ORDER, 0, &ids) == DF_OK);
  CHECK(ids.count == 1 && ids.data[0] == 1);
  df_test_allocation_failure(0);
  CHECK(df_view_entities(w->result, DF_ATTR_ORDER, 0, &ids) == DF_OK);
  df_test_allocation_failure(-1);
  df_entities_free(&ids);
  /* Every allocation failure leaves committed values readable through the
   * same retained watch and makes a later edit usable again. */
  bool succeeded = false;
  for (int fail = 0; fail < 160; ++fail) {
    CHECK(df_edit_set(&e, 1, DF_ATTR_ORDER, df_int(100)));
    df_test_allocation_failure(fail);
    df_status status = df_edit_apply(s, &e);
    df_test_allocation_failure(-1);
    CHECK(df_view_valid(w->result));
    CHECK(number(s, 1, DF_ATTR_ORDER) == (status == DF_OK ? 100 : 10));
    if (status == DF_OK) {
      succeeded = true;
      break;
    }
  }
  CHECK(succeeded);
  /* Native joins and constants use the same planner as the wire adapter. */
  CHECK(df_edit_set(&e, 1, DF_ATTR_PARENT, df_entity(5)));
  CHECK(df_edit_set(&e, 5, DF_ATTR_TITLE, df_string_z("parent")));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  df_match join[] = {{df_entity(1), DF_ATTR_PARENT, df_var(0), false},
                     {df_var(0), DF_ATTR_TITLE, df_string_z("parent"), true}};
  df_view *joined = df_query_once(s, (df_query_spec){join, 2, false});
  CHECK(joined);
  CHECK(df_view_get(joined, 5, DF_ATTR_TITLE, &b) == DF_OK);
  df_view_release(joined);
  /* Invalid values fail the entire batch. */
  CHECK(df_edit_set(&e, 1, DF_ATTR_ORDER, df_int(200)));
  CHECK(!df_edit_set(&e, 1, 0, df_int(0)));
  CHECK(df_edit_apply(s, &e) == DF_ERROR && number(s, 1, DF_ATTR_ORDER) == 100);
  df_edit_free(&e);
  df_view_retain(w->result);
  df_view *retained = w->result;
  df_watch_remove(s, &w);
  df_watch_remove(s, &c.added);
  CHECK(df_store_watch_count(s) == 0);
  CHECK(df_store_close(s, &error) == DF_OK);
  df_free(error.data);
  CHECK(df_view_get(retained, 1, DF_ATTR_ORDER, &b) == DF_OK);
  df_view_release(retained);
  df_view_release(snapshot);
  s = df_store_open(&options, &error);
  CHECK(s);
  df_free(error.data);
  CHECK(df_edit_create(&e, s) == 6);
  df_edit_free(&e);
  CHECK(df_store_close(s, &error) == DF_OK);
  df_free(error.data);
  clean(path);
  puts("PASS direct C API: atomic batches, IDs, snapshots, watches, joins, allocation failures");
  return 0;
}
