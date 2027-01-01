#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "cache_driver.h"
#include <stdio.h>
#define CHECK(x)                                                                                   \
  do {                                                                                             \
    if (!(x)) {                                                                                    \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                                      \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)
static uint64_t random_state = UINT64_C(71829293);
static uint64_t random_word(void) {
  random_state ^= random_state << 13;
  random_state ^= random_state >> 7;
  random_state ^= random_state << 17;
  return random_state;
}
static void model(void) {
  ContainersPool pool;
  LittlebearIndex index;
  ContainersRecord expected[2048];
  bool present[2048] = {false};
  size_t step, i;
  ContainersRange all = {0, 0, false};
  containers_pool_init(&pool, NULL);
  index = littlebear_index_create(&pool);
  for (step = 0; step < 20000; ++step) {
    size_t k = (size_t)(random_word() % 2048);
    ContainersRecord r = {k, random_word() | 1, random_word()};
    if (random_word() % 3) {
      CHECK(littlebear_index_set(&index, k, r.value, r.hash) >= 0);
      expected[k] = r;
      present[k] = true;
    } else {
      CHECK(littlebear_index_erase(&index, k) == (present[k] ? 1 : 0));
      present[k] = false;
    }
    if (step % 71 == 0) {
      ContainersSummary summary = littlebear_index_summary(&index, all);
      uint64_t count = 0, hash = 0;
      CHECK(containers_radix_validate(&index));
      for (i = 0; i < 2048; ++i) {
        ContainersRecord found;
        bool exists = littlebear_index_find(&index, i, &found);
        CHECK(exists == present[i]);
        if (exists) {
          CHECK(found.key == expected[i].key && found.value == expected[i].value &&
                found.hash == expected[i].hash);
          CHECK(littlebear_index_select(&index, count, &found) && found.key == i);
          ++count;
          hash ^= expected[i].hash;
        }
      }
      CHECK(summary.count == count && summary.hash == hash);
    }
  }
  {
    LittlebearReconWorkspace work;
    uint8_t bytes[4096];
    LittlebearReconOutput out = {bytes, sizeof(bytes), 0, 0};
    CHECK(littlebear_recon_begin(littlebear_index_source(&index), &work, &out) == lb_recon_status_complete);
    CHECK(out.size >= 4 && !memcmp(bytes, "LBR\3", 4));
  }
  littlebear_index_destroy(&index);
  containers_pool_destroy(&pool);
  CHECK(!pool.stats.live_bytes && !pool.stats.reserved_bytes);
}
static LittlebearBuffer batch(uint64_t id, const char *value) {
  LittlebearBuffer fact = {0}, hashed = {0}, out = {0};
  littlebear_u64(&hashed, id);
  littlebear_append(&hashed, value, strlen(value));
  littlebear_u64(&fact, XXH64(hashed.data, hashed.size, 0));
  littlebear_append(&fact, value, strlen(value));
  littlebear_u32(&out, 1);
  littlebear_u64(&out, id);
  littlebear_u8(&out, 1);
  littlebear_blob(&out, littlebear_buffer_bytes(&fact));
  littlebear_buffer_free(&fact);
  littlebear_buffer_free(&hashed);
  return out;
}
static void sync_lifetime(void) {
  char path[] = "/tmp/littlebear-c99-XXXXXX";
  int fd = mkstemp(path);
  lb_test_cache service = {0};
  LittlebearNamespace ns = {1, 2};
  LittlebearTask task;
  LittlebearBuffer payload = batch(17, "first"), reply = {0}, fetch = {0};
  uint64_t first_revision;
  CHECK(fd >= 0);
  close(fd);
  CHECK(lb_test_cache_create(&service, path, 77, 1 << 20).code == lb_error_ok);
  CHECK(lb_test_handle(&service, 0, ns, false, 0, 0, littlebear_bytes_make("LBR\3\1\0\0", 7), &reply));
  CHECK(reply.data[0] == 3);
  littlebear_buffer_free(&reply);
  CHECK(lb_test_task_prepare(&task, 3, ns, true, 77, 0, littlebear_buffer_bytes(&payload)));
  littlebear_buffer_free(&payload);
  lb_test_task_step(&task, &service);
  CHECK(task.pending.first.owner && task.pending.first.state == lb_phase_ready && lb_test_cache_writing(&service, ns));
  lb_test_task_dispose(&task, &service);
  CHECK(!lb_test_cache_writing(&service, ns));
  CHECK(lb_test_cache_fingerprint(&service, ns) == 0);
  payload = batch(17, "second");
  CHECK(lb_test_handle(&service, 3, ns, true, 77, lb_test_cache_revision(&service, ns),
                  littlebear_buffer_bytes(&payload), &reply));
  CHECK(reply.data[0] == 0);
  littlebear_buffer_free(&reply);
  littlebear_buffer_free(&payload);
  first_revision = lb_test_cache_revision(&service, ns);
  littlebear_u32(&fetch, 1);
  littlebear_u64(&fetch, 17);
  CHECK(lb_test_task_prepare(&task, 2, ns, false, 77, first_revision, littlebear_buffer_bytes(&fetch)));
  lb_test_task_step(&task, &service);
  CHECK(task.pending.first.owner);
  {
    LittlebearStoreIoOperation op = {0};
    ssize_t n;
    CHECK(littlebear_store_start_io(&task.pending.first, &op).code == lb_error_ok);
    n = pread(op.fd, op.buffer, op.length, (off_t)op.offset);
    CHECK(n > 0);
    payload = batch(18, "other record");
    CHECK(lb_test_handle(&service, 3, ns, true, 77, first_revision, littlebear_buffer_bytes(&payload), &reply));
    CHECK(reply.data[0] == 0);
    littlebear_buffer_free(&reply);
    littlebear_buffer_free(&payload);
    CHECK(littlebear_store_complete_io(&task.pending.first, (int)n).code == lb_error_ok);
    lb_test_task_step(&task, &service);
    CHECK(task.phase == lb_task_done && task.reply.data[0] == 1 && task.reply.size > 17);
  }
  lb_test_task_dispose(&task, &service);
  littlebear_buffer_free(&fetch);
  /* Entire batches validate before any mutation, including truncated facts. */
  first_revision = lb_test_cache_revision(&service, ns);
  payload = batch(17, "invalid");
  --payload.size;
  CHECK(lb_test_handle(&service, 3, ns, true, 77, first_revision, littlebear_buffer_bytes(&payload), &reply));
  CHECK(reply.data[0] == 2 && lb_test_cache_revision(&service, ns) == first_revision);
  littlebear_buffer_free(&payload);
  littlebear_buffer_free(&reply);
  lb_test_cache_destroy(&service);
  unlink(path);
}
int main(void) {
  model();
  sync_lifetime();
  puts("PASS: C99 tree model, reconciliation, request ownership, cancellation, stale read restart "
       "and batch validation");
  return 0;
}
