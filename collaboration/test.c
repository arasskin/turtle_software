#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "collaboration.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(x)                                                                                        \
  do {                                                                                                  \
    if (!(x)) {                                                                                         \
      fprintf(stderr, "failed %d: %s\n", __LINE__, #x);                                                 \
      exit(1);                                                                                          \
    }                                                                                                   \
  } while (0)
typedef struct CollaborationTestDb {
  char path[64];
  DatafriendDatabase *db;
} CollaborationTestDb;

static DatafriendDatabase *collaboration_test_open(CollaborationTestDb *t) {
  if (!*t->path) {
    strcpy(t->path, "/tmp/collaboration-test-XXXXXX");
    CHECK(mkdtemp(t->path));
  }
  DatafriendOptions options = {t->path, "source", DF_SYNC, 0};
  DatafriendBuffer err = {0};
  t->db = datafriend_database_open_scoped(&options, &err);
  CHECK(t->db);
  datafriend_free(err.data);
  return t->db;
}
static void collaboration_test_close(CollaborationTestDb *t, bool cleanup) {
  DatafriendBuffer err = {0};
  CHECK(datafriend_database_close(t->db, &err) == DF_OK);
  datafriend_free(err.data);
  if (cleanup) {
    DIR *dir = opendir(t->path);
    CHECK(dir);
    struct dirent *file;
    while ((file = readdir(dir))) {
      if (!strcmp(file->d_name, ".") || !strcmp(file->d_name, "..")) continue;
      CHECK(!unlinkat(dirfd(dir), file->d_name, 0));
    }
    closedir(dir);
    CHECK(!rmdir(t->path));
  }
}
static void collaboration_test_text(Collaboration *d, const char *expected) {
  char *s = collaboration_text(d);
  CHECK(s && !strcmp(s, expected));
  free(s);
}
static void collaboration_test_delta(DatafriendDatabase *db, uint64_t *version,
                                     DatafriendDatabase *mirror) {
  DatafriendBuffer packet = {0}, reply = {0};
  CHECK(datafriend_delta(db, *version, &packet) == 0);
  int result = datafriend_apply_delta(mirror, packet.data, packet.size, &reply);
  if (result) fprintf(stderr, "delta returned %d %.*s\n", result, (int)reply.size, (char *)reply.data);
  CHECK(!result);
  datafriend_free(packet.data);
  datafriend_free(reply.data);
  *version = datafriend_revision(db);
}

static uint32_t collaboration_test_ref(DatafriendDatabase *db, uint32_t e, uint32_t a) {
  DatafriendValue v;
  uint32_t id = 0;
  CHECK(datafriend_get(db, e, a, &v) == DF_OK && datafriend_value_entity(v, &id) == DF_OK);
  return id;
}
static uint32_t collaboration_test_root(DatafriendDatabase *db, const char *key) {
  DatafriendMatch clause = {datafriend_var(0), COLLABORATION_DOCUMENT, datafriend_string_z(key), true};
  DatafriendView *view = datafriend_query_once(db, (DatafriendQuerySpec){&clause, 1, false});
  uint64_t k = 0;
  CHECK(view && datafriend_view_size(view) == 1 && datafriend_view_at(view, 0, &k));
  datafriend_view_release(view);
  return (uint32_t)(k >> 32);
}
static void collaboration_test_multipart(DatafriendDatabase *a, DatafriendDatabase *b,
                                         DatafriendDatabase *c) {
  const char *key = "large.c";
  size_t n = 128 * 1024;
  char *seed = malloc(n + 1);
  CHECK(seed);
  memset(seed, 'a', n);
  seed[n] = 0;
  Collaboration *x = collaboration_create(a, key, 12, "start", seed);
  Collaboration *y = collaboration_join(b, key, 13, a);
  Collaboration *wrong = collaboration_create(c, key, 14, "start", "different");
  CHECK(x && y && wrong);
  CHECK(collaboration_pull(y, c) == COLLABORATION_GENERATION_MISMATCH);
  collaboration_test_text(y, seed);
  CHECK(collaboration_edit(x, &(FugueEdit){0, 1, "b"}, 1) == COLLABORATION_OK);
  CHECK(collaboration_edit(x, &(FugueEdit){1, n - 1, seed + 1}, 1) == COLLABORATION_OK);
  // The peer's first packet is good. Break the second packet after its
  // first part and verify that even the first edit stays invisible.
  uint32_t root = collaboration_test_root(a, key);
  uint32_t tail = collaboration_test_ref(a, root, COLLABORATION_TAIL);
  uint32_t second = collaboration_test_ref(a, tail, COLLABORATION_NEXT_PART);
  DatafriendEdit edit = {0};
  CHECK(datafriend_unset(&edit, tail, COLLABORATION_NEXT_PART) &&
        datafriend_edit_apply(a, &edit) == DF_OK);
  CHECK(!collaboration_open(a, key));
  CHECK(collaboration_pull(y, a) == COLLABORATION_INVALID_LOG);
  CHECK(!collaboration_update_count(y));
  collaboration_test_text(y, seed);
  CHECK(datafriend_set(&edit, tail, COLLABORATION_NEXT_PART, datafriend_entity(second)) &&
        datafriend_edit_apply(a, &edit) == DF_OK);
  datafriend_edit_free(&edit);
#ifdef DATAFRIEND_TESTING
  datafriend_test_commit_failure(b);
  CHECK(collaboration_pull(y, a) == COLLABORATION_STORAGE);
  collaboration_test_text(y, seed);
  CHECK(!collaboration_update_count(y));
#endif
  CHECK(collaboration_pull(y, a) == COLLABORATION_OK);
  CHECK(collaboration_update_count(y) == 2);
  seed[0] = 'b';
  collaboration_test_text(y, seed);
  collaboration_close(y);
  y = collaboration_open(b, key);
  collaboration_test_text(y, seed);
#ifdef DATAFRIEND_TESTING
  datafriend_test_commit_failure(a);
  CHECK(collaboration_compact(x, "next") == COLLABORATION_STORAGE);
  CHECK(collaboration_update_count(x) == 2);
  collaboration_test_text(x, seed);
#endif
  CHECK(collaboration_compact(x, "next") == COLLABORATION_OK);
  DatafriendValue v;
  CHECK(datafriend_get(a, second, COLLABORATION_PAYLOAD, &v) == DF_ABSENT);
  CHECK(collaboration_rejoin(y, a) == COLLABORATION_OK);
  collaboration_test_text(y, seed);
  free(seed);
  collaboration_close(x);
  collaboration_close(y);
  collaboration_close(wrong);
}
static void collaboration_test_rounds(DatafriendDatabase *a, DatafriendDatabase *b,
                                      DatafriendDatabase *c) {
  const char *key = "parallel.c";
  Collaboration *x = collaboration_create(a, key, 11, "start", "");
  Collaboration *y = collaboration_join(b, key, 12, a);
  Collaboration *z = collaboration_join(c, key, 13, b);
  CHECK(x && y && z);
  for (int i = 0; i < 24; i++) {
    CHECK(collaboration_edit(x, &(FugueEdit){0, 0, "α"}, 1) == COLLABORATION_OK);
    CHECK(collaboration_edit(y, &(FugueEdit){0, 0, "b"}, 1) == COLLABORATION_OK);
    CHECK(collaboration_edit(z, &(FugueEdit){0, 0, "🐢"}, 1) == COLLABORATION_OK);
    CHECK(collaboration_pull(y, a) == COLLABORATION_OK);
    CHECK(collaboration_pull(z, b) == COLLABORATION_OK);
    CHECK(collaboration_pull(x, c) == COLLABORATION_OK);
    CHECK(collaboration_pull(y, a) == COLLABORATION_OK);
    char *s = collaboration_text(x);
    CHECK(s && strlen(s) == 7 * (size_t)(i + 1));
    collaboration_test_text(y, s);
    collaboration_test_text(z, s);
    CHECK(collaboration_update_count(z) == 3 * (size_t)(i + 1));
    free(s);
  }
  collaboration_close(x);
  collaboration_close(y);
  collaboration_close(z);
}

#ifdef COLLABORATION_FILES
#include "collaboration_files.h"
static void collaboration_test_write(const char *path, const char *text) {
  FILE *file = fopen(path, "wb");
  CHECK(file && fwrite(text, 1, strlen(text), file) == strlen(text) && !fclose(file));
}
static void collaboration_test_file(const char *path, const char *text) {
  FILE *file = fopen(path, "rb");
  size_t n = strlen(text);
  char *s = malloc(n + 1);
  CHECK(file && s && fread(s, 1, n + 1, file) == n && !memcmp(s, text, n) && !fclose(file));
  free(s);
}
static void collaboration_test_files(void) {
  CollaborationTestDb primary = {0}, peer = {0};
  DatafriendDatabase *a = collaboration_test_open(&primary), *b = collaboration_test_open(&peer);
  CollaborationTestDb relay = {0};
  DatafriendDatabase *mirror = collaboration_test_open(&relay);
  CHECK(collaboration_ensure(mirror));
  datafriend_track(a);
  uint64_t start = datafriend_revision(a);
  char dir[] = "/tmp/collaboration-source-XXXXXX";
  CHECK(mkdtemp(dir));
  char path[128], other[128], link[128];
  snprintf(path, sizeof(path), "%s/main.c", dir);
  snprintf(other, sizeof(other), "%s/other.c", dir);
  snprintf(link, sizeof(link), "%s/link.c", dir);
  collaboration_test_write(path, "x=1; y=2;");
  Collaboration *x = collaboration_files_track(a, "source", 101, "g1", path);
  CHECK(x);
  CHECK(!collaboration_files_track(a, "different", 102, "g1", path));
  CHECK(!collaboration_open(a, "different"));
  collaboration_test_delta(a, &start, mirror);
  for (uint32_t field = COLLABORATION_FILE_PATH; field <= COLLABORATION_FILE_BASE; field++) {
    DatafriendMatch m = {datafriend_var(0), field, datafriend_var(1), true};
    DatafriendView *v = datafriend_query_once(mirror, (DatafriendQuerySpec){&m, 1, false});
    CHECK(v && !datafriend_view_size(v));
    datafriend_view_release(v);
  }
  Collaboration *y = collaboration_join(b, "source", 102, mirror);
  collaboration_test_close(&relay, true);
  CHECK(y);
  uint64_t published = datafriend_revision(a);
#ifdef DATAFRIEND_TESTING
  datafriend_test_commit_failure(a);
  CHECK(collaboration_files_checkout(x, link) == COLLABORATION_STORAGE);
  collaboration_test_file(link, "x=1; y=2;");
  collaboration_test_write(link, "edited");
  CHECK(collaboration_files_attach(x, link) == COLLABORATION_DIRTY);
  collaboration_test_write(link, "x=1; y=2;");
  CHECK(collaboration_files_attach(x, link) == COLLABORATION_OK);
  CHECK(!unlink(link));
#endif
  CHECK(collaboration_files_checkout(x, other) == COLLABORATION_OK);
  CHECK(published == datafriend_revision(a));
  CHECK(collaboration_files_checkout(y, other) == COLLABORATION_DIRTY);
  collaboration_test_file(other, "x=1; y=2;");
  CHECK(collaboration_edit(y, &(FugueEdit){2, 1, "10"}, 1) == COLLABORATION_OK);
  CHECK(collaboration_pull(x, b) == COLLABORATION_OK);
  collaboration_test_write(path, "x=1; y=20;");
  CHECK(collaboration_files_refresh(x, path) == COLLABORATION_DIRTY);
  CHECK(collaboration_files_save(x, path, NULL) == COLLABORATION_OK);
  collaboration_test_file(path, "x=1; y=20;");
  collaboration_test_text(x, "x=10; y=20;");
  CHECK(collaboration_files_save(x, path, NULL) == COLLABORATION_OK &&
        collaboration_update_count(x) == 2);
  collaboration_close(x);
  collaboration_test_close(&primary, false);
  a = collaboration_test_open(&primary);
  x = collaboration_open(a, "source");
  CHECK(x);
  collaboration_test_write(path, "x=1; y=30;");
#ifdef DATAFRIEND_TESTING
  datafriend_test_commit_failure(a);
  CHECK(collaboration_files_save(x, path, NULL) == COLLABORATION_STORAGE);
  collaboration_test_text(x, "x=10; y=20;");
#endif
  CHECK(collaboration_files_save(x, path, NULL) == COLLABORATION_OK);
  collaboration_test_text(x, "x=10; y=30;");
  CHECK(collaboration_pull(y, a) == COLLABORATION_OK);
  collaboration_test_text(y, "x=10; y=30;");
  CHECK(collaboration_compact(x, "g2") == COLLABORATION_OK);
  collaboration_test_write(path, "x=1; y=40;");
  CHECK(collaboration_files_save(x, path, NULL) == COLLABORATION_OK);
  collaboration_test_text(x, "x=10; y=40;");
#ifdef DATAFRIEND_TESTING
  datafriend_test_commit_failure(a);
  CHECK(collaboration_files_refresh(x, path) == COLLABORATION_STORAGE);
  collaboration_test_file(path, "x=10; y=40;");
  CHECK(collaboration_files_save(x, path, NULL) == COLLABORATION_OK);
#endif
  CHECK(collaboration_files_refresh(x, path) == COLLABORATION_OK);
  collaboration_test_file(path, "x=10; y=40;");
  CHECK(collaboration_files_refresh(x, other) == COLLABORATION_OK);
  collaboration_test_file(other, "x=10; y=40;");
  CHECK(collaboration_edit(x, &(FugueEdit){2, 2, "2"}, 1) == COLLABORATION_OK);
  collaboration_test_write(path, "x=3; y=40;");
  char *preview = NULL;
  CHECK(collaboration_files_save(x, path, &preview) == COLLABORATION_CONFLICT);
  CHECK(preview && strstr(preview, "<<<<<<< live\n") && strstr(preview, "||||||| base\n") &&
        strstr(preview, "\n=======\n") && strstr(preview, ">>>>>>> incoming"));
  collaboration_test_text(x, "x=2; y=40;");
  collaboration_test_file(path, "x=3; y=40;");
  collaboration_test_write(path, preview);
  free(preview);
  CHECK(collaboration_files_save(x, path, NULL) == COLLABORATION_INVALID);
  collaboration_test_write(path, "x=4; y=40;");
  CHECK(collaboration_files_resolve(x, path, "old") == COLLABORATION_STALE);
  CHECK(collaboration_files_resolve(x, path, "x=2; y=40;") == COLLABORATION_OK);
  collaboration_test_text(x, "x=4; y=40;");
  CHECK(!symlink(path, link));
  CHECK(!collaboration_files_track(a, "linked", 42, "g", link));
  CHECK(!unlink(link));
  CHECK(!unlink(other));
  CHECK(collaboration_files_save(x, other, NULL) == COLLABORATION_MISSING);
  CHECK(!symlink(path, other));
  CHECK(collaboration_files_refresh(x, other) == COLLABORATION_IO);
  CHECK(!unlink(other) && !unlink(path) && !rmdir(dir));
  collaboration_close(x);
  collaboration_close(y);
  collaboration_test_close(&primary, true);
  collaboration_test_close(&peer, true);
  puts("ok: plain text files, stale saves, restart, refresh, conflict and resolution");
}
#endif

#ifdef COLLABORATION_VERSIONS
#include "collaboration_versions.h"
static void collaboration_test_versions(DatafriendDatabase *a, DatafriendDatabase *b) {
  Collaboration *main_doc = collaboration_create(a, "main", 17, "g1", "int x = 1;\nint y = 2;\n");
  CHECK(main_doc);
  CollaborationVersion start = collaboration_versions_snapshot(main_doc);
  CHECK(start && !collaboration_update_count(main_doc));
  Collaboration *fork = collaboration_versions_fork(a, start, "experiment", 17, "g1");
  CHECK(fork && collaboration_versions_head(fork) == start);
  Collaboration *peer = collaboration_join(b, "experiment", 23, a);
  CHECK(peer);
  CHECK(collaboration_edit(peer, &(FugueEdit){19, 1, "20"}, 1) == COLLABORATION_OK);
  CHECK(collaboration_pull(fork, b) == COLLABORATION_OK);
  CollaborationVersion right = collaboration_versions_snapshot(fork);
  CHECK(right && right != start);
  CHECK(collaboration_edit(main_doc, &(FugueEdit){8, 1, "10"}, 1) == COLLABORATION_OK);
  CHECK(collaboration_versions_merge(main_doc, right, NULL) == COLLABORATION_DIRTY);
  CollaborationVersion left = collaboration_versions_snapshot(main_doc);
  CHECK(left);
#ifdef DATAFRIEND_TESTING
  datafriend_test_commit_failure(a);
  CHECK(collaboration_versions_merge(main_doc, right, NULL) == COLLABORATION_STORAGE);
  CHECK(collaboration_versions_head(main_doc) == left);
  collaboration_test_text(main_doc, "int x = 10;\nint y = 2;\n");
#endif
  CHECK(collaboration_versions_merge(main_doc, right, NULL) == COLLABORATION_OK);
  CollaborationVersion both = collaboration_versions_head(main_doc);
  CHECK(collaboration_test_ref(a, both, COLLABORATION_PARENT) == left);
  CHECK(collaboration_test_ref(a, both, COLLABORATION_SECOND_PARENT) == right);
  CHECK(collaboration_update_count(main_doc) == 2);
  collaboration_test_text(main_doc, "int x = 10;\nint y = 20;\n");
  CHECK(collaboration_versions_merge(main_doc, right, NULL) == COLLABORATION_OK);
  CHECK(collaboration_versions_head(main_doc) == both);
  CHECK(collaboration_versions_merge(fork, both, NULL) == COLLABORATION_OK);
  CHECK(collaboration_versions_head(fork) == both);
  CHECK(collaboration_pull(peer, a) == COLLABORATION_OK);
  collaboration_test_text(peer, "int x = 10;\nint y = 20;\n");
  CHECK(collaboration_compact(main_doc, "g2") == COLLABORATION_OK);
  char *old = collaboration_versions_text(a, start);
  CHECK(old && !strcmp(old, "int x = 1;\nint y = 2;\n"));
  free(old);
  CHECK(collaboration_edit(main_doc, &(FugueEdit){8, 2, "4"}, 1) == COLLABORATION_OK);
  CHECK(collaboration_edit(fork, &(FugueEdit){8, 2, "5"}, 1) == COLLABORATION_OK);
  left = collaboration_versions_snapshot(main_doc);
  right = collaboration_versions_snapshot(fork);
  char *preview = NULL;
  CHECK(collaboration_versions_merge(main_doc, right, &preview) == COLLABORATION_CONFLICT);
  CHECK(preview && strstr(preview, "<<<<<<< live"));
  free(preview);
  CHECK(collaboration_versions_head(main_doc) == left);
  CHECK(collaboration_versions_resolve(main_doc, both, right, "stale") == COLLABORATION_STALE);
  CHECK(collaboration_versions_resolve(main_doc, left, right, "int x = 6;\nint y = 20;\n") ==
        COLLABORATION_OK);
  collaboration_test_text(main_doc, "int x = 6;\nint y = 20;\n");
  collaboration_close(main_doc);
  collaboration_close(fork);
  collaboration_close(peer);
  puts("ok: fork, live peer edit, merge, fast-forward, immutable snapshots and conflicts");
}
#endif

#include "collaboration_checkout.h"
static void collaboration_test_checkout(DatafriendDatabase *db) {
  Collaboration *d = collaboration_create(db, "buffer", 91, "g1", "x=1; y=2;");
  CollaborationCheckout *a = collaboration_checkout_open(d), *b = collaboration_checkout_open(d);
  CHECK(a && b);
  CHECK(collaboration_checkout_save(a, "x=10; y=2;", NULL) == COLLABORATION_OK);
  CHECK(collaboration_checkout_refresh(b, "x=1; y=20;") == COLLABORATION_DIRTY);
  CHECK(collaboration_checkout_save(b, "x=1; y=20;", NULL) == COLLABORATION_OK);
  CHECK(!strcmp(collaboration_checkout_base(b), "x=1; y=20;"));
  collaboration_test_text(d, "x=10; y=20;");
  CHECK(collaboration_compact(d, "g2") == COLLABORATION_OK);
  CHECK(collaboration_checkout_save(b, "x=1; y=30;", NULL) == COLLABORATION_OK);
  CHECK(collaboration_checkout_refresh(b, collaboration_checkout_base(b)) == COLLABORATION_OK);
  CHECK(!strcmp(collaboration_checkout_base(b), "x=10; y=30;"));
  char *preview = NULL;
  CHECK(collaboration_checkout_save(a, "x=10; y=4;", &preview) == COLLABORATION_CONFLICT);
  CHECK(preview && strstr(preview, "<<<<<<< live"));
  free(preview);
  CHECK(collaboration_checkout_resolve(a, "x=10; y=5;", "stale") == COLLABORATION_STALE);
  CHECK(collaboration_checkout_resolve(a, "x=10; y=5;", collaboration_checkout_base(b)) ==
        COLLABORATION_OK);
  collaboration_test_text(d, "x=10; y=5;");
  collaboration_checkout_close(a);
  collaboration_checkout_close(b);
  collaboration_close(d);
}

#ifdef COLLABORATION_WATCH
#include "collaboration_watch.h"
#include <errno.h>
#include <poll.h>
static void collaboration_test_notify(void *context) {
  int fd = *(int *)context;
  ssize_t sent;
  do sent = write(fd, "!", 1);
  while (sent < 0 && errno == EINTR);
  CHECK(sent == 1);
}
static bool collaboration_test_notified(int fd, int ms) {
  struct pollfd p = {fd, POLLIN, 0};
  int n;
  do n = poll(&p, 1, ms);
  while (n < 0 && errno == EINTR);
  CHECK(n >= 0);
  if (!n) return false;
  char byte;
  CHECK(read(fd, &byte, 1) == 1);
  return true;
}
static void collaboration_test_watch(DatafriendDatabase *db) {
  char dir[] = "/tmp/collaboration-watch-XXXXXX";
  CHECK(mkdtemp(dir));
  char path[128], temp[128];
  snprintf(path, sizeof(path), "%s/test.c", dir);
  snprintf(temp, sizeof(temp), "%s/editor.tmp", dir);
  collaboration_test_write(path, "abc");
  Collaboration *d = collaboration_files_track(db, "watch", 81, "g1", path);
  int wake[2];
  CHECK(d && !pipe(wake));
  CHECK(!collaboration_watch(d, temp, collaboration_test_notify, &wake[1]));
  CollaborationWatch *watch = collaboration_watch(d, path, collaboration_test_notify, &wake[1]);
  CHECK(watch && collaboration_test_notified(wake[0], 500));
  CHECK(collaboration_watch_sync(watch, NULL) == COLLABORATION_OK);
  // The OS may deliver a coalesced creation event for the initial file.
  for (int i = 0; i < 3 && collaboration_test_notified(wake[0], 250); i++)
    CHECK(collaboration_watch_sync(watch, NULL) == COLLABORATION_OK);
  collaboration_test_write(temp, "ignored");
  CHECK(!collaboration_test_notified(wake[0], 250));
  collaboration_test_write(path, "abc1");
  CHECK(collaboration_test_notified(wake[0], 4000));
  CHECK(collaboration_watch_sync(watch, NULL) == COLLABORATION_OK);
  collaboration_test_text(d, "abc1");
  CHECK(collaboration_update_count(d) == 1);
  // An editor can replace the inode and then keep writing to the new path.
  collaboration_test_write(temp, "abc2");
  CHECK(!rename(temp, path));
  CHECK(collaboration_test_notified(wake[0], 4000));
  CHECK(collaboration_watch_sync(watch, NULL) == COLLABORATION_OK);
  collaboration_test_text(d, "abc2");
  collaboration_test_write(path, "abc3");
  CHECK(collaboration_test_notified(wake[0], 4000));
  CHECK(collaboration_watch_sync(watch, NULL) == COLLABORATION_OK);
  collaboration_test_text(d, "abc3");
  Collaboration *second = collaboration_open(db, "watch");
  CHECK(second && collaboration_edit(second, &(FugueEdit){3, 1, "4"}, 1) == COLLABORATION_OK);
  collaboration_close(second);
  CHECK(collaboration_test_notified(wake[0], 500));
  CHECK(collaboration_watch_sync(watch, NULL) == COLLABORATION_OK);
  collaboration_test_file(path, "abc4");
  // A refresh can trigger a file event but it must not generate an edit loop.
  CHECK(collaboration_test_notified(wake[0], 4000));
  CHECK(collaboration_watch_sync(watch, NULL) == COLLABORATION_OK);
  CHECK(collaboration_update_count(d) == 4);
  CHECK(!collaboration_test_notified(wake[0], 250));
  collaboration_test_write(path, "abc5");
  CHECK(collaboration_edit(d, &(FugueEdit){3, 1, "6"}, 1) == COLLABORATION_OK);
  CHECK(collaboration_test_notified(wake[0], 500));
  char *preview = NULL;
  CollaborationResult status = collaboration_watch_sync(watch, &preview);
  if (status == COLLABORATION_DIRTY) {
    CHECK(collaboration_test_notified(wake[0], 4000));
    status = collaboration_watch_sync(watch, &preview);
  }
  CHECK(status == COLLABORATION_CONFLICT && preview);
  free(preview);
  collaboration_test_text(d, "abc6");
  collaboration_test_file(path, "abc5");
  collaboration_watch_stop(watch);
  collaboration_close(d);
  CHECK(!unlink(path) && !rmdir(dir));
  close(wake[0]);
  close(wake[1]);
  puts("ok: native notifications, in-place write, atomic replacement, reverse refresh, no echo, "
       "conflict");
}
#endif

int main(void) {
#ifdef COLLABORATION_FILES
  collaboration_test_files();
#endif
  CollaborationTestDb alice = {0}, bob = {0}, relay = {0}, other = {0};
  DatafriendDatabase *a = collaboration_test_open(&alice), *b = collaboration_test_open(&bob);
  DatafriendDatabase *mirror = collaboration_test_open(&relay), *c = collaboration_test_open(&other);
  CHECK(collaboration_ensure(mirror));
  datafriend_track(a);
  uint64_t sent = datafriend_revision(a);
  const char *key = "math.c";
  Collaboration *x = collaboration_create(a, key, 41, "v1", "x=1; y=2;");
  CHECK(x);
  CHECK(!collaboration_create(a, key, 41, "v1", "duplicate"));
  CHECK(!collaboration_join(b, key, 41, a));
  const char *side = "trial";
  Collaboration *trial = collaboration_create(b, side, 42, "v1", "");
  CHECK(trial);
  collaboration_test_text(trial, "");
  collaboration_test_delta(a, &sent, mirror);
  Collaboration *y = collaboration_join(b, key, 42, mirror);
  CHECK(y);
  Collaboration *stale = collaboration_open(a, key);
  CHECK(stale);
  CHECK(collaboration_edit(x, &(FugueEdit){2, 1, "10"}, 1) == COLLABORATION_OK);
  CHECK(collaboration_edit(stale, &(FugueEdit){0, 0, "!"}, 1) == COLLABORATION_STALE);
  CHECK(!collaboration_text(stale));
  collaboration_close(stale);
  CHECK(collaboration_edit(y, &(FugueEdit){7, 1, "20"}, 1) == COLLABORATION_OK);
  CHECK(collaboration_pull(y, mirror) == COLLABORATION_OK);
  collaboration_test_text(y, "x=1; y=20;");
  collaboration_test_delta(a, &sent, mirror);
  CHECK(collaboration_pull(y, mirror) == COLLABORATION_OK);
  CHECK(collaboration_pull(x, b) == COLLABORATION_OK);
  collaboration_test_text(x, "x=10; y=20;");
  collaboration_test_text(y, "x=10; y=20;");
  CHECK(collaboration_update_count(x) == 2 && collaboration_update_count(y) == 2);
  uint64_t before = datafriend_revision(a);
  CHECK(collaboration_pull(x, b) == COLLABORATION_OK && datafriend_revision(a) == before);
  collaboration_close(x);
  collaboration_test_close(&alice, false);
  a = collaboration_test_open(&alice);
  x = collaboration_open(a, key);
  CHECK(x && collaboration_update_count(x) == 2);
  collaboration_test_text(x, "x=10; y=20;");
  FugueEdit edits[] = {{0, 1, "alpha"}, {6, 1, "β"}};
#ifdef DATAFRIEND_TESTING
  datafriend_test_commit_failure(a);
  CHECK(collaboration_edit(x, edits, 2) == COLLABORATION_STORAGE);
  collaboration_test_text(x, "x=10; y=20;");
  CHECK(collaboration_update_count(x) == 2);
#endif
  CHECK(collaboration_edit(x, edits, 2) == COLLABORATION_OK);
  CHECK(collaboration_pull(y, a) == COLLABORATION_OK);
  collaboration_test_text(y, "alpha=10; β=20;");
  CHECK(collaboration_update_count(y) == 3);
  Collaboration *z = collaboration_join(c, key, 43, b);
  CHECK(z);
  CHECK(collaboration_edit(z, &(FugueEdit){0, 0, "// "}, 1) == COLLABORATION_OK);
  CHECK(collaboration_compact(y, "v1") == COLLABORATION_INVALID);
  CHECK(collaboration_compact(y, "v2") == COLLABORATION_OK);
  CHECK(!collaboration_update_count(y) && !strcmp(collaboration_generation(y), "v2"));
  CHECK(collaboration_pull(x, b) == COLLABORATION_GENERATION_MISMATCH);
  CHECK(collaboration_rejoin(z, b) == COLLABORATION_GENERATION_MISMATCH);
  collaboration_test_text(z, "// alpha=10; β=20;");
  CHECK(collaboration_rejoin(x, b) == COLLABORATION_OK);
  CHECK(collaboration_edit(y, &(FugueEdit){0, 5, "α"}, 1) == COLLABORATION_OK);
  CHECK(collaboration_pull(x, b) == COLLABORATION_OK);
  collaboration_test_text(x, "α=10; β=20;");
  collaboration_test_text(trial, "");
  collaboration_test_multipart(a, b, c);
  collaboration_test_rounds(a, b, c);
  collaboration_test_checkout(a);
#ifdef COLLABORATION_WATCH
  collaboration_test_watch(a);
#endif
#ifdef COLLABORATION_VERSIONS
  collaboration_test_versions(a, b);
#endif
  collaboration_test_text(trial, "");
  collaboration_test_text(x, "α=10; β=20;");
  collaboration_close(trial);
  collaboration_close(x);
  collaboration_close(y);
  collaboration_close(z);
  collaboration_test_close(&alice, true);
  collaboration_test_close(&bob, true);
  collaboration_test_close(&relay, true);
  collaboration_test_close(&other, true);
  puts("ok: three writers, mirrors, multipart recovery, reopen, compaction, rejoin");
}
