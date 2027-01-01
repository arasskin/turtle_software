#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_ipc.h"
#include "datafriend_spaces.h"
#include "datafriend_borrow.h"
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
static void uncertain(void *ctx, DatafriendStatus status) {
  CHECK(status == DF_UNKNOWN);
  ++*(unsigned *)ctx;
}
static void record_failure(void *ctx, DatafriendStatus status) {
  CHECK(status == DF_ERROR);
  ++*(unsigned *)ctx;
}
static void signal_peer(int fd) { CHECK(write(fd, "!", 1) == 1); }
static void wait_peer(int fd) {
  char b;
  CHECK(read(fd, &b, 1) == 1);
}
static int64_t number(DatafriendView *v, unsigned e, unsigned a) {
  DatafriendValue value;
  int64_t n;
  CHECK(datafriend_view_get(v, e, a, &value) == DF_OK && datafriend_value_int(value, &n) == DF_OK);
  return n;
}
static DatafriendDatabase *connect_namespace(int fd, const char *name) {
  DatafriendBuffer err = {0};
  DatafriendDatabase *s = datafriend_database_connect(fd, name, &err);
  if (!s)
    fprintf(stderr, "%.*s\n", (int)err.size, err.data);
  CHECK(s && datafriend_database_is_scoped(s));
  return s;
}
typedef struct {
  DatafriendDatabase *s;
  DatafriendWatch *other;
  unsigned calls;
} state;
static void callback(void *ctx, DatafriendView *v) {
  state *c = ctx;
  ++c->calls;
  if (c->calls == 2) {
    CHECK(!strcmp(datafriend_view_text_z(v, 1, 1), "changed"));
    CHECK(number(c->other->result, 1, 2) == 45);
    DatafriendEdit e = {0};
    CHECK(datafriend_set(&e, 1, 2, datafriend_int(46)) && datafriend_edit_apply(c->s, &e) == DF_OK);
    CHECK(number(c->other->result, 1, 2) == 46);
    datafriend_edit_free(&e);
  }
}
static DatafriendView *expect_origin(DatafriendDatabaseWatch *w, size_t *i, const char *expected) {
  DatafriendView *v = datafriend_databases_next(w, i);
  const uint8_t *name;
  size_t size;
  CHECK(v);
  datafriend_view_database(v, &name, &size);
  CHECK(size == strlen(expected) && !memcmp(name, expected, size));
  return v;
}
static void changed(void *context, DatafriendDatabaseWatch *w) {
  CHECK(w);
  ++*(unsigned *)context;
}
static bool window(void *context, const char *name) {
  (void)context;
  return !strncmp(name, "w-", 2);
}
static void local_namespaces(DatafriendStorage *db, DatafriendDatabase *s) {
  char text[] = "offer";
  DatafriendMatch clauses[] = {{datafriend_entity(2), 1, datafriend_string_z(text), true},
                        {datafriend_entity(2), 2, datafriend_var(0), DF_PULL}};
  unsigned count = 0;
  /* Invalid pulls must fail even when the name filter initially matches nothing. */
  CHECK(!datafriend_watch_databases(s, (DatafriendQuerySpec){clauses + 1, 1, false},
                             (DatafriendDatabaseOptions){window, changed, &count}));
  DatafriendDatabaseWatch *w = datafriend_watch_databases(s, (DatafriendQuerySpec){clauses, 2, false},
                                               (DatafriendDatabaseOptions){window, changed, &count});
  CHECK(w && count == 1 && !datafriend_database_watch_count(s));
  memset(text, 0, sizeof text);
  memset(clauses, 0, sizeof clauses);
  DatafriendBuffer err = {0};
  CHECK(datafriend_storage_close(db, &err) == DF_ERROR);
  datafriend_free(err.data);
  DatafriendDatabase *b = datafriend_database_open(db, "w-b", &err);
  DatafriendEdit e = {0};
  CHECK(b && datafriend_set(&e, 2, 1, datafriend_string_z("offer")) && datafriend_set(&e, 2, 2, datafriend_int(33)));
  CHECK(datafriend_edit_apply(b, &e) == DF_OK && datafriend_databases_poll(w) == DF_OK && count == 2);
  size_t i = 0;
  DatafriendView *first = expect_origin(w, &i, "w-b");
  CHECK(number(first, 2, 2) == 33 && !datafriend_databases_next(w, &i));
  CHECK(datafriend_databases_poll(w) == DF_OK && count == 2);
  DatafriendDatabase *a = datafriend_database_open(db, "w-a", &err);
  CHECK(a && datafriend_set(&e, 2, 1, datafriend_string_z("offer")) && datafriend_edit_apply(a, &e) == DF_OK);
  CHECK(datafriend_set(&e, 2, 2, datafriend_int(42)) && datafriend_edit_apply(b, &e) == DF_OK);
  CHECK(number(first, 2, 2) == 42);
  CHECK(datafriend_databases_poll(w) == DF_OK && count == 3);
  i = 0;
  CHECK(datafriend_view_size(expect_origin(w, &i, "w-a")) == 1);
  CHECK(expect_origin(w, &i, "w-b") == first && !datafriend_databases_next(w, &i));
  CHECK(datafriend_edit_delete(&e, 2) && datafriend_edit_apply(a, &e) == DF_OK);
  CHECK(datafriend_databases_poll(w) == DF_OK && count == 4);
  i = 0;
  CHECK(expect_origin(w, &i, "w-b") == first && !datafriend_databases_next(w, &i));
  datafriend_databases_remove(&w);
  CHECK(!w && !datafriend_database_watch_count(a) && !datafriend_database_watch_count(b));
  datafriend_edit_free(&e);
}
static const uint8_t large[432000] = {17, [431999] = 93};
static void check_large(DatafriendView *view) {
  DatafriendValue encoded; DatafriendSlice payload;
  CHECK(datafriend_view_get(view, 1, DF_LOCAL | 2, &encoded) == DF_OK);
  CHECK(datafriend_value_bytes(encoded, &payload) == DF_OK && payload.size == sizeof large);
  CHECK(!memcmp(payload.data, large, sizeof large));
}
static void writer(int fd, int sync) {
  DatafriendDatabase *s = connect_namespace(fd, "calendar");
  DatafriendBuffer err = {0};
  DatafriendBuffer names = {0};
  CHECK(datafriend_databases_list(s, &names) == DF_OK);
  const char expected[] = "archive\0calendar\0desktop";
  CHECK(names.size == sizeof expected && !memcmp(names.data, expected, names.size));
  datafriend_free(names.data);
  DatafriendMatch field = {datafriend_entity(1), 1, datafriend_var(0), true};
  DatafriendQuerySpec q = {&field, 1, false};
  DatafriendDatabaseWatch *group = datafriend_watch_databases(s, q, (DatafriendDatabaseOptions){0});
  DatafriendDatabaseWatch *again = datafriend_watch_databases(s, q, (DatafriendDatabaseOptions){0});
  CHECK(group && again);
  size_t pos = 0;
  CHECK(number(expect_origin(group, &pos, "archive"), 1, 1) == 1);
  CHECK(!strcmp(datafriend_view_text_z(expect_origin(group, &pos, "calendar"), 1, 1), "initial"));
  CHECK(!strcmp(datafriend_view_text_z(expect_origin(group, &pos, "desktop"), 1, 1), "desktop"));
  CHECK(!datafriend_databases_next(group, &pos));
  datafriend_databases_remove(&group);
  DatafriendDatabase *archive = datafriend_database_sibling(s, "archive", &err);
  CHECK(archive && datafriend_database_close(archive, &err) == DF_ERROR);
  datafriend_free(err.data);
  datafriend_databases_remove(&again);
  DatafriendView *saved = datafriend_query_once(archive, (DatafriendQuerySpec){.all = true});
  CHECK(saved && datafriend_view_size(saved) == 8192 && number(saved, 8192, 1) == 8192);
  datafriend_view_release(saved);
  CHECK(datafriend_database_close(archive, &err) == DF_OK);
  CHECK(!datafriend_database_sibling(s, "missing", &err));
  datafriend_free(err.data);
  DatafriendDatabase *other = datafriend_database_sibling(s, "desktop", &err);
  CHECK(other && !strcmp(datafriend_text_z(other, 1, 1), "desktop"));
  CHECK(!strcmp(datafriend_text_z(other, 1, DF_LOCAL | 1), "local"));
  CHECK(!strcmp(datafriend_text_z(other, 1, DF_TRANSIENT | 1), "transient"));
  DatafriendEdit e = {0};
  CHECK(datafriend_edit_delete(&e, 1) && datafriend_edit_apply(other, &e) == DF_ERROR);
  CHECK(datafriend_database_close(other, &err) == DF_OK);
  wait_peer(sync);
  unsigned failures = 0;
  DatafriendFailure failure = {record_failure, &failures};
  CHECK(datafriend_set(&e, 1, 1, datafriend_string_z("fail")) && datafriend_edit_apply_async(s, &e, failure) == DF_OK);
  CHECK(!failures && !datafriend_database_drain(s) && failures == 1);
  CHECK(strstr(datafriend_database_error(s), "injected commit failure"));
  DatafriendProducer producer = datafriend_producer_begin(s, &e, 1);
  CHECK(datafriend_producer_set(producer, 1, 88, datafriend_int(8)) &&
        datafriend_producer_set(producer, 1, 89, datafriend_int(9)) && datafriend_producer_apply(producer));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  DatafriendValue outputs;
  CHECK(datafriend_get(s, 1, DF_OUTPUTS, &outputs) == DF_OK && datafriend_value_count(outputs) == 2);
  CHECK(datafriend_producer_apply(datafriend_producer_begin(s, &e, 1)) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_get(s, 1, 88, &outputs) == DF_ABSENT &&
        datafriend_get(s, 1, 89, &outputs) == DF_ABSENT);
  producer = datafriend_producer_begin_instance(s, &e, 75);
  CHECK(datafriend_producer_set(producer, 75, 96, datafriend_int(20)) && datafriend_producer_apply(producer) &&
        datafriend_edit_apply(s, &e) == DF_ERROR);
  producer = datafriend_producer_begin_instance(s, &e, 75);
  CHECK(datafriend_set(&e, 96, DF_ATTRIBUTE_LIFETIME, datafriend_int(df_instance)) &&
        datafriend_producer_set(producer, 75, 96, datafriend_int(20)) && datafriend_producer_apply(producer) &&
        datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_get(s, 75, DF_INSTANCE_OUTPUTS, &outputs) == DF_OK);
  CHECK(datafriend_producer_apply(datafriend_producer_begin_instance(s, &e, 75)) &&
        datafriend_edit_apply(s, &e) == DF_OK && datafriend_get(s, 75, 96, &outputs) == DF_ABSENT);
  CHECK(!strcmp(datafriend_text_z(s, 1, 1), "initial"));
  uint32_t a = 1, b = 2;
  state c = {.s = s};
  DatafriendWatch *w = datafriend_watch_entity(s, 1, &a, 1, (DatafriendClosure){callback, &c});
  c.other = datafriend_watch_entity(s, 1, &b, 1, (DatafriendClosure){0});
  CHECK(w && c.other && c.calls == 1);
  DatafriendMatch fields[] = {{datafriend_entity(1), 1, datafriend_var(0), true}, {datafriend_entity(1), 2, datafriend_var(1), DF_PULL}};
  DatafriendWatch *pull = datafriend_watch_query(s, (DatafriendQuerySpec){fields, 2, false}, (DatafriendClosure){0});
  CHECK(pull && number(pull->result, 1, 2) == 10);
  DatafriendMatch match = {datafriend_var(0), 2, datafriend_var(1), true};
  DatafriendWatch *rows = datafriend_watch_query(s, (DatafriendQuerySpec){&match, 1, false}, (DatafriendClosure){0});
  CHECK(rows);
  DatafriendIndex *idx = datafriend_order(rows->result, 2);
  DatafriendWatch *range = datafriend_watch_range(idx, datafriend_int(40), datafriend_int(50), (DatafriendClosure){0});
  CHECK(range && !datafriend_view_size(range->result));
  CHECK(datafriend_edit_create_entity(&e, s) == 2);
  CHECK(datafriend_edit_reserve_entities(&e, s, 16) == 3);
  uint8_t big[49152] = {0};
  big[sizeof big - 1] = 93;
  DatafriendOwnedValue tags = datafriend_union(datafriend_entity(0), datafriend_entity(42));
  CHECK(datafriend_set(&e, 2, DF_LOCAL | 3, datafriend_borrow(&tags)));
  datafriend_value_release(&tags);
  CHECK(datafriend_set(&e, 2, 1, datafriend_bytes_value(big, sizeof big)));
  CHECK(datafriend_set(&e, 1, DF_LOCAL | 2, datafriend_bytes_value(large, sizeof large)));
  CHECK(datafriend_set(&e, 1, 1, datafriend_string_z("changed")));
  CHECK(datafriend_set(&e, 1, 2, datafriend_int(45)) && datafriend_edit_apply_async(s, &e, failure) == DF_OK);
  CHECK(c.calls == 1 && !datafriend_database_drain(s) && failures == 1);
  CHECK(datafriend_edit_create_entity(&e, s) == 19);
  datafriend_edit_clear(&e);
  CHECK(c.calls == 2 && number(range->result, 1, 2) == 46);
  CHECK(number(pull->result, 1, 2) == 46);
  DatafriendValue bytes; DatafriendSlice payload;
  CHECK(datafriend_get(s, 2, DF_LOCAL | 3, &bytes) == DF_OK &&
        datafriend_value_count(bytes) == 2 && datafriend_contains(bytes, datafriend_entity(42)));
  DatafriendMatch member = {datafriend_var(0), DF_LOCAL | 3, datafriend_entity(42), true};
  DatafriendWatch *partial = datafriend_watch_query(s, (DatafriendQuerySpec){&member, 1, false}, (DatafriendClosure){0});
  CHECK(partial && datafriend_view_get(partial->result, 2, DF_LOCAL | 3, &bytes) == DF_OK &&
        datafriend_equal_values(bytes, datafriend_entity(42)));
  CHECK(datafriend_database_prefer_view(s, true) == DF_OK);
  CHECK(datafriend_view_get(datafriend_database_view(s), 2, DF_LOCAL | 3, &bytes) == DF_UNKNOWN);
  CHECK(datafriend_get(s, 2, DF_LOCAL | 3, &bytes) == DF_OK && datafriend_value_count(bytes) == 2);
  uint32_t tags_attr = DF_LOCAL | 3;
  DatafriendWatch *full = datafriend_watch_entity(s, 2, &tags_attr, 1, (DatafriendClosure){0});
  CHECK(full && datafriend_view_get(datafriend_database_view(s), 2, tags_attr, &bytes) == DF_OK &&
        datafriend_value_count(bytes) == 2);
  datafriend_watch_remove(s, &full);
  CHECK(datafriend_view_get(datafriend_database_view(s), 2, tags_attr, &bytes) == DF_UNKNOWN);
  CHECK(datafriend_get(s, 2, 1, &bytes) == DF_OK && datafriend_value_bytes(bytes, &payload) == DF_OK);
  CHECK(payload.size == sizeof big && payload.data[sizeof big - 1] == 93);
  CHECK(datafriend_set(&e, 2, tags_attr, datafriend_entity(0)));
  CHECK(datafriend_set(&e, 1, 1, datafriend_string_z("final")));
  CHECK(datafriend_edit_apply_except(s, &e, &w->id, 1) == DF_OK && c.calls == 2);
  CHECK(!datafriend_view_size(partial->result));
  tags = datafriend_union(datafriend_entity(9), datafriend_entity(42));
  CHECK(datafriend_set(&e, 2, tags_attr, datafriend_borrow(&tags)));
  datafriend_value_release(&tags);
  CHECK(datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_view_get(partial->result, 2, tags_attr, &bytes) == DF_OK &&
        datafriend_equal_values(bytes, datafriend_entity(42)));
  datafriend_watch_remove(s, &partial);
  CHECK(datafriend_database_prefer_view(s, false) == DF_OK);
  CHECK(!strcmp(datafriend_view_text_z(w->result, 1, 1), "final"));
  CHECK(!datafriend_view_order_changed(w->result, 3, 4));
  CHECK(datafriend_edit_retract(&e, 1, 2, datafriend_int(46)) && datafriend_edit_delete(&e, 2));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && !datafriend_view_size(range->result));
  CHECK(datafriend_view_size(pull->result) == 1 && !strcmp(datafriend_view_text_z(pull->result, 1, 1), "final"));
  datafriend_watch_remove(s, &pull);
  CHECK(datafriend_database_flush(s) == DF_OK);
  signal_peer(sync);
  wait_peer(sync);
  CHECK(datafriend_set(&e, 88, DF_ATTRIBUTE_CARDINALITY, datafriend_int(df_many)) &&
        datafriend_set(&e, 88, DF_ATTRIBUTE_TYPE, datafriend_int(df_integer_value)));
  producer = datafriend_producer_begin(s, &e, 1);
  CHECK(datafriend_producer_set(producer, 1, 88, datafriend_int(8)) && datafriend_producer_apply(producer) &&
        datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_set(&e, 1, 88, datafriend_int(7)) && datafriend_edit_apply(s, &e) == DF_ERROR);
  producer = datafriend_producer_begin(s, &e, 1);
  CHECK(datafriend_producer_set(producer, 1, 88, datafriend_int(7)) && datafriend_producer_apply(producer) &&
        datafriend_set(&e, 1, 88, datafriend_int(6)) && datafriend_edit_apply(s, &e) == DF_ERROR);
  CHECK(datafriend_producer_apply(datafriend_producer_begin(s, &e, 1)) && datafriend_edit_apply(s, &e) == DF_OK);
  datafriend_edit_free(&e);
  datafriend_watch_remove(s, &range);
  datafriend_watch_remove(s, &rows);
  DatafriendAttribute schema_field = {.id=2, .type=df_integer_value, .distribution=df_published};
  uint32_t row = datafriend_ensure_attribute(&e, s, schema_field);
  CHECK(row && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_attribute_entity(s, 2) == row && datafriend_ensure_attribute(&e, s, schema_field) == row && !e.count);
  CHECK(datafriend_set(&e, 1, 18, datafriend_int(42)) && datafriend_edit_apply(s, &e) == DF_ERROR);
  datafriend_edit_free(&e);
  unsigned lost = 0;
  CHECK(datafriend_set(&e, 1, 2, datafriend_int(82)));
  CHECK(datafriend_edit_apply_async(s, &e, (DatafriendFailure){uncertain, &lost}) == DF_OK);
  CHECK(shutdown(fd, SHUT_RDWR) == 0);
  CHECK(!datafriend_database_drain(s) && lost == 1);
  CHECK(datafriend_database_close(s, &err) == DF_OK);
}
static void reader(int fd, int sync) {
  DatafriendBuffer err = {0};
  DatafriendDatabase *s = connect_namespace(fd, "desktop");
  DatafriendDatabase *other = datafriend_database_sibling(s, "calendar", &err);
  CHECK(other && datafriend_database_close(s, &err) == DF_OK);
  DatafriendWatch *all = datafriend_watch_query(other, (DatafriendQuerySpec){.all = true}, (DatafriendClosure){0});
  CHECK(all && datafriend_view_size(all->result) == 2);
  DatafriendView *old = datafriend_query_once(other, (DatafriendQuerySpec){.all = true});
  CHECK(old);
  DatafriendValue a, b;
  CHECK(datafriend_view_get(old, 1, 1, &a) == DF_OK && datafriend_view_get(all->result, 1, 1, &b) == DF_OK &&
        datafriend_borrow_encoded(a).data == datafriend_borrow_encoded(b).data);
  CHECK(datafriend_get(other, 1, 1, &b) == DF_OK && datafriend_borrow_encoded(a).data == datafriend_borrow_encoded(b).data);
  signal_peer(sync);
  wait_peer(sync);
  CHECK(!strcmp(datafriend_view_text_z(all->result, 1, 1), "initial"));
  CHECK(datafriend_database_poll(other) == DF_OK);
  check_large(all->result);
  CHECK(datafriend_view_get(all->result, 1, DF_LOCAL | 2, &a) == DF_OK);
  CHECK(datafriend_get(other, 1, DF_LOCAL | 2, &b) == DF_OK && datafriend_borrow_encoded(a).data == datafriend_borrow_encoded(b).data);
  CHECK(datafriend_view_size(all->result) == 3 && number(all->result, 96, DF_ATTRIBUTE_LIFETIME) == df_instance && !strcmp(datafriend_view_text_z(all->result, 1, 1), "final"));
  CHECK(!strcmp(datafriend_view_text_z(old, 1, 1), "initial"));
  DatafriendEdit e = {0};
  CHECK(datafriend_unset(&e, 1, 1) && datafriend_edit_apply(other, &e) == DF_ERROR);
  CHECK(datafriend_database_close(other, &err) == DF_OK);
  CHECK(!strcmp(datafriend_view_text_z(old, 1, 1), "initial"));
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
static DatafriendAccess allow(void *context, const char *name, size_t n) {
  if (n == 8 && !memcmp(name, "calendar", n))
    return *(DatafriendAccess *)context;
  if (n == 5 && !memcmp(name, "newer", n))
    return DF_ACCESS_READ;
  if (n == 7 && !memcmp(name, "desktop", n))
    return DF_ACCESS_READ;
  return DF_ACCESS_NONE;
}
static void restricted(int fd, int sync) {
  DatafriendDatabase *s = connect_namespace(fd, "calendar");
  DatafriendBuffer err = {0}, names = {0};
  const char expected[] = "calendar\0desktop";
  CHECK(datafriend_databases_list(s, &names) == DF_OK && names.size == sizeof expected &&
        !memcmp(expected, names.data, names.size));
  datafriend_free(names.data);
  CHECK(!datafriend_database_sibling(s, "archive", &err));
  datafriend_free(err.data);
  err = (DatafriendBuffer){0};
  DatafriendDatabase *desktop = datafriend_database_sibling(s, "desktop", &err);
  CHECK(desktop && !strcmp(datafriend_text_z(desktop, 1, 1), "desktop"));
  DatafriendEdit e = {0};
  CHECK(datafriend_unset(&e, 1, 1) && datafriend_edit_apply(desktop, &e) == DF_ERROR);
  datafriend_edit_free(&e);
  DatafriendWatch *watch = datafriend_watch_query(s, (DatafriendQuerySpec){.all = true}, (DatafriendClosure){0});
  CHECK(watch && !strcmp(datafriend_view_text_z(watch->result, 1, 1), "final"));
  check_large(watch->result);
  e = (DatafriendEdit){0};
  CHECK(datafriend_set(&e, 1, 2, datafriend_int(72)) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(number(watch->result, 1, 2) == 72);
  unsigned count = 0;
  DatafriendDatabaseWatch *w = datafriend_watch_databases(desktop, (DatafriendQuerySpec){.all = true},
                                              (DatafriendDatabaseOptions){NULL, changed, &count});
  CHECK(w && count == 1);
  size_t pos = 0;
  CHECK(number(expect_origin(w, &pos, "calendar"), 1, 2) == 72);
  expect_origin(w, &pos, "desktop");
  CHECK(!datafriend_databases_next(w, &pos));
  signal_peer(sync);
  wait_peer(sync);
  CHECK(datafriend_databases_poll(w) == DF_OK && count == 2);
  pos = 0;
  expect_origin(w, &pos, "desktop");
  CHECK(number(expect_origin(w, &pos, "newer"), 1, 2) == 87);
  CHECK(!datafriend_databases_next(w, &pos));
  signal_peer(sync);
  wait_peer(sync);
  CHECK(datafriend_databases_poll(w) == DF_OK && count == 3);
  pos = 0;
  CHECK(number(expect_origin(w, &pos, "calendar"), 1, 2) == 73);
  expect_origin(w, &pos, "desktop");
  CHECK(!datafriend_databases_next(w, &pos));
  datafriend_databases_remove(&w);
  w = datafriend_watch_databases(s, (DatafriendQuerySpec){.all = true}, (DatafriendDatabaseOptions){0});
  CHECK(w);
  signal_peer(sync);
  wait_peer(sync);
  pos = 0;
  CHECK(datafriend_databases_poll(w) == DF_ERROR && !datafriend_databases_next(w, &pos));
  datafriend_databases_remove(&w);
  DatafriendValue value;
  CHECK(datafriend_get(s, 1, 1, &value) != DF_OK && datafriend_database_poll(s) == DF_ERROR);
  CHECK(datafriend_unset(&e, 1, 1) && datafriend_edit_apply(s, &e) == DF_ERROR);
  datafriend_edit_free(&e);
  CHECK(datafriend_database_close(s, &err) == DF_OK);
  CHECK(!strcmp(datafriend_text_z(desktop, 1, 1), "desktop"));
  CHECK(datafriend_database_close(desktop, &err) == DF_OK);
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
  DatafriendBuffer err = {0};
  DatafriendStorage *db = datafriend_storage_open_wire(path, DF_BUFFERED, 1 << 24, &err);
  CHECK(db);
  DatafriendDatabase *archive = datafriend_database_open(db, "archive", &err);
  DatafriendEdit e = {0};
  CHECK(archive);
  for (unsigned i = 1; i <= 8192; ++i)
    CHECK(datafriend_set(&e, i, 1, datafriend_int(i)));
  CHECK(datafriend_edit_apply(archive, &e) == DF_OK && datafriend_storage_close(db, &err) == DF_OK);
  db = datafriend_storage_open_wire(path, DF_BUFFERED, 1 << 24, &err);
  if (datafriend_host_enable(db, 1 << 20, &err) != DF_OK) {
    fprintf(stderr, "shared memory: %.*s\n", (int)err.size, err.data);
    return 1;
  }
  DatafriendDatabase *a = datafriend_database_open(db, "calendar", &err),
           *b = datafriend_database_open(db, "desktop", &err);
  CHECK(a && b);
  CHECK(datafriend_set(&e, 1, 1, datafriend_string_z("initial")) && datafriend_set(&e, 1, 2, datafriend_int(10)));
  CHECK(datafriend_edit_apply(a, &e) == DF_OK);
  CHECK(datafriend_set(&e, 1, 1, datafriend_string_z("desktop")));
  CHECK(datafriend_set(&e, 1, DF_LOCAL | 1, datafriend_string_z("local")));
  CHECK(datafriend_set(&e, 1, DF_TRANSIENT | 1, datafriend_string_z("transient")));
  CHECK(datafriend_edit_apply(b, &e) == DF_OK);
  datafriend_test_commit_failure(a);
  for (int i = 0; i < 2; ++i) {
    close(sockets[i][1]);
    CHECK(datafriend_host_attach(db, sockets[i][0], i ? NULL : a, &err) == DF_OK);
  }
  while (datafriend_host_pump(db)) {
    struct timespec t = {0, 100000};
    nanosleep(&t, NULL);
  }
  for (int i = 0; i < 2; ++i) {
    int status;
    CHECK(waitpid(workers[i], &status, 0) == workers[i] && WIFEXITED(status) &&
          !WEXITSTATUS(status));
  }
  CHECK(!strcmp(datafriend_text_z(a, 1, 1), "final") && !strcmp(datafriend_text_z(b, 1, 1), "desktop"));
  /* Repeated overwrites must reuse space in the bounded arena. */
  for (unsigned i = 0; i < 100; ++i) {
    uint8_t block[98304] = {0};
    block[0] = i;
    CHECK(datafriend_set(&e, 2, DF_TRANSIENT | 1, datafriend_bytes_value(block, sizeof block)));
    CHECK(datafriend_edit_apply(b, &e) == DF_OK);
  }
  datafriend_edit_free(&e);
  CHECK(datafriend_storage_close(db, &err) == DF_OK);
  db = datafriend_storage_open_wire(path, DF_BUFFERED, 1 << 24, &err);
  CHECK(db && datafriend_host_enable(db, 1 << 20, &err) == DF_OK);
  a = datafriend_database_open(db, "calendar", &err);
  CHECK(a && !strcmp(datafriend_text_z(a, 1, 1), "final"));
  DatafriendAccess access = DF_ACCESS_WRITE;
  CHECK(datafriend_host_attach_restricted(db, scoped[0], allow, &access, &err) == DF_OK);
  signal_peer(ctl[0]);
  while (datafriend_host_pump(db)) {
    char b;
    if (recv(ctl[0], &b, 1, MSG_DONTWAIT) == 1) {
      if (access == DF_ACCESS_WRITE) {
        DatafriendDatabase *newer = datafriend_database_open(db, "newer", &err);
        CHECK(newer && datafriend_set(&e, 1, 2, datafriend_int(87)) && datafriend_edit_apply(newer, &e) == DF_OK);
        access = DF_ACCESS_NONE;
      } else if (access == DF_ACCESS_NONE) {
        DatafriendDatabase *newer = datafriend_database_find(db, "newer", &err);
        CHECK(newer && datafriend_edit_delete(&e, 1) && datafriend_edit_apply(newer, &e) == DF_OK);
        CHECK(datafriend_set(&e, 1, 2, datafriend_int(73)) && datafriend_edit_apply(a, &e) == DF_OK);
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
  datafriend_edit_free(&e);
  local_namespaces(db, a);
  CHECK(!strcmp(datafriend_text_z(a, 1, 1), "final"));
  CHECK(datafriend_storage_close(db, &err) == DF_OK);
  clean(path);
  puts("PASS shared boxes and restricted per-namespace IPC, including live revocation");
}
