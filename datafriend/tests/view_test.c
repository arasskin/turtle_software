#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_db.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#define CHECK(expr)                                                                                \
  do {                                                                                             \
    if (!(expr)) {                                                                                 \
      fprintf(stderr, "%d: %s\n", __LINE__, #expr);                                                \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)
enum { KEY = 1, BODY = 2, NOTE = 3 };
static DatafriendDatabase *ns;
static DatafriendView *view;
static void set(unsigned row, unsigned key, int n) {
  DatafriendEdit e = {0};
  CHECK(n ? datafriend_set(&e, row, key, datafriend_int(n)) : datafriend_unset(&e, row, key));
  CHECK(datafriend_edit_apply(ns, &e) == DF_OK);
  datafriend_edit_free(&e);
}
static int value(DatafriendView *v, unsigned row, unsigned key) {
  DatafriendValue raw;
  int64_t n;
  CHECK(datafriend_view_get(v, row, key, &raw) == DF_OK && datafriend_value_int(raw, &n) == DF_OK);
  return (int)n;
}
static void delivered(void *ctx, DatafriendView *result) {
  int *count = ctx;
  CHECK(datafriend_database_view(ns) == view);
  if (datafriend_view_size(result))
    CHECK(value(result, 1, BODY) == value(view, 1, BODY));
  ++*count;
}
int main(void) {
  char path[] = "/tmp/datafriend-view-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendOptions opts = {path, "view", DF_BUFFERED, 1 << 24};
  DatafriendBuffer err = {0};
  ns = datafriend_database_open_standalone(&opts, &err);
  CHECK(ns);
  set(1, KEY, 1);
  set(1, BODY, 12);
  set(2, BODY, 22);
  DatafriendValue b;
  view = datafriend_database_view(ns);
  CHECK(view && !datafriend_view_size(view));
  CHECK(datafriend_view_get(view, 1, BODY, &b) == DF_UNKNOWN);
  CHECK(datafriend_database_prefer_view(ns, true) == DF_OK);
  CHECK(datafriend_get(ns, 1, BODY, &b) == DF_OK && datafriend_get(ns, 2, NOTE, &b) == DF_ABSENT);
  DatafriendMatch filter[] = {{datafriend_var(0), KEY, datafriend_int(1), false},
                       {datafriend_var(0), BODY, datafriend_var(1), true},
                       {datafriend_var(0), NOTE, datafriend_var(2), DF_PULL}};
  int calls = 0;
  DatafriendWatch *a =
      datafriend_watch_query(ns, (DatafriendQuerySpec){filter, 3, false}, (DatafriendClosure){delivered, &calls});
  CHECK(a && calls == 1 && datafriend_view_size(view) == 1 && value(view, 1, BODY) == 12);
  CHECK(datafriend_view_get(view, 1, NOTE, &b) == DF_ABSENT);
  CHECK(datafriend_view_get(view, 2, NOTE, &b) == DF_UNKNOWN &&
        datafriend_view_get(view, 1, KEY, &b) == DF_UNKNOWN);
  CHECK(datafriend_view_get(view, 2, BODY, &b) == DF_UNKNOWN &&
        datafriend_view_get(a->result, 2, BODY, &b) == DF_ABSENT);
  DatafriendWatch *copy = datafriend_watch_query(ns, (DatafriendQuerySpec){filter, 3, false}, (DatafriendClosure){0});
  CHECK(copy && copy->result == a->result);
  DatafriendMatch column = {datafriend_var(0), BODY, datafriend_var(1), true};
  DatafriendWatch *all = datafriend_watch_query(ns, (DatafriendQuerySpec){&column, 1, false}, (DatafriendClosure){0});
  CHECK(all && datafriend_view_size(view) == 2 && datafriend_view_get(view, 3, BODY, &b) == DF_ABSENT);
  set(1, BODY, 13);
  CHECK(calls == 2 && value(view, 1, BODY) == 13);
  set(1, NOTE, 7);
  CHECK(datafriend_view_size(view) == 3 && value(view, 1, NOTE) == 7);
  datafriend_watch_remove(ns, &a);
  CHECK(datafriend_view_size(view) == 3);
  set(1, KEY, 2);
  CHECK(datafriend_view_get(view, 1, NOTE, &b) == DF_UNKNOWN && value(view, 1, BODY) == 13);
  set(1, KEY, 1);
  datafriend_watch_remove(ns, &copy);
  CHECK(datafriend_view_size(view) == 2);
  DatafriendIndex *idx = datafriend_order(all->result, BODY);
  DatafriendWatch *range = datafriend_watch_range(idx, datafriend_int(10), datafriend_int(20), (DatafriendClosure){0});
  CHECK(range);
  datafriend_watch_remove(ns, &all);
  CHECK(datafriend_view_size(view) == 1 && value(view, 1, BODY) == 13);
  CHECK(datafriend_range_set(range, datafriend_int(20), datafriend_int(30)) == DF_OK && value(view, 2, BODY) == 22);
  CHECK(datafriend_view_get(view, 1, BODY, &b) == DF_UNKNOWN);
  set(2, BODY, 24);
  CHECK(value(view, 2, BODY) == 24);
  datafriend_watch_remove(ns, &range);
  uint32_t key = BODY;
  DatafriendWatch *one = datafriend_watch_entity(ns, 1, &key, 1, (DatafriendClosure){0});
  CHECK(one && value(view, 1, BODY) == 13);
  set(1, BODY, 0);
  CHECK(datafriend_view_get(view, 1, BODY, &b) == DF_ABSENT &&
        datafriend_view_get(view, 2, BODY, &b) == DF_UNKNOWN);
  datafriend_watch_remove(ns, &one);
  DatafriendView *once = datafriend_query_once(ns, (DatafriendQuerySpec){.all = true});
  CHECK(once && !datafriend_view_size(view) && datafriend_view_get(view, 1, BODY, &b) == DF_UNKNOWN);
  datafriend_view_release(once);
  DatafriendWatch *wild = datafriend_watch_query(ns, (DatafriendQuerySpec){.all = true}, (DatafriendClosure){0});
  CHECK(wild && datafriend_view_get(view, 7, NOTE, &b) == DF_ABSENT && value(view, 2, BODY) == 24);
  CHECK(datafriend_database_prefer_view(ns, false) == DF_OK);
  datafriend_view_retain(view);
  CHECK(datafriend_database_close(ns, &err) == DF_OK);
  CHECK(!datafriend_view_size(view) && datafriend_view_get(view, 2, BODY, &b) == DF_UNKNOWN);
  datafriend_view_release(view);
  const char *files[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (unsigned i = 0; i < 3; i++) {
    char file[256];
    snprintf(file, sizeof file, "%s/%s", path, files[i]);
    unlink(file);
  }
  CHECK(!rmdir(path));
  return 0;
}
