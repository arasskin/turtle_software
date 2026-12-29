#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend/ipc.h"
#include "datafriend/borrow.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#define CHECK(x)                                                                                   \
  do {                                                                                             \
    if (!(x)) {                                                                                    \
      fprintf(stderr, "pid %d line %d: %s\n", getpid(), __LINE__, #x);                             \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)
static void signal_peer(int fd) { CHECK(write(fd, "!", 1) == 1); }
static void wait_peer(int fd) {
  char b;
  CHECK(read(fd, &b, 1) == 1);
}
static int64_t number(df_view *v, unsigned e, unsigned a) {
  df_value value;
  int64_t n;
  CHECK(df_view_get(v, e, a, &value) == DF_OK && df_value_int(value, &n) == DF_OK);
  return n;
}
static df_store *connect_store(int fd, const char *name) {
  df_buffer err = {0};
  df_store *s = df_store_connect(fd, name, &err);
  if (!s)
    fprintf(stderr, "%.*s\n", (int)err.size, err.data);
  CHECK(s && df_store_is_scoped(s));
  return s;
}
typedef struct {
  df_store *s;
  df_watch *other;
  unsigned calls;
} state;
static void callback(void *ctx, df_view *v) {
  state *c = ctx;
  ++c->calls;
  if (c->calls == 2) {
    CHECK(!strcmp(df_view_text_z(v, 1, 1), "changed"));
    CHECK(number(c->other->result, 1, 2) == 45);
    df_edit e = {0};
    CHECK(df_set(&e, 1, 2, df_int(46)) && df_edit_apply(c->s, &e) == DF_OK);
    CHECK(number(c->other->result, 1, 2) == 46);
    df_edit_free(&e);
  }
}
static df_view *expect_origin(df_namespace_watch *w, size_t *i, const char *expected) {
  df_view *v = df_namespaces_next(w, i);
  const uint8_t *name;
  size_t size;
  CHECK(v);
  df_view_namespace(v, &name, &size);
  CHECK(size == strlen(expected) && !memcmp(name, expected, size));
  return v;
}
static void changed(void *context, df_namespace_watch *w) {
  CHECK(w);
  ++*(unsigned *)context;
}
static bool window(void *context, const char *name) {
  (void)context;
  return !strncmp(name, "w-", 2);
}
static void local_namespaces(df_database *db, df_store *s) {
  char text[] = "offer";
  df_match clauses[] = {{df_entity(2), 1, df_string_z(text), true},
                        {df_entity(2), 2, df_var(0), DF_PULL}};
  unsigned count = 0;
  /* Invalid pulls must fail even when the name filter initially matches nothing. */
  CHECK(!df_watch_namespaces(s, (df_query_spec){clauses + 1, 1, false},
                             (df_namespace_options){window, changed, &count}));
  df_namespace_watch *w = df_watch_namespaces(s, (df_query_spec){clauses, 2, false},
                                               (df_namespace_options){window, changed, &count});
  CHECK(w && count == 1 && !df_store_watch_count(s));
  memset(text, 0, sizeof text);
  memset(clauses, 0, sizeof clauses);
  df_buffer err = {0};
  CHECK(df_database_close(db, &err) == DF_ERROR);
  df_free(err.data);
  df_store *b = df_namespace_open(db, "w-b", &err);
  df_edit e = {0};
  CHECK(b && df_set(&e, 2, 1, df_string_z("offer")) && df_set(&e, 2, 2, df_int(33)));
  CHECK(df_edit_apply(b, &e) == DF_OK && df_namespaces_poll(w) == DF_OK && count == 2);
  size_t i = 0;
  df_view *first = expect_origin(w, &i, "w-b");
  CHECK(number(first, 2, 2) == 33 && !df_namespaces_next(w, &i));
  CHECK(df_namespaces_poll(w) == DF_OK && count == 2);
  df_store *a = df_namespace_open(db, "w-a", &err);
  CHECK(a && df_set(&e, 2, 1, df_string_z("offer")) && df_edit_apply(a, &e) == DF_OK);
  CHECK(df_set(&e, 2, 2, df_int(42)) && df_edit_apply(b, &e) == DF_OK);
  CHECK(number(first, 2, 2) == 42);
  CHECK(df_namespaces_poll(w) == DF_OK && count == 3);
  i = 0;
  CHECK(df_view_size(expect_origin(w, &i, "w-a")) == 1);
  CHECK(expect_origin(w, &i, "w-b") == first && !df_namespaces_next(w, &i));
  CHECK(df_edit_delete(&e, 2) && df_edit_apply(a, &e) == DF_OK);
  CHECK(df_namespaces_poll(w) == DF_OK && count == 4);
  i = 0;
  CHECK(expect_origin(w, &i, "w-b") == first && !df_namespaces_next(w, &i));
  df_namespaces_remove(&w);
  CHECK(!w && !df_store_watch_count(a) && !df_store_watch_count(b));
  df_edit_free(&e);
}
static const uint8_t large[432000] = {17, [431999] = 93};
static void check_large(df_view *view) {
  df_value encoded; df_slice payload;
  CHECK(df_view_get(view, 1, DF_LOCAL | 2, &encoded) == DF_OK);
  CHECK(df_value_bytes(encoded, &payload) == DF_OK && payload.size == sizeof large);
  CHECK(!memcmp(payload.data, large, sizeof large));
}
static void writer(int fd, int sync) {
  df_store *s = connect_store(fd, "calendar");
  df_buffer err = {0};
  df_buffer names = {0};
  CHECK(df_store_namespaces(s, &names) == DF_OK);
  const char expected[] = "archive\0calendar\0desktop";
  CHECK(names.size == sizeof expected && !memcmp(names.data, expected, names.size));
  df_free(names.data);
  df_match field = {df_entity(1), 1, df_var(0), true};
  df_query_spec q = {&field, 1, false};
  df_namespace_watch *group = df_watch_namespaces(s, q, (df_namespace_options){0});
  df_namespace_watch *again = df_watch_namespaces(s, q, (df_namespace_options){0});
  CHECK(group && again);
  size_t pos = 0;
  CHECK(number(expect_origin(group, &pos, "archive"), 1, 1) == 1);
  CHECK(!strcmp(df_view_text_z(expect_origin(group, &pos, "calendar"), 1, 1), "initial"));
  CHECK(!strcmp(df_view_text_z(expect_origin(group, &pos, "desktop"), 1, 1), "desktop"));
  CHECK(!df_namespaces_next(group, &pos));
  df_namespaces_remove(&group);
  df_store *archive = df_store_sibling(s, "archive", &err);
  CHECK(archive && df_store_close(archive, &err) == DF_ERROR);
  df_free(err.data);
  df_namespaces_remove(&again);
  df_view *saved = df_query_once(archive, (df_query_spec){.all = true});
  CHECK(saved && df_view_size(saved) == 8192 && number(saved, 8192, 1) == 8192);
  df_view_release(saved);
  CHECK(df_store_close(archive, &err) == DF_OK);
  CHECK(!df_store_sibling(s, "missing", &err));
  df_free(err.data);
  df_store *other = df_store_sibling(s, "desktop", &err);
  CHECK(other && !strcmp(df_store_text_z(other, 1, 1), "desktop"));
  CHECK(!strcmp(df_store_text_z(other, 1, DF_LOCAL | 1), "local"));
  CHECK(!strcmp(df_store_text_z(other, 1, DF_TRANSIENT | 1), "transient"));
  df_edit e = {0};
  CHECK(df_edit_delete(&e, 1) && df_edit_apply(other, &e) == DF_ERROR);
  CHECK(df_store_close(other, &err) == DF_OK);
  wait_peer(sync);
  CHECK(df_set(&e, 1, 1, df_string_z("fail")) && df_edit_apply(s, &e) == DF_ERROR);
  CHECK(strstr(df_store_error(s), "injected commit failure"));
  df_producer producer = df_producer_begin(s, &e, 1);
  CHECK(df_producer_set(producer, 1, 88, df_int(8)) &&
        df_producer_set(producer, 1, 89, df_int(9)) && df_producer_apply(producer));
  CHECK(df_edit_apply(s, &e) == DF_OK);
  df_value outputs;
  CHECK(df_store_get(s, 1, DF_OUTPUTS, &outputs) == DF_OK && df_value_count(outputs) == 2);
  CHECK(df_producer_apply(df_producer_begin(s, &e, 1)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(df_store_get(s, 1, 88, &outputs) == DF_ABSENT &&
        df_store_get(s, 1, 89, &outputs) == DF_ABSENT);
  producer = df_producer_begin_instance(s, &e, 75);
  CHECK(df_producer_set(producer, 75, 96, df_int(20)) && df_producer_apply(producer) &&
        df_edit_apply(s, &e) == DF_ERROR);
  producer = df_producer_begin_instance(s, &e, 75);
  CHECK(df_set(&e, 96, DF_ATTRIBUTE_LIFETIME, df_int(df_instance)) &&
        df_producer_set(producer, 75, 96, df_int(20)) && df_producer_apply(producer) &&
        df_edit_apply(s, &e) == DF_OK);
  CHECK(df_store_get(s, 75, DF_INSTANCE_OUTPUTS, &outputs) == DF_OK);
  CHECK(df_producer_apply(df_producer_begin_instance(s, &e, 75)) &&
        df_edit_apply(s, &e) == DF_OK && df_store_get(s, 75, 96, &outputs) == DF_ABSENT);
  CHECK(!strcmp(df_store_text_z(s, 1, 1), "initial"));
  uint32_t a = 1, b = 2;
  state c = {.s = s};
  df_watch *w = df_watch_entity(s, 1, &a, 1, (df_closure){callback, &c});
  c.other = df_watch_entity(s, 1, &b, 1, (df_closure){0});
  CHECK(w && c.other && c.calls == 1);
  df_match fields[] = {{df_entity(1), 1, df_var(0), true}, {df_entity(1), 2, df_var(1), DF_PULL}};
  df_watch *pull = df_watch_query(s, (df_query_spec){fields, 2, false}, (df_closure){0});
  CHECK(pull && number(pull->result, 1, 2) == 10);
  df_match match = {df_var(0), 2, df_var(1), true};
  df_watch *rows = df_watch_query(s, (df_query_spec){&match, 1, false}, (df_closure){0});
  CHECK(rows);
  df_index *idx = df_order(rows->result, 2);
  df_watch *range = df_watch_range(idx, df_int(40), df_int(50), (df_closure){0});
  CHECK(range && !df_view_size(range->result));
  CHECK(df_edit_create(&e, s) == 2);
  uint8_t big[49152] = {0};
  big[sizeof big - 1] = 93;
  df_owned_value tags = df_union(df_entity(0), df_entity(42));
  CHECK(df_set(&e, 2, DF_LOCAL | 3, df_borrow(&tags)));
  df_value_release(&tags);
  CHECK(df_set(&e, 2, 1, df_bytes_value(big, sizeof big)));
  CHECK(df_set(&e, 1, DF_LOCAL | 2, df_bytes_value(large, sizeof large)));
  CHECK(df_set(&e, 1, 1, df_string_z("changed")));
  CHECK(df_set(&e, 1, 2, df_int(45)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(c.calls == 2 && number(range->result, 1, 2) == 46);
  CHECK(number(pull->result, 1, 2) == 46);
  df_value bytes; df_slice payload;
  CHECK(df_store_get(s, 2, DF_LOCAL | 3, &bytes) == DF_OK &&
        df_value_count(bytes) == 2 && df_contains(bytes, df_entity(42)));
  df_match member = {df_var(0), DF_LOCAL | 3, df_entity(42), true};
  df_watch *partial = df_watch_query(s, (df_query_spec){&member, 1, false}, (df_closure){0});
  CHECK(partial && df_view_get(partial->result, 2, DF_LOCAL | 3, &bytes) == DF_OK &&
        df_equal_values(bytes, df_entity(42)));
  CHECK(df_store_prefer_view(s, true) == DF_OK);
  CHECK(df_view_get(df_store_view(s), 2, DF_LOCAL | 3, &bytes) == DF_UNKNOWN);
  CHECK(df_store_get(s, 2, DF_LOCAL | 3, &bytes) == DF_OK && df_value_count(bytes) == 2);
  uint32_t tags_attr = DF_LOCAL | 3;
  df_watch *full = df_watch_entity(s, 2, &tags_attr, 1, (df_closure){0});
  CHECK(full && df_view_get(df_store_view(s), 2, tags_attr, &bytes) == DF_OK &&
        df_value_count(bytes) == 2);
  df_watch_remove(s, &full);
  CHECK(df_view_get(df_store_view(s), 2, tags_attr, &bytes) == DF_UNKNOWN);
  CHECK(df_store_get(s, 2, 1, &bytes) == DF_OK && df_value_bytes(bytes, &payload) == DF_OK);
  CHECK(payload.size == sizeof big && payload.data[sizeof big - 1] == 93);
  CHECK(df_set(&e, 2, tags_attr, df_entity(0)));
  CHECK(df_set(&e, 1, 1, df_string_z("final")));
  CHECK(df_edit_apply_except(s, &e, &w->id, 1) == DF_OK && c.calls == 2);
  CHECK(!df_view_size(partial->result));
  tags = df_union(df_entity(9), df_entity(42));
  CHECK(df_set(&e, 2, tags_attr, df_borrow(&tags)));
  df_value_release(&tags);
  CHECK(df_edit_apply(s, &e) == DF_OK);
  CHECK(df_view_get(partial->result, 2, tags_attr, &bytes) == DF_OK &&
        df_equal_values(bytes, df_entity(42)));
  df_watch_remove(s, &partial);
  CHECK(df_store_prefer_view(s, false) == DF_OK);
  CHECK(!strcmp(df_view_text_z(w->result, 1, 1), "final"));
  CHECK(!df_view_order_changed(w->result, 3, 4));
  CHECK(df_edit_retract(&e, 1, 2, df_int(46)) && df_edit_delete(&e, 2));
  CHECK(df_edit_apply(s, &e) == DF_OK && !df_view_size(range->result));
  CHECK(df_view_size(pull->result) == 1 && !strcmp(df_view_text_z(pull->result, 1, 1), "final"));
  df_watch_remove(s, &pull);
  CHECK(df_store_flush(s) == DF_OK);
  signal_peer(sync);
  wait_peer(sync);
  CHECK(df_set(&e, 88, DF_ATTRIBUTE_CARDINALITY, df_int(df_many)) &&
        df_set(&e, 88, DF_ATTRIBUTE_TYPE, df_int(df_integer_value)));
  producer = df_producer_begin(s, &e, 1);
  CHECK(df_producer_set(producer, 1, 88, df_int(8)) && df_producer_apply(producer) &&
        df_edit_apply(s, &e) == DF_OK);
  CHECK(df_set(&e, 1, 88, df_int(7)) && df_edit_apply(s, &e) == DF_ERROR);
  producer = df_producer_begin(s, &e, 1);
  CHECK(df_producer_set(producer, 1, 88, df_int(7)) && df_producer_apply(producer) &&
        df_set(&e, 1, 88, df_int(6)) && df_edit_apply(s, &e) == DF_ERROR);
  CHECK(df_producer_apply(df_producer_begin(s, &e, 1)) && df_edit_apply(s, &e) == DF_OK);
  df_edit_free(&e);
  df_watch_remove(s, &range);
  df_watch_remove(s, &rows);
  CHECK(df_store_close(s, &err) == DF_OK);
}
static void reader(int fd, int sync) {
  df_buffer err = {0};
  df_store *s = connect_store(fd, "desktop");
  df_store *other = df_store_sibling(s, "calendar", &err);
  CHECK(other && df_store_close(s, &err) == DF_OK);
  df_watch *all = df_watch_query(other, (df_query_spec){.all = true}, (df_closure){0});
  CHECK(all && df_view_size(all->result) == 2);
  df_view *old = df_query_once(other, (df_query_spec){.all = true});
  CHECK(old);
  df_value a, b;
  CHECK(df_view_get(old, 1, 1, &a) == DF_OK && df_view_get(all->result, 1, 1, &b) == DF_OK &&
        df_borrow_encoded(a).data == df_borrow_encoded(b).data);
  CHECK(df_store_get(other, 1, 1, &b) == DF_OK && df_borrow_encoded(a).data == df_borrow_encoded(b).data);
  signal_peer(sync);
  wait_peer(sync);
  CHECK(!strcmp(df_view_text_z(all->result, 1, 1), "initial"));
  CHECK(df_store_poll(other) == DF_OK);
  check_large(all->result);
  CHECK(df_view_get(all->result, 1, DF_LOCAL | 2, &a) == DF_OK);
  CHECK(df_store_get(other, 1, DF_LOCAL | 2, &b) == DF_OK && df_borrow_encoded(a).data == df_borrow_encoded(b).data);
  CHECK(df_view_size(all->result) == 3 && number(all->result, 96, DF_ATTRIBUTE_LIFETIME) == df_instance && !strcmp(df_view_text_z(all->result, 1, 1), "final"));
  CHECK(!strcmp(df_view_text_z(old, 1, 1), "initial"));
  df_edit e = {0};
  CHECK(df_unset(&e, 1, 1) && df_edit_apply(other, &e) == DF_ERROR);
  CHECK(df_store_close(other, &err) == DF_OK);
  CHECK(!strcmp(df_view_text_z(old, 1, 1), "initial"));
  signal_peer(sync);
  /* Simulate process loss with an outstanding loan. */
}
static void clean(const char *dir) {
  const char *files[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (size_t i = 0; i < 3; ++i) {
    char file[256];
    snprintf(file, sizeof file, "%s/%s", dir, files[i]);
    CHECK(!unlink(file));
  }
  CHECK(!rmdir(dir));
}
static df_access allow(void *context, const char *name, size_t n) {
  if (n == 8 && !memcmp(name, "calendar", n))
    return *(df_access *)context;
  if (n == 5 && !memcmp(name, "newer", n))
    return DF_ACCESS_READ;
  if (n == 7 && !memcmp(name, "desktop", n))
    return DF_ACCESS_READ;
  return DF_ACCESS_NONE;
}
static void restricted(int fd, int sync) {
  df_store *s = connect_store(fd, "calendar");
  df_buffer err = {0}, names = {0};
  const char expected[] = "calendar\0desktop";
  CHECK(df_store_namespaces(s, &names) == DF_OK && names.size == sizeof expected &&
        !memcmp(expected, names.data, names.size));
  df_free(names.data);
  CHECK(!df_store_sibling(s, "archive", &err));
  df_free(err.data);
  err = (df_buffer){0};
  df_store *desktop = df_store_sibling(s, "desktop", &err);
  CHECK(desktop && !strcmp(df_store_text_z(desktop, 1, 1), "desktop"));
  df_edit e = {0};
  CHECK(df_unset(&e, 1, 1) && df_edit_apply(desktop, &e) == DF_ERROR);
  df_edit_free(&e);
  df_watch *watch = df_watch_query(s, (df_query_spec){.all = true}, (df_closure){0});
  CHECK(watch && !strcmp(df_view_text_z(watch->result, 1, 1), "final"));
  check_large(watch->result);
  e = (df_edit){0};
  CHECK(df_set(&e, 1, 2, df_int(72)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(number(watch->result, 1, 2) == 72);
  unsigned count = 0;
  df_namespace_watch *w = df_watch_namespaces(desktop, (df_query_spec){.all = true},
                                              (df_namespace_options){NULL, changed, &count});
  CHECK(w && count == 1);
  size_t pos = 0;
  CHECK(number(expect_origin(w, &pos, "calendar"), 1, 2) == 72);
  expect_origin(w, &pos, "desktop");
  CHECK(!df_namespaces_next(w, &pos));
  signal_peer(sync);
  wait_peer(sync);
  CHECK(df_namespaces_poll(w) == DF_OK && count == 2);
  pos = 0;
  expect_origin(w, &pos, "desktop");
  CHECK(number(expect_origin(w, &pos, "newer"), 1, 2) == 87);
  CHECK(!df_namespaces_next(w, &pos));
  signal_peer(sync);
  wait_peer(sync);
  CHECK(df_namespaces_poll(w) == DF_OK && count == 3);
  pos = 0;
  CHECK(number(expect_origin(w, &pos, "calendar"), 1, 2) == 73);
  expect_origin(w, &pos, "desktop");
  CHECK(!df_namespaces_next(w, &pos));
  df_namespaces_remove(&w);
  w = df_watch_namespaces(s, (df_query_spec){.all = true}, (df_namespace_options){0});
  CHECK(w);
  signal_peer(sync);
  wait_peer(sync);
  pos = 0;
  CHECK(df_namespaces_poll(w) == DF_ERROR && !df_namespaces_next(w, &pos));
  df_namespaces_remove(&w);
  df_value value;
  CHECK(df_store_get(s, 1, 1, &value) != DF_OK && df_store_poll(s) == DF_ERROR);
  CHECK(df_unset(&e, 1, 1) && df_edit_apply(s, &e) == DF_ERROR);
  df_edit_free(&e);
  CHECK(df_store_close(s, &err) == DF_OK);
  CHECK(!strcmp(df_store_text_z(desktop, 1, 1), "desktop"));
  CHECK(df_store_close(desktop, &err) == DF_OK);
}
int main(void) {
  int sockets[2][2], sync[2];
  CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, sync));
  for (int i = 0; i < 2; ++i) {
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets[i]));
    int small = 4096;
    for (int j = 0; j < 2; ++j)
      CHECK(!setsockopt(sockets[i][j], SOL_SOCKET, SO_SNDBUF, &small, sizeof small));
  }
  int scoped[2], ctl[2];
  CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, scoped) && !socketpair(AF_UNIX, SOCK_STREAM, 0, ctl));
  pid_t client = fork();
  CHECK(client >= 0);
  if (!client) {
    for (int i = 0; i < 2; i++) {
      close(sockets[i][0]);
      close(sockets[i][1]);
      close(sync[i]);
    }
    close(scoped[0]);
    close(ctl[0]);
    wait_peer(ctl[1]);
    restricted(scoped[1], ctl[1]);
    _exit(0);
  }
  close(scoped[1]);
  close(ctl[1]);
  pid_t workers[2];
  for (int i = 0; i < 2; ++i) {
    workers[i] = fork();
    CHECK(workers[i] >= 0);
    if (!workers[i]) {
      close(sync[1 - i]);
      close(sockets[i][0]);
      close(sockets[1 - i][0]);
      close(sockets[1 - i][1]);
      if (i)
        reader(sockets[i][1], sync[i]);
      else
        writer(sockets[i][1], sync[i]);
      _exit(0);
    }
  }
  close(sync[0]);
  close(sync[1]);
  char path[] = "/tmp/df-ipc-XXXXXX";
  CHECK(mkdtemp(path));
  df_buffer err = {0};
  df_database *db = df_database_open(path, DF_BUFFERED, 1 << 24, &err);
  CHECK(db);
  df_store *archive = df_namespace_open(db, "archive", &err);
  df_edit e = {0};
  CHECK(archive);
  for (unsigned i = 1; i <= 8192; ++i)
    CHECK(df_set(&e, i, 1, df_int(i)));
  CHECK(df_edit_apply(archive, &e) == DF_OK && df_database_close(db, &err) == DF_OK);
  db = df_database_open(path, DF_BUFFERED, 1 << 24, &err);
  if (df_host_enable(db, 1 << 20, &err) != DF_OK) {
    fprintf(stderr, "shared memory: %.*s\n", (int)err.size, err.data);
    return 1;
  }
  df_store *a = df_namespace_open(db, "calendar", &err),
           *b = df_namespace_open(db, "desktop", &err);
  CHECK(a && b);
  CHECK(df_set(&e, 1, 1, df_string_z("initial")) && df_set(&e, 1, 2, df_int(10)));
  CHECK(df_edit_apply(a, &e) == DF_OK);
  CHECK(df_set(&e, 1, 1, df_string_z("desktop")));
  CHECK(df_set(&e, 1, DF_LOCAL | 1, df_string_z("local")));
  CHECK(df_set(&e, 1, DF_TRANSIENT | 1, df_string_z("transient")));
  CHECK(df_edit_apply(b, &e) == DF_OK);
  df_test_commit_failure(a);
  for (int i = 0; i < 2; ++i) {
    close(sockets[i][1]);
    CHECK(df_host_attach(db, sockets[i][0], i ? NULL : a, &err) == DF_OK);
  }
  while (df_host_pump(db)) {
    struct timespec t = {0, 100000};
    nanosleep(&t, NULL);
  }
  for (int i = 0; i < 2; ++i) {
    int status;
    CHECK(waitpid(workers[i], &status, 0) == workers[i] && WIFEXITED(status) &&
          !WEXITSTATUS(status));
  }
  CHECK(!strcmp(df_store_text_z(a, 1, 1), "final") && !strcmp(df_store_text_z(b, 1, 1), "desktop"));
  /* Repeated overwrites must reuse space in the bounded arena. */
  for (unsigned i = 0; i < 100; ++i) {
    uint8_t block[98304] = {0};
    block[0] = i;
    CHECK(df_set(&e, 2, DF_TRANSIENT | 1, df_bytes_value(block, sizeof block)));
    CHECK(df_edit_apply(b, &e) == DF_OK);
  }
  df_edit_free(&e);
  CHECK(df_database_close(db, &err) == DF_OK);
  db = df_database_open(path, DF_BUFFERED, 1 << 24, &err);
  CHECK(db && df_host_enable(db, 1 << 20, &err) == DF_OK);
  a = df_namespace_open(db, "calendar", &err);
  CHECK(a && !strcmp(df_store_text_z(a, 1, 1), "final"));
  df_access access = DF_ACCESS_WRITE;
  CHECK(df_host_attach_restricted(db, scoped[0], allow, &access, &err) == DF_OK);
  signal_peer(ctl[0]);
  while (df_host_pump(db)) {
    char b;
    if (recv(ctl[0], &b, 1, MSG_DONTWAIT) == 1) {
      if (access == DF_ACCESS_WRITE) {
        df_store *newer = df_namespace_open(db, "newer", &err);
        CHECK(newer && df_set(&e, 1, 2, df_int(87)) && df_edit_apply(newer, &e) == DF_OK);
        access = DF_ACCESS_NONE;
      } else if (access == DF_ACCESS_NONE) {
        df_store *newer = df_namespace_find(db, "newer", &err);
        CHECK(newer && df_edit_delete(&e, 1) && df_edit_apply(newer, &e) == DF_OK);
        CHECK(df_set(&e, 1, 2, df_int(73)) && df_edit_apply(a, &e) == DF_OK);
        access = DF_ACCESS_READ;
      } else
        access = DF_ACCESS_NONE;
      signal_peer(ctl[0]);
    }
    nanosleep(&(struct timespec){0, 100000}, NULL);
  }
  int status;
  CHECK(waitpid(client, &status, 0) == client && WIFEXITED(status) && !WEXITSTATUS(status));
  close(ctl[0]);
  df_edit_free(&e);
  local_namespaces(db, a);
  CHECK(!strcmp(df_store_text_z(a, 1, 1), "final"));
  CHECK(df_database_close(db, &err) == DF_OK);
  clean(path);
  puts("PASS shared boxes and restricted per-namespace IPC, including live revocation");
}
