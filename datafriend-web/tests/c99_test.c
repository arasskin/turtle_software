#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_web_core.h"
#include "datafriend_web_network.h"
#include "datafriend_web_common.h"
#include <unistd.h>
#include <assert.h>
static void require(bool ok, const char *message) {
  if (!ok) {
    fprintf(stderr, "%s\n", message);
    abort();
  }
}
static void clean(const char *path) {
  char file[256];
  const char *names[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (unsigned i = 0; i < 3; ++i) {
    snprintf(file, sizeof(file), "%s/%s", path, names[i]);
    unlink(file);
  }
  rmdir(path);
}
static void map_churn(void) {
  ContainersMap map = {0};
  uintptr_t model[1024] = {0};
  uint64_t random = 1;
  size_t count = 0;
  for (unsigned turn = 0; turn < 200000; ++turn) {
    random = containers_mix(random);
    unsigned id = (unsigned)(random % 1024);
    uint64_t key = id == 0 ? UINT64_MAX : id - 1;
    if (random & 4096) {
      if (!model[id])
        ++count;
      model[id] = (uintptr_t)turn + 1;
      require(containers_map_put(&map, key, model[id]), "map insertion");
    } else {
      bool present = model[id] != 0;
      require(containers_map_erase(&map, key) == present, "map erase");
      if (present)
        --count;
      model[id] = 0;
    }
    require(map.size == count, "dense map count");
    ContainersPair *p = containers_map_get(&map, key);
    require(model[id] ? (p && p->value == model[id]) : !p, "map lookup after collision/backshift");
    if (!(turn % 1000))
      for (unsigned i = 0; i < 1024; ++i) {
        p = containers_map_get(&map, i == 0 ? UINT64_MAX : i - 1);
        require(model[i] ? (p && p->value == model[i]) : !p, "map moved entry");
      }
  }
  containers_map_free(&map);
}
static DatafriendWebWriter query(void) {
  DatafriendWebWriter w = {0};
  datafriend_web_u8(&w, 1);
  datafriend_web_u8(&w, 1);
  datafriend_web_u8(&w, 0);
  datafriend_web_u32(&w, 2);
  datafriend_web_u8(&w, 1);
  datafriend_web_u8(&w, 0);
  datafriend_web_blob(&w, datafriend_web_text("title"));
  datafriend_web_u8(&w, 0);
  datafriend_web_blob(&w, datafriend_web_text("x"));
  datafriend_web_u8(&w, 1);
  datafriend_web_u8(&w, 0);
  datafriend_web_blob(&w, datafriend_web_text("color"));
  datafriend_web_u8(&w, 1);
  datafriend_web_u8(&w, 1);
  datafriend_web_u32(&w, 2);
  datafriend_web_u32(&w, 0);
  datafriend_web_u32(&w, 1);
  return w;
}
static DatafriendWebWriter edit(void) {
  DatafriendWebWriter w = {0};
  datafriend_web_u8(&w, 1);
  datafriend_web_u8(&w, 10);
  datafriend_web_u32(&w, 0);
  datafriend_web_u32(&w, 2);
  datafriend_web_u64(&w, 7);
  datafriend_web_blob(&w, datafriend_web_text("title"));
  datafriend_web_blob(&w, datafriend_web_text("x"));
  datafriend_web_u64(&w, 7);
  datafriend_web_blob(&w, datafriend_web_text("color"));
  datafriend_web_blob(&w, datafriend_web_text("blue"));
  return w;
}
static void allocation_recovery(void) {
  DatafriendWebWriter q = query(), change = edit();
  unsigned failures = 0, successes = 0;
  for (int64_t fail = 0; fail < 128; ++fail) {
    char path[] = "/tmp/datafriend-c99-XXXXXX";
    require(mkdtemp(path) != NULL, "temporary directory");
    DatafriendWebBuffer out = {0};
    void *db = datafriend_web_open_sized((const uint8_t *)path, strlen(path), (const uint8_t *)"default", 7, 0,
                             1 << 24, &out);
    require(db != NULL, "open C store");
    require(!datafriend_web_call(db, q.data, q.size, &out), "subscribe C query");
    uint64_t id = datafriend_web_integer(datafriend_web_span(out.data, out.size));
    datafriend_web_free(out.data);
    void *result = datafriend_web_result(db, id, &out);
    require(result != NULL, "retain C view");
    datafriend_web_test_allocation_failure(fail);
    int rc = datafriend_web_call(db, change.data, change.size, &out);
    datafriend_web_test_allocation_failure(-1);
    datafriend_web_free(out.data);
    require(datafriend_web_view_valid(result), "failed allocation poisoned recoverable view");
    if (rc) {
      ++failures;
      require(datafriend_web_revision(db) == 0 && datafriend_web_view_size(result) == 0,
              "failed allocation published partial edit");
      require(!datafriend_web_call(db, change.data, change.size, &out),
              "writer unusable after allocation recovery");
      datafriend_web_free(out.data);
    } else
      ++successes;
    require(datafriend_web_revision(db) == 1 && datafriend_web_view_size(result) == 2, "successful edit lost facts");
    DatafriendWebBuffer value = {0};
    require(!datafriend_web_result_value(result, 7, 2, &value) && value.size == 1 && value.data[0] == 'x',
            "direct C borrowed read");
    datafriend_web_close(db);
    require(datafriend_web_view_size(result) == 2, "C result lost at store close");
    datafriend_web_result_release(result);
    clean(path);
  }
  require(failures > 20 && successes > 0, "allocation failure coverage");
  char path[] = "/tmp/datafriend-c99-XXXXXX";
  require(mkdtemp(path) != NULL, "temporary directory");
  DatafriendWebBuffer out = {0};
  void *db = datafriend_web_open((const uint8_t *)path, strlen(path), 0, &out);
  require(db != NULL, "open");
  for (int64_t fail = 0; fail < 80; ++fail) {
    datafriend_web_test_allocation_failure(fail);
    int rc = datafriend_web_call(db, q.data, q.size, &out);
    datafriend_web_test_allocation_failure(-1);
    if (!rc) {
      uint64_t id = datafriend_web_integer(datafriend_web_span(out.data, out.size));
      DatafriendWebWriter remove = {0};
      datafriend_web_u8(&remove, 1);
      datafriend_web_u8(&remove, 4);
      datafriend_web_u64(&remove, id);
      datafriend_web_free(out.data);
      require(!datafriend_web_call(db, remove.data, remove.size, &out),
              "unsubscribe after failed registration");
      datafriend_web_writer_free(&remove);
    }
    datafriend_web_free(out.data);
  }
  /* A malformed variable must be rejected before indexing the 64 binding slots. */
  q.data[8] = 255;
  require(datafriend_web_call(db, q.data, q.size, &out) != 0, "out of range wire variable accepted");
  datafriend_web_free(out.data);
  datafriend_web_close(db);
  clean(path);
  datafriend_web_writer_free(&q);
  datafriend_web_writer_free(&change);
}
int main(void) {
  map_churn();
  allocation_recovery();
  puts("PASS C99: dense-map churn, allocation rollback, retained views, malformed query rejection");
  return 0;
}
