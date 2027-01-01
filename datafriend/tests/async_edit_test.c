#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_db.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); abort(); } } while (0)
static unsigned seen, failures, resets;
static void observe(void *context, DatafriendView *view) {
  (void)context;
  DatafriendValue v;
  int64_t n;
  if (datafriend_view_get(view, 1, 17, &v) != DF_OK) return;
  CHECK(datafriend_value_int(v, &n) == DF_OK);
  // A rejected local commit republishes a reset view before reporting failure.
  if (n == 1 && seen == 1 && !failures) {
    CHECK(++resets == 1);
    return;
  }
  CHECK(n == ++seen);
}
static void failed(void *context, DatafriendStatus status) {
  DatafriendDatabase *db = context;
  CHECK(status == DF_ERROR && ++failures == 1 && seen == 1 && resets == 1);
  DatafriendEdit edit = {0};
  CHECK(datafriend_set(&edit, 1, 17, datafriend_int(3)));
  CHECK(datafriend_edit_apply_async(db, &edit, (DatafriendFailure){0}) == DF_OK);
  CHECK(datafriend_database_drain(db) && seen == 1);
}
int main(void) {
  char dir[] = "/tmp/df-async-XXXXXX";
  DatafriendBuffer error = {0};
  CHECK(mkdtemp(dir));
  DatafriendStorage *storage = datafriend_storage_open_wire(dir, DF_BUFFERED, 1 << 24, &error);
  CHECK(storage);
  DatafriendDatabase *db = datafriend_database_open(storage, "data", &error);
  CHECK(db);
  unsigned field = 17;
  DatafriendWatch *w = datafriend_watch_entity(db, 1, &field, 1, (DatafriendClosure){observe, NULL});
  CHECK(w);
  DatafriendFailure failure = {failed, db};
  DatafriendEdit edit = {0};
  CHECK(datafriend_edit_create_entity(&edit, db));
  CHECK(datafriend_set(&edit, 1, field, datafriend_int(1)) && datafriend_edit_apply_async(db, &edit, failure) == DF_OK);
  CHECK(!datafriend_edit_pending(&edit) && datafriend_edit_create_entity(&edit, db));
  CHECK(datafriend_set(&edit, 1, field, datafriend_int(99)) && datafriend_edit_apply_async(db, &edit, failure) == DF_OK);
  for (int i = 1; i <= 2; ++i) {
    CHECK(datafriend_set(&edit, 1, field, datafriend_int(i)));
    CHECK(datafriend_edit_apply_async(db, &edit, failure) == DF_OK);
  }
  datafriend_edit_free(&edit);
  DatafriendValue v;
  CHECK(!seen && !failures && datafriend_get(db, 1, field, &v) == DF_ABSENT);
  CHECK(datafriend_storage_close(storage, &error) == DF_ERROR);
  datafriend_free(error.data);
  CHECK(datafriend_database_drain(db) && seen == 2 && failures == 1);
  CHECK(!datafriend_database_drain(db) && seen == 3 && failures == 1);
  for (int i = 0; i < 256; ++i) {
    CHECK(datafriend_set(&edit, 1, field, datafriend_int(3)) && datafriend_edit_apply_async(db, &edit, failure) == DF_OK);
  }
  CHECK(datafriend_set(&edit, 1, field, datafriend_int(4)));
  CHECK(datafriend_edit_apply_async(db, &edit, failure) == DF_ERROR && datafriend_edit_pending(&edit));
  CHECK(!datafriend_database_drain(db) && seen == 3 && failures == 1);
  CHECK(datafriend_edit_apply(db, &edit) == DF_OK && seen == 4);
  datafriend_edit_free(&edit);
  datafriend_watch_remove(db, &w);
  CHECK(datafriend_storage_close(storage, &error) == DF_OK);
  const char *files[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (size_t i = 0; i < 3; ++i) {
    char file[128];
    snprintf(file, sizeof file, "%s/%s", dir, files[i]);
    unlink(file);
  }
  CHECK(!rmdir(dir));
}
