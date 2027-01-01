#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_web_db.h"
#include "datafriend_web_network.h"
#include <stdio.h>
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
static int64_t number(DatafriendWebDatabase *s, uint32_t id, uint32_t a) {
  DatafriendWebSlice b;
  int64_t n;
  CHECK(datafriend_web_get(s, id, a, &b) == DF_OK);
  CHECK(datafriend_web_value_int(b, &n) == DF_OK);
  return n;
}
typedef struct context {
  DatafriendWebDatabase *s;
  DatafriendWebWatch *remove, *added;
  unsigned calls;
  bool mutate;
} context;
static void count(void *p, DatafriendWebView *v) {
  context *c = p;
  CHECK(datafriend_web_view_valid(v));
  ++c->calls;
  if (!c->mutate)
    return;
  c->mutate = false;
  datafriend_web_watch_remove(c->s, &c->remove);
  uint32_t a = DF_ATTR_ORDER;
  c->added = datafriend_web_watch_entity(c->s, 1, &a, 1, NULL, NULL);
  CHECK(c->added);
  DatafriendWebEdit e = {0};
  CHECK(datafriend_web_edit_set(&e, 1, a, datafriend_web_int(999)));
  CHECK(datafriend_web_edit_apply(c->s, &e) == DF_ERROR); /* No recursive same-ns edits. */
  datafriend_web_edit_free(&e);
}
int main(void) {
  char path[] = "/tmp/datafriend-db-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendWebOptions options = {path, "native", DF_BUFFERED, 1 << 24};
  DatafriendWebBuffer error = {0};
  DatafriendWebDatabase *s = datafriend_web_database_open_standalone(&options, &error);
  if (!s)
    fprintf(stderr, "%.*s\n", (int)error.size, error.data);
  CHECK(s);
  datafriend_web_free(error.data);
  DatafriendWebEdit e = {0};
  CHECK(!datafriend_web_edit_set(&e, 1, DF_ATTR_ORDER, datafriend_web_var(0)));
  CHECK(datafriend_web_edit_apply(s, &e) == DF_ERROR);
  DatafriendWebMatch invalid = {datafriend_web_entity(0), DF_ATTR_TITLE, datafriend_web_var(-1), true};
  CHECK(!datafriend_web_query_once(s, (DatafriendWebQuerySpec){&invalid, 1, false}));
  invalid.value = datafriend_web_var(64);
  CHECK(!datafriend_web_query_once(s, (DatafriendWebQuerySpec){&invalid, 1, false}));
  DatafriendWebMatch q[] = {{datafriend_web_var(0), DF_ATTR_TITLE, datafriend_web_var(1), true},
                  {datafriend_web_var(0), DF_ATTR_ORDER, datafriend_web_var(2), true}};
  DatafriendWebQuerySpec spec = {q, 2, false};
  context c = {s, NULL, NULL, 0, false};
  DatafriendWebWatch *w = datafriend_web_watch_query(s, spec, count, &c);
  CHECK(w && c.calls == 1);
  c.remove = datafriend_web_watch_query(s, spec, NULL, NULL);
  CHECK(c.remove && c.remove->result == w->result);
  uint32_t id = datafriend_web_edit_create_entity(&e, s);
  CHECK(id == 1);
  char text[] = "first";
  CHECK(datafriend_web_edit_set(&e, id, DF_ATTR_TITLE, datafriend_web_string_z(text)));
  text[0] = 'X'; /* Builder owns its input. */
  CHECK(datafriend_web_edit_set(&e, id, DF_ATTR_ORDER, datafriend_web_int(7)));
  c.mutate = true;
  CHECK(datafriend_web_edit_apply(s, &e) == DF_OK && c.calls == 2 && !c.remove && c.added);
  CHECK(number(s, 1, DF_ATTR_ORDER) == 7);
  DatafriendWebSlice b, t;
  CHECK(datafriend_web_get(s, 1, DF_ATTR_TITLE, &b) == DF_OK);
  CHECK(datafriend_web_value_text(b, &t) == DF_OK && t.size == 5 && !memcmp(t.data, "first", 5));
  DatafriendWebView *snapshot = datafriend_web_query_once(s, spec);
  CHECK(snapshot && snapshot != w->result);
  CHECK(datafriend_web_database_watch_count(s) == 2);
  CHECK(datafriend_web_edit_retract(&e, 1, DF_ATTR_TITLE, datafriend_web_string_z("wrong")));
  CHECK(datafriend_web_edit_apply(s, &e) == DF_OK && c.calls == 2);
  CHECK(datafriend_web_edit_set(&e, 1, DF_ATTR_ORDER, datafriend_web_int(8)));
  CHECK(datafriend_web_edit_apply(s, &e) == DF_OK && c.calls == 3);
  int64_t n;
  CHECK(datafriend_web_view_get(snapshot, 1, DF_ATTR_ORDER, &b) == DF_OK);
  CHECK(datafriend_web_value_int(b, &n) == DF_OK && n == 7);
  /* Set/unset/delete/retract are evaluated in batch order. */
  CHECK(datafriend_web_edit_unset(&e, 1, DF_ATTR_ORDER));
  CHECK(datafriend_web_edit_set(&e, 1, DF_ATTR_ORDER, datafriend_web_int(9)));
  CHECK(datafriend_web_edit_delete(&e, 1));
  CHECK(datafriend_web_edit_set(&e, 1, DF_ATTR_ORDER, datafriend_web_int(10)));
  CHECK(datafriend_web_edit_apply(s, &e) == DF_OK);
  CHECK(number(s, 1, DF_ATTR_ORDER) == 10);
  CHECK(datafriend_web_get(s, 1, DF_ATTR_TITLE, &b) == DF_ABSENT);
  CHECK(datafriend_web_edit_set(&e, 1, DF_ATTR_TITLE, datafriend_web_string_z("restored")));
  CHECK(datafriend_web_edit_apply(s, &e) == DF_OK);
  /* Counter and fields roll back together on a failed commit. */
  id = datafriend_web_edit_create_entity(&e, s);
  CHECK(id == 2);
  CHECK(datafriend_web_edit_set(&e, id, DF_ATTR_ORDER, datafriend_web_int(20)));
  datafriend_web_test_commit_failure(s);
  CHECK(datafriend_web_edit_apply(s, &e) == DF_ERROR);
  CHECK(datafriend_web_get(s, 2, DF_ATTR_ORDER, &b) == DF_ABSENT);
  CHECK(datafriend_web_edit_create_entity(&e, s) == 2);
  CHECK(datafriend_web_edit_apply(s, &e) == DF_OK); /* Counter-only create persists. */
  CHECK(datafriend_web_edit_create_entity(&e, s) == 3);
  datafriend_web_edit_clear(&e);
  /* Another batch cannot silently take a reserved ID. */
  CHECK(datafriend_web_edit_create_entity(&e, s) == 3);
  DatafriendWebEdit other = {0};
  CHECK(datafriend_web_edit_create_entity(&other, s) == 3);
  CHECK(datafriend_web_edit_apply(s, &other) == DF_OK);
  CHECK(datafriend_web_edit_apply(s, &e) == DF_ERROR);
  datafriend_web_edit_free(&other);
  /* Enumeration reuses Datafriend-owned buffers once capacity is sufficient. */
  DatafriendWebEntities ids = {0};
  CHECK(datafriend_web_view_entities(w->result, DF_ATTR_ORDER, 0, &ids) == DF_OK);
  CHECK(ids.count == 1 && ids.data[0] == 1);
  datafriend_web_test_allocation_failure(0);
  CHECK(datafriend_web_view_entities(w->result, DF_ATTR_ORDER, 0, &ids) == DF_OK);
  datafriend_web_test_allocation_failure(-1);
  datafriend_web_entities_free(&ids);
  /* Every allocation failure leaves committed values readable through the
   * same retained watch and makes a later edit usable again. */
  bool succeeded = false;
  for (int fail = 0; fail < 160; ++fail) {
    CHECK(datafriend_web_edit_set(&e, 1, DF_ATTR_ORDER, datafriend_web_int(100)));
    datafriend_web_test_allocation_failure(fail);
    DatafriendWebStatus status = datafriend_web_edit_apply(s, &e);
    datafriend_web_test_allocation_failure(-1);
    CHECK(datafriend_web_view_valid(w->result));
    CHECK(number(s, 1, DF_ATTR_ORDER) == (status == DF_OK ? 100 : 10));
    if (status == DF_OK) {
      succeeded = true;
      break;
    }
  }
  CHECK(succeeded);
  /* Native joins and constants use the same planner as the wire adapter. */
  CHECK(datafriend_web_edit_set(&e, 1, DF_ATTR_PARENT, datafriend_web_entity(5)));
  CHECK(datafriend_web_edit_set(&e, 5, DF_ATTR_TITLE, datafriend_web_string_z("parent")));
  CHECK(datafriend_web_edit_apply(s, &e) == DF_OK);
  DatafriendWebMatch join[] = {{datafriend_web_entity(1), DF_ATTR_PARENT, datafriend_web_var(0), false},
                     {datafriend_web_var(0), DF_ATTR_TITLE, datafriend_web_string_z("parent"), true}};
  DatafriendWebView *joined = datafriend_web_query_once(s, (DatafriendWebQuerySpec){join, 2, false});
  CHECK(joined);
  CHECK(datafriend_web_view_get(joined, 5, DF_ATTR_TITLE, &b) == DF_OK);
  datafriend_web_view_release(joined);
  /* Invalid values fail the entire batch. */
  CHECK(datafriend_web_edit_set(&e, 1, DF_ATTR_ORDER, datafriend_web_int(200)));
  CHECK(!datafriend_web_edit_set(&e, 1, 0, datafriend_web_int(0)));
  CHECK(datafriend_web_edit_apply(s, &e) == DF_ERROR && number(s, 1, DF_ATTR_ORDER) == 100);
  datafriend_web_edit_free(&e);
  datafriend_web_view_retain(w->result);
  DatafriendWebView *retained = w->result;
  datafriend_web_watch_remove(s, &w);
  datafriend_web_watch_remove(s, &c.added);
  CHECK(datafriend_web_database_watch_count(s) == 0);
  CHECK(datafriend_web_database_close(s, &error) == DF_OK);
  datafriend_web_free(error.data);
  CHECK(datafriend_web_view_get(retained, 1, DF_ATTR_ORDER, &b) == DF_OK);
  datafriend_web_view_release(retained);
  datafriend_web_view_release(snapshot);
  s = datafriend_web_database_open_standalone(&options, &error);
  CHECK(s);
  datafriend_web_free(error.data);
  CHECK(datafriend_web_edit_create_entity(&e, s) == 6);
  datafriend_web_edit_free(&e);
  CHECK(datafriend_web_database_close(s, &error) == DF_OK);
  datafriend_web_free(error.data);
  clean(path);
  puts("PASS direct C API: atomic batches, IDs, snapshots, watches, joins, allocation failures");
  return 0;
}
