#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend/db.h"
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
static df_store *store;
static df_view *view;
static void set(unsigned row, unsigned key, int n) {
  df_edit e = {0};
  CHECK(n ? df_edit_set(&e, row, key, df_int(n)) : df_edit_unset(&e, row, key));
  CHECK(df_edit_apply(store, &e) == DF_OK);
  df_edit_free(&e);
}
static int value(df_view *v, unsigned row, unsigned key) {
  df_value raw;
  int64_t n;
  CHECK(df_view_get(v, row, key, &raw) == DF_OK && df_value_int(raw, &n) == DF_OK);
  return (int)n;
}
static void delivered(void *ctx, df_view *result) {
  int *count = ctx;
  CHECK(df_store_view(store) == view);
  if (df_view_size(result))
    CHECK(value(result, 1, BODY) == value(view, 1, BODY));
  ++*count;
}
int main(void) {
  char path[] = "/tmp/datafriend-view-XXXXXX";
  CHECK(mkdtemp(path));
  df_options opts = {path, "view", DF_BUFFERED, 1 << 24};
  df_buffer err = {0};
  store = df_store_open(&opts, &err);
  CHECK(store);
  set(1, KEY, 1);
  set(1, BODY, 12);
  set(2, BODY, 22);
  df_value b;
  view = df_store_view(store);
  CHECK(view && !df_view_size(view));
  CHECK(df_view_get(view, 1, BODY, &b) == DF_UNKNOWN);
  CHECK(df_store_prefer_view(store, true) == DF_OK);
  CHECK(df_store_get(store, 1, BODY, &b) == DF_OK && df_store_get(store, 2, NOTE, &b) == DF_ABSENT);
  df_match filter[] = {{df_var(0), KEY, df_int(1), false},
                       {df_var(0), BODY, df_var(1), true},
                       {df_var(0), NOTE, df_var(2), DF_PULL}};
  int calls = 0;
  df_watch *a =
      df_watch_query(store, (df_query_spec){filter, 3, false}, (df_closure){delivered, &calls});
  CHECK(a && calls == 1 && df_view_size(view) == 1 && value(view, 1, BODY) == 12);
  CHECK(df_view_get(view, 1, NOTE, &b) == DF_ABSENT);
  CHECK(df_view_get(view, 2, NOTE, &b) == DF_UNKNOWN &&
        df_view_get(view, 1, KEY, &b) == DF_UNKNOWN);
  CHECK(df_view_get(view, 2, BODY, &b) == DF_UNKNOWN &&
        df_view_get(a->result, 2, BODY, &b) == DF_ABSENT);
  df_watch *copy = df_watch_query(store, (df_query_spec){filter, 3, false}, (df_closure){0});
  CHECK(copy && copy->result == a->result);
  df_match column = {df_var(0), BODY, df_var(1), true};
  df_watch *all = df_watch_query(store, (df_query_spec){&column, 1, false}, (df_closure){0});
  CHECK(all && df_view_size(view) == 2 && df_view_get(view, 3, BODY, &b) == DF_ABSENT);
  set(1, BODY, 13);
  CHECK(calls == 2 && value(view, 1, BODY) == 13);
  set(1, NOTE, 7);
  CHECK(df_view_size(view) == 3 && value(view, 1, NOTE) == 7);
  df_watch_remove(store, &a);
  CHECK(df_view_size(view) == 3);
  set(1, KEY, 2);
  CHECK(df_view_get(view, 1, NOTE, &b) == DF_UNKNOWN && value(view, 1, BODY) == 13);
  set(1, KEY, 1);
  df_watch_remove(store, &copy);
  CHECK(df_view_size(view) == 2);
  df_index *idx = df_order(all->result, BODY);
  df_watch *range = df_watch_range(idx, df_int(10), df_int(20), (df_closure){0});
  CHECK(range);
  df_watch_remove(store, &all);
  CHECK(df_view_size(view) == 1 && value(view, 1, BODY) == 13);
  CHECK(df_range_set(range, df_int(20), df_int(30)) == DF_OK && value(view, 2, BODY) == 22);
  CHECK(df_view_get(view, 1, BODY, &b) == DF_UNKNOWN);
  set(2, BODY, 24);
  CHECK(value(view, 2, BODY) == 24);
  df_watch_remove(store, &range);
  uint32_t key = BODY;
  df_watch *one = df_watch_entity(store, 1, &key, 1, (df_closure){0});
  CHECK(one && value(view, 1, BODY) == 13);
  set(1, BODY, 0);
  CHECK(df_view_get(view, 1, BODY, &b) == DF_ABSENT &&
        df_view_get(view, 2, BODY, &b) == DF_UNKNOWN);
  df_watch_remove(store, &one);
  df_view *once = df_query_once(store, (df_query_spec){.all = true});
  CHECK(once && !df_view_size(view) && df_view_get(view, 1, BODY, &b) == DF_UNKNOWN);
  df_view_release(once);
  df_watch *wild = df_watch_query(store, (df_query_spec){.all = true}, (df_closure){0});
  CHECK(wild && df_view_get(view, 7, NOTE, &b) == DF_ABSENT && value(view, 2, BODY) == 24);
  CHECK(df_store_prefer_view(store, false) == DF_OK);
  df_view_retain(view);
  CHECK(df_store_close(store, &err) == DF_OK);
  CHECK(!df_view_size(view) && df_view_get(view, 2, BODY, &b) == DF_UNKNOWN);
  df_view_release(view);
  const char *files[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (unsigned i = 0; i < 3; i++) {
    char file[256];
    snprintf(file, sizeof file, "%s/%s", path, files[i]);
    unlink(file);
  }
  CHECK(!rmdir(path));
  return 0;
}
