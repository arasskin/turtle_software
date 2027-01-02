#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "collaboration_sharing.h"
#ifdef COLLABORATION_VERSIONS
#include "collaboration_versions.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x)                                                                                        \
  do {                                                                                                  \
    if (!(x)) {                                                                                         \
      fprintf(stderr, "failed %d: %s\n", __LINE__, #x);                                                 \
      exit(1);                                                                                          \
    }                                                                                                   \
  } while (0)

typedef struct {
  char dir[64], key[65];
  void *signer;
  DatafriendDatabase *db;
  CollaborationPublisher *publisher;
} Owner;

static DatafriendDatabase *open_db(char *dir, const char *key) {
  DatafriendBuffer error = {0};
  if (!*dir) {
    strcpy(dir, "/tmp/sharing-test-XXXXXX");
    CHECK(mkdtemp(dir));
  }
  DatafriendOptions options = {dir, key, DF_SYNC, 64 << 20};
  DatafriendDatabase *db = datafriend_database_open_scoped(&options, &error);
  CHECK(db);
  return db;
}

static void close_db(DatafriendDatabase *db, const char *dir, bool cleanup) {
  DatafriendBuffer error = {0};
  CHECK(datafriend_database_close(db, &error) == DF_OK);
  if (!cleanup) return;
  const char *files[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (unsigned i = 0; i < 3; ++i) {
    char path[128];
    snprintf(path, sizeof path, "%s/%s", dir, files[i]);
    unlink(path);
  }
  CHECK(!rmdir(dir));
}

static void open_owner(Owner *o, DatafriendNetwork *network) {
  if (!o->signer) {
    DatafriendBuffer key = {0};
    o->signer = datafriend_identity_open(NULL, 0, 1, &key);
    CHECK(o->signer && key.size == 32);
    for (int i = 0; i < 32; i++) snprintf(o->key + 2 * i, 3, "%02x", key.data[i]);
    datafriend_free(key.data);
  }
  o->db = open_db(o->dir, o->key);
  o->publisher = collaboration_publisher_open(o->db, network, o->signer);
  CHECK(o->publisher);
}

static void close_owner(Owner *o, bool cleanup) {
  CHECK(collaboration_publisher_close(o->publisher));
  close_db(o->db, o->dir, cleanup);
  if (cleanup) datafriend_identity_close(o->signer);
}

static bool has_text(DatafriendDatabase *db, const char *expected) {
  Collaboration *doc = collaboration_open(db, "main");
  if (!doc) return false;
  char *text = collaboration_text(doc);
  bool same = text && !strcmp(text, expected);
  free(text);
  collaboration_close(doc);
  return same;
}

static void edit(Owner *o, const char *s) {
  Collaboration *doc = collaboration_open(o->db, "main");
  CHECK(doc && collaboration_edit(doc, &(FugueEdit){0, 1, s}, 1) == COLLABORATION_OK);
  collaboration_close(doc);
}

static int64_t number(DatafriendDatabase *db, uint32_t entity, uint32_t attr) {
  DatafriendValue v;
  int64_t value;
  CHECK(datafriend_get(db, entity, attr, &v) == DF_OK && datafriend_value_int(v, &value) == DF_OK);
  return value;
}

static void policy(Owner *o, CollaborationSharing mode, bool withdrawing) {
  CHECK(collaboration_sharing(o->publisher) == mode);
  CHECK(collaboration_withdrawing(o->publisher) == withdrawing);
  CHECK(number(o->db, 0, COLLABORATION_SHARING_MODE) == mode);
  CHECK(number(o->db, 0, COLLABORATION_WITHDRAWING) == withdrawing);
  for (uint32_t attr = COLLABORATION_DOCUMENT; attr <= COLLABORATION_WITHDRAWING; ++attr) {
    uint32_t row = datafriend_attribute_entity(o->db, attr);
    if (!row) continue;
    bool shared = attr <= COLLABORATION_SECOND_PARENT && mode != COLLABORATION_PRIVATE;
    CHECK(number(o->db, row, DF_ATTRIBUTE_DISTRIBUTION) == (shared ? df_published : df_local));
  }
}

static void set(Owner *o, CollaborationSharing mode) {
  CHECK(collaboration_set_sharing(o->publisher, mode));
  CHECK(collaboration_set_sharing(o->publisher, mode));
  policy(o, mode, mode == COLLABORATION_PRIVATE);
}

static void wait_for(DatafriendNetwork *net, Owner *a, DatafriendDatabase *mirror, uint32_t root,
                     const char *expected) {
  for (int i = 0; i < 5000; ++i) {
    datafriend_network_pump(net, 2000);
    CHECK(collaboration_publisher_update(a->publisher));
    if (datafriend_network_settled(net) && !collaboration_withdrawing(a->publisher)) {
      DatafriendValue v;
      if (expected ? has_text(mirror, expected)
                   : datafriend_get(mirror, root, COLLABORATION_DOCUMENT, &v) == DF_ABSENT)
        return;
    }
    nanosleep(&(struct timespec){.tv_nsec = 3000000}, NULL);
  }
  fprintf(stderr, "Timed out waiting for %s: %s\n", expected ? expected : "withdrawal",
          datafriend_network_error(net));
  exit(1);
}

int main(int argc, char **argv) {
  CHECK(argc == 1 || argc == 3);
  bool live = argc == 3;
  DatafriendBuffer error = {0};
  DatafriendNetwork *net =
      datafriend_network_open(live ? argv[1] : "127.0.0.1", live ? atoi(argv[2]) : 7777, &error);
  CHECK(net);
  datafriend_network_online(net, 0);
  Owner a = {0}, b = {0};
  open_owner(&a, net);
  open_owner(&b, net);
  policy(&a, COLLABORATION_PRIVATE, false);
  CHECK(!collaboration_set_sharing(a.publisher, COLLABORATION_PAUSED));
  CHECK(!collaboration_set_sharing(a.publisher, (CollaborationSharing)99));
  Collaboration *doc = collaboration_create(a.db, "main", 1, "v1", "A");
  CHECK(doc);
  uint32_t root = collaboration_root(doc);
#ifdef COLLABORATION_VERSIONS
  CollaborationVersion version = collaboration_versions_snapshot(doc);
  CHECK(version);
  Collaboration *trial = collaboration_versions_fork(a.db, version, "trial", 1, "v1");
  CHECK(trial);
  uint32_t fork_root = collaboration_root(trial);
  collaboration_close(trial);
#endif
  collaboration_close(doc);
  doc = collaboration_create(b.db, "main", 2, "v1", "X");
  CHECK(doc);
  uint32_t root_b = collaboration_root(doc);
  collaboration_close(doc);
  char dir_a[64] = {0}, dir_b[64] = {0};
  DatafriendDatabase *ma = open_db(dir_a, a.key), *mb = open_db(dir_b, b.key);
  CHECK(collaboration_ensure(ma) && collaboration_ensure(mb));
  CHECK(datafriend_network_follow(net, ma, &error) && datafriend_network_follow(net, mb, &error));
  set(&a, COLLABORATION_SHARING);
  set(&b, COLLABORATION_SHARING);
  if (live) {
    datafriend_network_online(net, 1);
    wait_for(net, &a, ma, root, "A");
    wait_for(net, &a, mb, 0, "X");
    DatafriendValue v;
    CHECK(datafriend_get(ma, 0, COLLABORATION_SHARING_MODE, &v) == DF_ABSENT);
#ifdef COLLABORATION_VERSIONS
    CHECK(datafriend_get(ma, fork_root, COLLABORATION_HEAD, &v) == DF_OK);
    CHECK(datafriend_get(ma, version, COLLABORATION_VERSION_TEXT, &v) == DF_OK);
#endif
  }
#ifdef DATAFRIEND_TESTING
  datafriend_test_commit_failure(a.db);
  CHECK(!collaboration_set_sharing(a.publisher, COLLABORATION_PAUSED));
  policy(&a, COLLABORATION_SHARING, false);
#endif
  set(&a, COLLABORATION_PAUSED);
  edit(&a, "B");
  close_owner(&a, false);
  open_owner(&a, net);
  policy(&a, COLLABORATION_PAUSED, false);
  edit(&b, "Y");
  if (live) {
    wait_for(net, &a, mb, 0, "Y");
    CHECK(has_text(ma, "A"));
  }
  set(&a, COLLABORATION_SHARING);
  if (live) wait_for(net, &a, ma, root, "B");
  set(&a, COLLABORATION_PAUSED);
  datafriend_network_online(net, 0);
#ifdef DATAFRIEND_TESTING
  datafriend_test_commit_failure(a.db);
  CHECK(!collaboration_set_sharing(a.publisher, COLLABORATION_PRIVATE));
  policy(&a, COLLABORATION_PAUSED, false);
#endif
  set(&a, COLLABORATION_PRIVATE);
  edit(&a, "C");
  CHECK(collaboration_publisher_update(a.publisher));
  close_owner(&a, false);
  open_owner(&a, net);
  policy(&a, COLLABORATION_PRIVATE, true);
  CHECK(has_text(a.db, "C"));
  if (live) {
    datafriend_network_online(net, 1);
    wait_for(net, &a, ma, root, NULL);
    policy(&a, COLLABORATION_PRIVATE, false);
#ifdef COLLABORATION_VERSIONS
    DatafriendValue v;
    CHECK(datafriend_get(ma, fork_root, COLLABORATION_HEAD, &v) == DF_ABSENT);
    CHECK(datafriend_get(ma, version, COLLABORATION_VERSION_TEXT, &v) == DF_ABSENT);
#endif
    close_owner(&a, false);
    open_owner(&a, net);
    policy(&a, COLLABORATION_PRIVATE, false);
  }
  set(&a, COLLABORATION_SHARING);
  close_owner(&a, false);
  open_owner(&a, net);
  policy(&a, COLLABORATION_SHARING, false);
  if (live) {
    wait_for(net, &a, ma, root, "C");
    doc = collaboration_open(ma, "main");
    CHECK(doc && collaboration_update_count(doc) == 2);
    collaboration_close(doc);
#ifdef COLLABORATION_VERSIONS
    char *text = collaboration_versions_text(ma, version);
    CHECK(text && !strcmp(text, "A"));
    free(text);
#endif
    set(&a, COLLABORATION_PRIVATE);
    wait_for(net, &a, ma, root, NULL);
    set(&b, COLLABORATION_PRIVATE);
    wait_for(net, &b, mb, root_b, NULL);
  }
  close_owner(&a, true);
  close_owner(&b, true);
  datafriend_network_close(net);
  close_db(ma, dir_a, true);
  close_db(mb, dir_b, true);
  puts("ok: private, sharing, paused, full history, restart and withdrawal");
}
