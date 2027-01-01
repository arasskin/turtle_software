#include "check.h"
#include "../../littlebear_storage.h"
#ifdef __linux__
#include "../../littlebear_storage_uring.h"
#endif
#include <sys/stat.h>
#include "../../containers_array.h"
const LittlebearNamespace A = {1, 2}, B = {3, 4};
typedef struct {
  LittlebearStore s;
  char path[64];
} fixture;
void create(fixture *f, uint64_t limit, size_t pending) {
  int fd = mkstemp(f->path);
  CHECK(fd >= 0);
  close(fd);
  CHECK(littlebear_store_create(&f->s, f->path, limit, pending, 1, NULL, containers_system_allocate).code ==
        lb_error_ok);
}
void destroy(fixture *f) {
  CHECK(littlebear_store_destroy(&f->s).code == lb_error_ok);
  CHECK(unlink(f->path) == 0);
}
uint64_t hash_bytes(const char *bytes, size_t n) {
  uint64_t h = UINT64_C(14695981039346656037);
  for (size_t i = 0; i < n; i++)
    h = (h ^ (unsigned char)bytes[i]) * UINT64_C(1099511628211);
  return h;
}
uint64_t hash(const char *s) { return hash_bytes(s, strlen(s)); }
LittlebearStoreResult drive(LittlebearStoreRequest *r, size_t chunk) {
  LittlebearStoreResult outcome;
  do {
    LittlebearStoreIoOperation op = {0};
    CHECK(littlebear_store_start_io(r, &op).code == lb_error_ok);
    const size_t length = op.length < chunk ? op.length : chunk;
    const ssize_t bytes = op.writing ? pwrite(op.fd, op.buffer, length, op.offset)
                                     : pread(op.fd, op.buffer, length, op.offset);
    outcome = littlebear_store_complete_io(r, bytes < 0 ? -errno : (int)bytes);
  } while (outcome.code == lb_error_more_io);
  CHECK(r->owner == NULL && r->state == lb_phase_finished);
  return outcome;
}
void write_bytes(LittlebearStore *s, LittlebearNamespace ns, uint64_t key, const char *bytes, size_t n,
                 size_t chunk) {
  LittlebearStoreRequest r = {0};
  CHECK(littlebear_store_prepare_write(s, &r, ns, key, bytes, n, hash_bytes(bytes, n)).code == lb_error_ok);
  CHECK(drive(&r, chunk).code == lb_error_ok);
}
void put(LittlebearStore *s, LittlebearNamespace ns, uint64_t key, const char *text) {
  write_bytes(s, ns, key, text, strlen(text), SIZE_MAX);
}
void expect_bytes(LittlebearStore *s, LittlebearNamespace ns, uint64_t key, const char *expected, size_t n,
                  size_t chunk) {
  char bytes[UINT16_MAX];
  LittlebearStoreRequest r = {0};
  CHECK(littlebear_store_prepare_read(s, &r, ns, key, bytes, sizeof(bytes)).code == lb_error_ok);
  CHECK(drive(&r, chunk).code == lb_error_ok);
  CHECK(r.transferred == n && !memcmp(bytes, expected, n));
}
uint64_t offset(LittlebearStore *s, LittlebearNamespace ns, uint64_t key) {
  return littlebear_voffset(littlebear_index_get(littlebear_directory_get(&s->namespaces, ns), key));
}
void lifecycle(void) {
  fixture f = {.path = "/tmp/littlebear-storage-XXXXXX"};
  create(&f, 1024 * 1024, 64);
  LittlebearStoreRequest r = {0};
  char buffer[100] = {0};
  CHECK(littlebear_store_lookup_namespace(&f.s, A) == lb_presence_absent);
  CHECK(littlebear_store_prepare_read(&f.s, &r, A, 1, buffer, sizeof(buffer)).code ==
        lb_error_namespace_missing);
  CHECK(littlebear_store_prepare_write(&f.s, &r, A, 1, "a", 1, 1).code == lb_error_namespace_missing);
  CHECK(littlebear_store_lookup_namespace(&f.s, A) == lb_presence_absent);
  CHECK(littlebear_store_create_namespace(&f.s, A).code == lb_error_ok);
  CHECK(littlebear_store_create_namespace(&f.s, A).code == lb_error_ok);
  CHECK(littlebear_store_lookup_namespace(&f.s, A) == lb_presence_empty);
  CHECK(littlebear_store_prepare_read(&f.s, &r, A, 1, buffer, sizeof(buffer)).code ==
        lb_error_record_missing);
  size_t lengths[] = {0, 65536, SIZE_MAX};
  for (size_t i = 0; i < COUNT(lengths); i++)
    CHECK(littlebear_store_prepare_write(&f.s, &r, A, 1, buffer, lengths[i], 1).code ==
          lb_error_invalid_argument);
  const char binary[] = "a\0b\n\xff";
  write_bytes(&f.s, A, 0, binary, 5, 2);
  CHECK(offset(&f.s, A, 0) == 0);
  expect_bytes(&f.s, A, 0, binary, 5, 1);
  CHECK(littlebear_store_prepare_read(&f.s, &r, A, 0, buffer, 4).code == lb_error_buffer_too_small);
  CHECK(littlebear_store_prepare_read(&f.s, &r, A, 0, NULL, 5).code == lb_error_invalid_argument);
  CHECK(littlebear_store_create_namespace(&f.s, B).code == lb_error_ok);
  put(&f.s, B, 0, "different");
  char full[UINT16_MAX];
  memset(full, 0x9e, sizeof(full));
  write_bytes(&f.s, A, UINT64_MAX, full, sizeof(full), 997);
  expect_bytes(&f.s, A, UINT64_MAX, full, sizeof(full), 500);
  CHECK(littlebear_store_clear_namespace(&f.s, A, 1).code == lb_error_more_work);
  CHECK(littlebear_store_lookup_namespace(&f.s, A) == lb_presence_populated);
  CHECK(littlebear_store_clear_namespace(&f.s, A, 1).code == lb_error_ok);
  CHECK(littlebear_store_lookup_namespace(&f.s, A) == lb_presence_empty);
  expect_bytes(&f.s, B, 0, "different", strlen("different"), SIZE_MAX);
  CHECK(littlebear_store_remove_namespace(&f.s, A, 256).code == lb_error_ok);
  CHECK(littlebear_store_lookup_namespace(&f.s, A) == lb_presence_absent);
  CHECK(littlebear_store_remove_namespace(&f.s, A, 256).code == lb_error_namespace_missing);
  CHECK(littlebear_store_erase_record(&f.s, B, 0).code == lb_error_ok);
  CHECK(littlebear_store_lookup_namespace(&f.s, B) == lb_presence_empty);
  destroy(&f);
}
void pending_and_replacement(void) {
  fixture f = {.path = "/tmp/littlebear-storage-XXXXXX"};
  create(&f, 1024 * 1024, 2);
  CHECK(littlebear_store_create_namespace(&f.s, A).code == lb_error_ok);
  put(&f.s, A, 10, "old");
  const uint64_t old_offset = offset(&f.s, A, 10);
  const uint64_t old_value = littlebear_index_get(littlebear_directory_get(&f.s.namespaces, A), 10);
  LittlebearStoreRequest write = {0}, read = {0}, second = {0};
  char bytes[20];
  CHECK(littlebear_store_prepare_write(&f.s, &write, A, 10, "new", 3, hash("new")).code == lb_error_ok);
  CHECK(littlebear_index_get(littlebear_directory_get(&f.s.namespaces, A), 10) == old_value);
  CHECK(littlebear_store_prepare_read(&f.s, &read, A, 10, bytes, sizeof(bytes)).code == lb_error_busy);
  CHECK(littlebear_store_clear_namespace(&f.s, A, 256).code == lb_error_busy);
  CHECK(littlebear_store_remove_namespace(&f.s, A, 256).code == lb_error_busy);
  CHECK(littlebear_store_destroy(&f.s).code == lb_error_busy);
  const uint64_t before_growth = f.s.namespaces.buckets;
  for (uint64_t i = 100; i < 300; ++i)
    CHECK(littlebear_store_create_namespace(&f.s, (LittlebearNamespace){i, i * 3}).code == lb_error_ok);
  CHECK(f.s.namespaces.buckets > before_growth);
  CHECK(drive(&write, 1).code == lb_error_ok);
  expect_bytes(&f.s, A, 10, "new", strlen("new"), SIZE_MAX);
  put(&f.s, A, 11, "reuse");
  CHECK(offset(&f.s, A, 11) == old_offset);
  CHECK(littlebear_store_prepare_read(&f.s, &read, A, 10, bytes, sizeof(bytes)).code == lb_error_ok);
  char other[20];
  CHECK(littlebear_store_prepare_read(&f.s, &second, A, 11, other, sizeof(other)).code == lb_error_ok);
  CHECK(littlebear_store_prepare_read(&f.s, &write, A, 10, other, sizeof(other)).code ==
        lb_error_pending_full);
  CHECK(littlebear_store_erase_record(&f.s, A, 10).code == lb_error_busy);
  CHECK(littlebear_store_prepare_write(&f.s, &write, A, 10, "bad", 3, 0).code == lb_error_busy);
  CHECK(littlebear_store_cancel(&second).code == lb_error_cancelled);
  LittlebearStoreIoOperation op = {0};
  CHECK(littlebear_store_start_io(&read, &op).code == lb_error_ok);
  CHECK(littlebear_store_cancel(&read).code == lb_error_busy);
  CHECK(littlebear_store_erase_record(&f.s, A, 10).code == lb_error_busy);
  CHECK(littlebear_store_complete_io(&read, (int)(pread(op.fd, op.buffer, op.length, op.offset))).code ==
        lb_error_ok);
  CHECK(read.transferred == 3 && !memcmp(bytes, "new", 3));
  CHECK(littlebear_store_complete_io(&read, 3).code == lb_error_invalid_state);
  CHECK(f.s.pending_count == 0);
  destroy(&f);
}
void failures_and_reuse(void) {
  fixture f = {.path = "/tmp/littlebear-storage-XXXXXX"};
  create(&f, 64, 64);
  CHECK(littlebear_store_create_namespace(&f.s, A).code == lb_error_ok);
  put(&f.s, A, 1, "old");
  {
    LittlebearStoreRequest partial = {0};
    CHECK(littlebear_store_prepare_write(&f.s, &partial, A, 1, "new", 3, 99).code == lb_error_ok);
    LittlebearStoreIoOperation op = {0};
    CHECK(littlebear_store_start_io(&partial, &op).code == lb_error_ok);
    CHECK(pwrite(op.fd, op.buffer, 1, op.offset) == 1);
    CHECK(littlebear_store_complete_io(&partial, 1).code == lb_error_more_io);
    CHECK(littlebear_store_start_io(&partial, &op).code == lb_error_ok);
    CHECK(op.length == 2);
    CHECK(littlebear_store_complete_io(&partial, -EIO).code == lb_error_io_failure);
    expect_bytes(&f.s, A, 1, "old", strlen("old"), SIZE_MAX);
  }
  int codes[] = {-EIO, -ENOSPC, -ECANCELED, 0, 99, INT_MIN};
  for (size_t j = 0; j < COUNT(codes); j++) {
    int completion = codes[j];
    LittlebearStoreRequest r = {0};
    CHECK(littlebear_store_prepare_write(&f.s, &r, A, 1, "new", 3, 99).code == lb_error_ok);
    LittlebearStoreIoOperation op = {0};
    CHECK(littlebear_store_start_io(&r, &op).code == lb_error_ok);
    CHECK(littlebear_store_complete_io(&r, completion).code != lb_error_ok);
    expect_bytes(&f.s, A, 1, "old", strlen("old"), SIZE_MAX);
    CHECK(f.s.values.file_allocator.high_watermark == 64);
  }
  LittlebearStoreRequest r = {0};
  CHECK(littlebear_store_prepare_write(&f.s, &r, A, 1, "new", 3, 99).code == lb_error_ok);
  const uint64_t rollback_offset = littlebear_voffset(r.value);
  CHECK(littlebear_store_cancel(&r).code == lb_error_cancelled);
  CHECK(littlebear_store_prepare_write(&f.s, &r, A, 1, "new", 3, hash("new")).code == lb_error_ok);
  CHECK(littlebear_voffset(r.value) == rollback_offset);
  LittlebearStoreIoOperation op = {0};
  CHECK(littlebear_store_start_io(&r, &op).code == lb_error_ok);
  CHECK(littlebear_store_complete_io(&r, -EINTR).code == lb_error_more_io);
  CHECK(littlebear_store_start_io(&r, &op).code == lb_error_ok);
  CHECK(littlebear_store_complete_io(&r, -EAGAIN).code == lb_error_more_io);
  CHECK(drive(&r, 1).code == lb_error_ok);
  expect_bytes(&f.s, A, 1, "new", strlen("new"), SIZE_MAX);
  put(&f.s, A, 2, "full");
  CHECK(littlebear_store_prepare_write(&f.s, &r, A, 1, "newer", 5, 0).code == lb_error_capacity);
  expect_bytes(&f.s, A, 1, "new", strlen("new"), SIZE_MAX);
  CHECK(littlebear_store_erase_record(&f.s, A, 2).code == lb_error_ok);
  CHECK(littlebear_store_prepare_write(&f.s, &r, A, 3, "fail index", 10, 0).code == lb_error_ok);
  CHECK(littlebear_store_cancel(&r).code == lb_error_cancelled);
  expect_bytes(&f.s, A, 1, "new", strlen("new"), SIZE_MAX);
  put(&f.s, A, 3, "retry");
  expect_bytes(&f.s, A, 3, "retry", strlen("retry"), SIZE_MAX);
  // Real EOF must fail instead of looping forever or reporting a full value.
  CHECK(ftruncate(f.s.values.file_descriptor, 0) == 0);
  char buffer[10];
  CHECK(littlebear_store_prepare_read(&f.s, &r, A, 1, buffer, sizeof(buffer)).code == lb_error_ok);
  CHECK(drive(&r, SIZE_MAX).code == lb_error_io_failure);
  destroy(&f);
}
static bool fail_index_allocation = false;
void *allocate_index(size_t alignment, size_t bytes) {
  if (fail_index_allocation)
    return NULL;
  return alignment ? aligned_memory(alignment, bytes) : malloc(bytes);
}
void index_failure(void) {
  fixture f = {.path = "/tmp/littlebear-storage-XXXXXX"};
  int fd = mkstemp(f.path);
  CHECK(fd >= 0);
  close(fd);
  CHECK(littlebear_store_create(&f.s, f.path, 128, 64, 1, allocate_index, containers_system_allocate).code ==
        lb_error_ok);
  CHECK(littlebear_store_create_namespace(&f.s, A).code == lb_error_ok);
  LittlebearStoreRequest r = {0};
  CHECK(littlebear_store_prepare_write(&f.s, &r, A, 1, "old", 3, hash("old")).code == lb_error_ok);
  const uint64_t failed_offset = littlebear_voffset(r.value);
  fail_index_allocation = true;
  CHECK(drive(&r, SIZE_MAX).code == lb_error_no_memory);
  CHECK(littlebear_store_lookup_namespace(&f.s, A) == lb_presence_empty);
  CHECK(!f.s.index_pool.stats.live_bytes && !f.s.index_pool.stats.reserved_bytes);
  fail_index_allocation = false;
  put(&f.s, A, 1, "old");
  CHECK(offset(&f.s, A, 1) == failed_offset);
  fail_index_allocation = true;
  put(&f.s, A, 1, "new"); // replacement needs no index allocation
  expect_bytes(&f.s, A, 1, "new", strlen("new"), SIZE_MAX);
  fail_index_allocation = false;
  // Populated special-key namespaces must also be reclaimed on store teardown.
  CHECK(littlebear_store_create_namespace(&f.s, (LittlebearNamespace){UINT64_MAX, UINT64_MAX}).code ==
        lb_error_ok);
  put(&f.s, (LittlebearNamespace){UINT64_MAX, UINT64_MAX}, UINT64_MAX, "special");
  CHECK(littlebear_store_destroy(&f.s).code == lb_error_ok);
  CHECK(!f.s.index_pool.stats.live_bytes && !f.s.index_pool.stats.reserved_bytes);
  destroy(&f);
}
void deletion_failure(void) {
  fixture f = {.path = "/tmp/littlebear-storage-XXXXXX"};
  int fd = mkstemp(f.path);
  CHECK(fd >= 0);
  close(fd);
  CHECK(
      littlebear_store_create(&f.s, f.path, 1024 * 1024, 64, 1, allocate_index, containers_system_allocate).code ==
      lb_error_ok);
  CHECK(littlebear_store_create_namespace(&f.s, A).code == lb_error_ok);
  uint64_t keys[512];
  for (size_t i = 0; i < 512; ++i) {
    keys[i] = littlebear_key_hash(i);
    put(&f.s, A, keys[i], "old");
  }
  /* With a unique index root, removing a record never needs a new node.
   * Hold a snapshot to force a path copy, then deny the root allocation. */
  LittlebearIndex *index = littlebear_directory_get(&f.s.namespaces, A);
  ContainersRadix snapshot = containers_radix_snapshot(index);
  size_t bytes = containers_radix_footprint(index->root->shift, index->root->capacity);
  void **held = NULL;
  size_t count = 0, capacity = 0;
  fail_index_allocation = true;
  void *p;
  while ((p = containers_pool_allocate(&f.s.index_pool, bytes))) {
    CHECK(containers_array_reserve(&held, &capacity, count + 1, sizeof(*held)));
    held[count++] = p;
  }
  CHECK(littlebear_store_erase_record(&f.s, A, keys[0]).code == lb_error_no_memory);
  CHECK(containers_radix_validate(index) && index->root == snapshot.root);
  expect_bytes(&f.s, A, keys[0], "old", 3, SIZE_MAX);
  containers_radix_destroy(&snapshot);
  for (size_t j = 0; j < COUNT(keys); ++j)
    CHECK(littlebear_store_erase_record(&f.s, A, keys[j]).code == lb_error_ok);
  CHECK(littlebear_index_empty(index));
  while (count)
    containers_pool_deallocate(&f.s.index_pool, held[--count], bytes);
  free(held);
  fail_index_allocation = false;
  put(&f.s, A, keys[0], "new");
  expect_bytes(&f.s, A, keys[0], "new", 3, SIZE_MAX);
  destroy(&f);
}
void metadata_failure(void) {
  fixture f = {.path = "/tmp/littlebear-storage-XXXXXX"};
  create(&f, 1024 * 1024, 64);
  CHECK(littlebear_store_create_namespace(&f.s, A).code == lb_error_ok);
  put(&f.s, A, 1, "old");
  ContainersArena *metadata = &f.s.values.file_allocator.slab_allocator;
  const ContainersArena saved = *metadata;
  metadata->high_watermark_index = metadata->size = INT_MAX;
  metadata->free_slab_head.next_index = -1;
  CHECK(littlebear_store_erase_record(&f.s, A, 1).code == lb_error_no_memory);
  LittlebearStoreRequest r = {0};
  CHECK(littlebear_store_prepare_write(&f.s, &r, A, 1, "new", 3, 0).code == lb_error_no_memory);
  CHECK(littlebear_store_clear_namespace(&f.s, A, 256).code == lb_error_no_memory);
  expect_bytes(&f.s, A, 1, "old", strlen("old"), SIZE_MAX);
  *metadata = saved;
  // Tickets acquired before submission make failed-I/O cleanup allocation-free.
  CHECK(littlebear_store_prepare_write(&f.s, &r, A, 1, "new", 3, 0).code == lb_error_ok);
  const int saved_size = metadata->size;
  const int saved_high = metadata->high_watermark_index;
  metadata->high_watermark_index = metadata->size = INT_MAX;
  LittlebearStoreIoOperation op = {0};
  CHECK(littlebear_store_start_io(&r, &op).code == lb_error_ok);
  CHECK(littlebear_store_complete_io(&r, -ENOSPC).code == lb_error_io_failure);
  metadata->size = saved_size;
  metadata->high_watermark_index = saved_high;
  expect_bytes(&f.s, A, 1, "old", strlen("old"), SIZE_MAX);
  // Successful retirement must also work when no new metadata can be allocated.
  CHECK(littlebear_store_prepare_write(&f.s, &r, A, 1, "new", 3, hash("new")).code == lb_error_ok);
  const int success_size = metadata->size, success_high = metadata->high_watermark_index;
  metadata->high_watermark_index = metadata->size = INT_MAX;
  CHECK(drive(&r, SIZE_MAX).code == lb_error_ok);
  metadata->size = success_size;
  metadata->high_watermark_index = success_high;
  expect_bytes(&f.s, A, 1, "new", strlen("new"), SIZE_MAX);
  put(&f.s, A, 1, "retry");
  destroy(&f);
}
static size_t namespace_allocations = 0, fail_namespace_at = 0;
void *allocate_namespace(size_t alignment, size_t bytes) {
  if (++namespace_allocations == fail_namespace_at)
    return NULL;
  return aligned_memory(alignment, bytes);
}
void namespace_failures_and_relocation(void) {
  fixture f = {.path = "/tmp/littlebear-storage-XXXXXX"};
  create(&f, 1024 * 1024, 64);
  CHECK(littlebear_store_destroy(&f.s).code == lb_error_ok);
  for (size_t failure = 1; failure <= 2; failure++) {
    namespace_allocations = 0;
    fail_namespace_at = failure;
    CHECK(littlebear_store_create(&f.s, f.path, 1024, 64, 16, NULL, allocate_namespace).code ==
          lb_error_no_memory);
    CHECK(!f.s.opened && !f.s.namespaces.initialized);
    CHECK(littlebear_store_destroy(&f.s).code == lb_error_ok);
  }
  fail_namespace_at = 0;
  CHECK(littlebear_store_create(&f.s, f.path, 1024, 64, 0, NULL, allocate_namespace).code == lb_error_ok);
  CHECK(littlebear_store_create_namespace(&f.s, B).code == lb_error_ok);
  put(&f.s, B, 20, "remove");
  CHECK(littlebear_store_create_namespace(&f.s, A).code == lb_error_ok);
  put(&f.s, A, 10, "old");
  LittlebearStoreRequest write = {0};
  CHECK(littlebear_store_prepare_write(&f.s, &write, A, 10, "new", 3, hash("new")).code == lb_error_ok);
  // Erasing the first dense entry moves the last header, whose I/O is pending.
  CHECK(littlebear_store_remove_namespace(&f.s, B, 256).code == lb_error_ok);
  CHECK(littlebear_namespace_equal(f.s.namespaces.entries[0].key, A));
  size_t failed_growths = 0;
  for (uint64_t i = 100; i < 300; ++i) {
    const uint64_t count = f.s.namespaces.count;
    fail_namespace_at = namespace_allocations + 1;
    LittlebearStoreResult outcome = littlebear_store_create_namespace(&f.s, (LittlebearNamespace){i, i * 3});
    if (outcome.code != lb_error_ok) {
      CHECK(outcome.code == lb_error_no_memory);
      ++failed_growths;
      CHECK(f.s.namespaces.count == count);
      CHECK(littlebear_store_lookup_namespace(&f.s, (LittlebearNamespace){i, i * 3}) == lb_presence_absent);
      CHECK(containers_radix_hash(littlebear_directory_get(&f.s.namespaces, A)) == hash("old"));
      fail_namespace_at = 0;
      CHECK(littlebear_store_create_namespace(&f.s, (LittlebearNamespace){i, i * 3}).code == lb_error_ok);
    }
  }
  CHECK(failed_growths > 5);
  fail_namespace_at = 0;
  CHECK(drive(&write, SIZE_MAX).code == lb_error_ok);
  expect_bytes(&f.s, A, 10, "new", strlen("new"), SIZE_MAX);
  destroy(&f);
}
void reset_and_lock(void) {
  fixture f = {.path = "/tmp/littlebear-storage-XXXXXX"};
  create(&f, 1024 * 1024, 64);
  CHECK(littlebear_store_create_namespace(&f.s, A).code == lb_error_ok);
  put(&f.s, A, 1, "cached");
  LittlebearStore other = {0};
  CHECK(littlebear_store_create(&other, f.path, 1024, 64, 0, NULL, containers_system_allocate).code ==
        lb_error_io_failure);
  expect_bytes(&f.s, A, 1, "cached", strlen("cached"), SIZE_MAX);
  CHECK(littlebear_store_destroy(&other).code == lb_error_ok);
  CHECK(littlebear_store_create(&other, f.path, 0, 64, 0, NULL, containers_system_allocate).code ==
        lb_error_invalid_argument);
  CHECK(littlebear_store_create(&other, f.path, LB_OFFSET_MASK + 2, 64, 0, NULL, containers_system_allocate).code ==
        lb_error_invalid_argument);
  CHECK(littlebear_store_destroy(&f.s).code == lb_error_ok);
  CHECK(littlebear_store_create(&f.s, f.path, 1024, 64, 0, NULL, containers_system_allocate).code == lb_error_ok);
  struct stat info = {0};
  CHECK(fstat(f.s.values.file_descriptor, &info) == 0 && info.st_size == 0);
  CHECK(littlebear_store_lookup_namespace(&f.s, A) == lb_presence_absent);
  CHECK(f.s.values.file_allocator.high_watermark == 0);
  destroy(&f);
}
void concurrent_records(void) {
  fixture f = {.path = "/tmp/littlebear-storage-XXXXXX"};
  create(&f, 1024 * 1024, 64);
  CHECK(littlebear_store_create_namespace(&f.s, A).code == lb_error_ok);
  LittlebearStoreRequest writes[8] = {0};
  for (size_t i = 0; i < 8; ++i)
    CHECK(littlebear_store_prepare_write(&f.s, &writes[i], A, i, "batch", 5, hash("batch")).code ==
          lb_error_ok);
  CHECK(littlebear_store_clear_namespace(&f.s, A, 256).code == lb_error_busy);
  CHECK(littlebear_store_lookup_namespace(&f.s, A) == lb_presence_empty);
  // Remove middle, head and tail requests, keeping all other conflicts live.
  bool finished[8] = {0};
  size_t completed = 0;
  size_t order[] = {3, 7, 0, 5, 2, 6, 1, 4};
  for (size_t j = 0; j < 8; j++) {
    size_t i = order[j];
    CHECK(drive(&writes[i], SIZE_MAX).code == lb_error_ok);
    finished[i] = true;
    CHECK(f.s.pending_count == 8 - ++completed);
    for (size_t j = 0; j < 8; ++j)
      if (!finished[j]) {
        LittlebearStoreRequest conflict = {0};
        CHECK(littlebear_store_prepare_write(&f.s, &conflict, A, j, "bad", 3, 0).code == lb_error_busy);
      }
  }
  CHECK(!f.s.pending);
  for (size_t i = 0; i < 8; ++i)
    expect_bytes(&f.s, A, i, "batch", strlen("batch"), SIZE_MAX);
  LittlebearStoreRequest reads[2] = {0};
  char buffers[2][5];
  for (size_t i = 0; i < 2; ++i)
    CHECK(littlebear_store_prepare_read(&f.s, &reads[i], A, 1, buffers[i], 5).code == lb_error_ok);
  CHECK(littlebear_store_erase_record(&f.s, A, 2).code == lb_error_ok);
  CHECK(drive(&reads[1], SIZE_MAX).code == lb_error_ok);
  CHECK(littlebear_store_erase_record(&f.s, A, 1).code == lb_error_busy);
  CHECK(drive(&reads[0], SIZE_MAX).code == lb_error_ok);
  CHECK(littlebear_store_erase_record(&f.s, A, 1).code == lb_error_ok);
  destroy(&f);
}
void randomized(void) {
  fixture f = {.path = "/tmp/littlebear-storage-XXXXXX"};
  create(&f, 4 * 1024 * 1024, 64);
  generator gen = seeded(0xCA4E);
  size_t sizes[128] = {0};
  char expected[128][127];
  CHECK(littlebear_store_create_namespace(&f.s, A).code == lb_error_ok);
  for (size_t step = 0; step < 5000; step++) {
    uint64_t key = draw(&gen) % 128;
    if (draw(&gen) % 3 == 0) {
      CHECK(littlebear_store_erase_record(&f.s, A, key).code ==
            (sizes[key] ? lb_error_ok : lb_error_record_missing));
      sizes[key] = 0;
    } else {
      sizes[key] = 1 + draw(&gen) % 127;
      memset(expected[key], (int)(draw(&gen) & 255), sizes[key]);
      write_bytes(&f.s, A, key, expected[key], sizes[key], SIZE_MAX);
    }
    uint64_t fingerprint = 0, range = 0;
    size_t count = 0;
    for (size_t k = 0; k < 128; k++)
      if (sizes[k]) {
        ++count;
        uint64_t h = hash_bytes(expected[k], sizes[k]);
        fingerprint ^= h;
        if (k >= 32 && k < 96)
          range ^= h;
        if (step % 97 == 0)
          expect_bytes(&f.s, A, k, expected[k], sizes[k], SIZE_MAX);
      }
    LittlebearIndex *index = littlebear_directory_get(&f.s.namespaces, A);
    CHECK(containers_radix_count(index) == count && containers_radix_validate(index));
    CHECK(containers_radix_hash(index) == fingerprint);
    CHECK(littlebear_index_summary(index, (ContainersRange){32, 96, true}).hash == range);
  }
  while (littlebear_store_remove_namespace(&f.s, A, 7).code == lb_error_more_work) {
  }
  CHECK(littlebear_store_lookup_namespace(&f.s, A) == lb_presence_absent);
  destroy(&f);
}
void uring(void) {
#ifdef __linux__
  struct io_uring ring = {0};
  const int initialized = io_uring_queue_init(2, &ring, 0);
  if (initialized < 0) {
    CHECK(getenv("LITTLEBEAR_REQUIRE_URING") == NULL);
    CHECK(initialized == -EPERM || initialized == -ENOSYS || initialized == -EACCES);
    printf("SKIP: kernel io_uring unavailable (%d); completion-state tests still run\n",
           initialized);
    return;
  }
  fixture f = {.path = "/tmp/littlebear-storage-XXXXXX"};
  create(&f, 1024 * 1024, 64);
  CHECK(littlebear_store_create_namespace(&f.s, A).code == lb_error_ok);
  CHECK(littlebear_store_create_namespace(&f.s, B).code == lb_error_ok);
  LittlebearStoreRequest write = {0}, second = {0}, read = {0};
  CHECK(littlebear_store_prepare_write(&f.s, &write, A, 1, "uring", 5, 1).code == lb_error_ok);
  CHECK(littlebear_store_prepare_write(&f.s, &second, A, 2, "other", 5, 2).code == lb_error_ok);
  // Fill the SQ before enqueueing: request stays ready and owns its buffer.
  for (size_t i = 0; i < 2; ++i) {
    struct io_uring_sqe *sqe = io_uring_get_sqe(&ring);
    CHECK(sqe != NULL);
    io_uring_prep_nop(sqe);
  }
  CHECK(!littlebear_uring_enqueue(&ring, &write, NULL));
  CHECK(write.state == lb_phase_ready);
  CHECK(io_uring_submit(&ring) == 2);
  for (size_t i = 0; i < 2; ++i) {
    struct io_uring_cqe *cqe;
    CHECK(io_uring_wait_cqe(&ring, &cqe) == 0);
    CHECK(cqe->res == 0);
    io_uring_cqe_seen(&ring, cqe);
  }
  CHECK(littlebear_uring_enqueue(&ring, &write, NULL));
  CHECK(littlebear_uring_enqueue(&ring, &second, NULL));
  CHECK(!littlebear_uring_enqueue(&ring, &write, NULL));
  CHECK(io_uring_submit(&ring) == 2);
  for (size_t i = 0; i < 2; ++i) {
    struct io_uring_cqe *cqe;
    CHECK(io_uring_wait_cqe(&ring, &cqe) == 0);
    CHECK(littlebear_uring_complete(cqe).code == lb_error_ok);
    io_uring_cqe_seen(&ring, cqe);
  }
  char buffer[5];
  CHECK(littlebear_store_prepare_read(&f.s, &read, A, 1, buffer, sizeof(buffer)).code == lb_error_ok);
  CHECK(littlebear_uring_enqueue(&ring, &read, NULL));
  CHECK(io_uring_submit(&ring) == 1);
  struct io_uring_cqe *cqe;
  CHECK(io_uring_wait_cqe(&ring, &cqe) == 0);
  CHECK(littlebear_uring_complete(cqe).code == lb_error_ok);
  io_uring_cqe_seen(&ring, cqe);
  CHECK(!memcmp(buffer, "uring", 5));
  expect_bytes(&f.s, A, 2, "other", strlen("other"), SIZE_MAX);
  io_uring_queue_exit(&ring);
  destroy(&f);
  puts("PASS: real io_uring batched writes, read, and SQ exhaustion");
#endif
}
int main(void) {
  lifecycle();
  pending_and_replacement();
  failures_and_reuse();
  metadata_failure();
  index_failure();
  deletion_failure();
  namespace_failures_and_relocation();
  reset_and_lock();
  concurrent_records();
  randomized();
  uring();
  printf("Storage metadata: store=%zu bytes, request=%zu bytes (64 requests=%zu bytes, "
         "excluding buffers)\n",
         sizeof(LittlebearStore), sizeof(LittlebearStoreRequest), 64 * sizeof(LittlebearStoreRequest));
  puts("PASS: namespace/record lifecycle, short I/O, rollback, cancellation, pinning, reset, "
       "and 5,000 model operations");
}
