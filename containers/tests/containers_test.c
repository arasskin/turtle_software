#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int allocation_limit = -1;
static int fail(void) {
  if (allocation_limit < 0)
    return 0;
  return allocation_limit-- == 0;
}
static void *test_malloc(size_t n) { return fail() ? NULL : malloc(n); }
static void *test_calloc(size_t n, size_t size) { return fail() ? NULL : calloc(n, size); }
static void *test_realloc(void *p, size_t n) { return fail() ? NULL : realloc(p, n); }
#define CONTAINERS_MALLOC test_malloc
#define CONTAINERS_CALLOC test_calloc
#define CONTAINERS_REALLOC test_realloc
#include "../../containers_arena.h"
#include "../../containers_array.h"
#include "../../containers_buffer.h"
#include "../../containers_bytes.h"
#include "../../containers_id_pool.h"
#include "../../containers_map.h"
#include "../../containers_pool.h"
#include "../../containers_tree.h"
#include "../../containers_radix.h"
#undef CONTAINERS_MALLOC
#undef CONTAINERS_CALLOC
#undef CONTAINERS_REALLOC
static void id_pools(void) {
  ContainersIdPool p = containers_id_pool_create(0, 10);
  assert(!containers_id_pool_allocate(&p) && !containers_id_pool_release(&p, 0));
  p = containers_id_pool_create(10, 10);
  assert(!containers_id_pool_allocate(&p));
  p = containers_id_pool_create(1, (uint64_t)UINT32_MAX + 2);
  assert(!containers_id_pool_allocate(&p));
  p = containers_id_pool_create(UINT32_MAX, (uint64_t)UINT32_MAX + 1);
  assert(containers_id_pool_allocate(&p) == UINT32_MAX && !containers_id_pool_allocate(&p));
  assert(containers_id_pool_release(&p, UINT32_MAX));
  assert(containers_id_pool_allocate(&p) == UINT32_MAX && !p.available);
  containers_id_pool_destroy(&p);

  p = containers_id_pool_create(100, 132);
  assert(!containers_id_pool_release(&p, 99) && !containers_id_pool_release(&p, 100));
  for (unsigned i = 100; i < 132; ++i)
    assert(containers_id_pool_allocate(&p) == i);
  assert(!containers_id_pool_allocate(&p) && !p.available);
  assert(containers_id_pool_release(&p, 131) && !p.available);
  for (unsigned i = 100; i < 108; ++i)
    assert(containers_id_pool_release(&p, i));
  allocation_limit = 0;
  assert(!containers_id_pool_release(&p, 108));
  assert(containers_id_pool_release(&p, 108));
  for (unsigned i = 109; i > 100; --i)
    assert(containers_id_pool_allocate(&p) == i - 1);
  assert(containers_id_pool_allocate(&p) == 131 && !containers_id_pool_allocate(&p));
  assert(containers_id_pool_release(&p, 121));
  uint32_t *storage = p.available;
  containers_id_pool_reset(&p);
  assert(p.available == storage && !containers_id_pool_release(&p, 121));
  for (unsigned i = 100; i < 132; ++i)
    assert(containers_id_pool_allocate(&p) == i);
  assert(!containers_id_pool_allocate(&p));
  containers_id_pool_destroy(&p);
  assert(!p.available && !containers_id_pool_allocate(&p));
}

static void arrays(void) {
  uint64_t *items = NULL;
  size_t capacity = 0;
  for (size_t i = 0; i < 4097; ++i) {
    assert(containers_array_reserve(&items, &capacity, i + 1, sizeof(*items)));
    items[i] = i * 17;
  }
  for (size_t i = 0; i < 4097; ++i)
    assert(items[i] == i * 17);
  uint64_t *before = items;
  size_t old_capacity = capacity;
  allocation_limit = 0;
  assert(!containers_array_reserve(&items, &capacity, capacity + 1, sizeof(*items)));
  assert(items == before && capacity == old_capacity && items[4096] == 4096 * 17);
  assert(!containers_array_reserve(&items, &capacity, SIZE_MAX, sizeof(*items)));
  assert(!containers_array_reserve_limit(&items, &capacity, 5, sizeof(*items), 4));
  assert(!containers_array_reserve(&items, &capacity, 1, 0));
  free(items);
}
static void buffers(void) {
  ContainersBuffer b = {0};
  const char text[] = "bytes";
  assert(containers_buffer_append_limit(&b, text, 5, 5));
  assert(b.size == 5 && b.capacity == 5);
  assert(!containers_buffer_append_limit(&b, text, 1, 5));
  assert(b.failed && b.size == 5 && !memcmp(b.data, text, 5));
  assert(!containers_buffer_append(&b, text, 1));
  containers_buffer_clear(&b);
  allocation_limit = 0;
  assert(!containers_buffer_reserve(&b, 100));
  assert(b.failed && b.capacity == 5 && b.size == 0);
  containers_buffer_clear(&b);
  assert(containers_buffer_append(&b, text, 5));
  assert(!containers_buffer_append(&b, text, SIZE_MAX));
  assert(b.size == 5);
  containers_buffer_free(&b);
  assert(!b.data && !b.capacity && !b.size && !b.failed);
}
static void maps(void) {
  ContainersMap m = {0};
  for (uint64_t i = 0; i < 8; ++i)
    assert(containers_map_put(&m, i, (uintptr_t)i));
  for (int failure = 0; failure < 2; ++failure) {
    allocation_limit = failure;
    assert(!containers_map_put(&m, UINT64_MAX, 99));
    allocation_limit = -1;
    assert(m.size == 8 && !containers_map_get(&m, UINT64_MAX));
    for (uint64_t i = 0; i < 8; ++i)
      assert(containers_map_get(&m, i)->value == i);
  }
  assert(containers_map_put(&m, UINT64_MAX, 99));
  assert(containers_map_erase(&m, 0));
  assert(containers_map_get(&m, UINT64_MAX)->value == 99);
  assert(!containers_map_reserve(&m, SIZE_MAX));
  containers_map_free(&m);
}
static void bytes(void) {
  ContainersBytes b = {0};
  assert(containers_bytes_set(&b, "abc", 3));
  assert(containers_bytes_append(&b, "def", 3) && !strcmp(containers_bytes_string(&b), "abcdef"));
  char large[1024] = {0};
  allocation_limit = 0;
  assert(!containers_bytes_set(&b, large, sizeof(large)));
  allocation_limit = -1;
  assert(b.size == 6 && !strcmp(containers_bytes_string(&b), "abcdef"));
  assert(!containers_bytes_append(&b, "", SIZE_MAX));
  assert(b.size == 6 && !containers_bytes_set(&b, "", SIZE_MAX));
  assert(containers_bytes_set(&b, "", 0) && !b.size && !*containers_bytes_string(&b));
  containers_bytes_free(&b);
}
static void *limited_allocate(size_t alignment, size_t bytes) {
  return fail() ? NULL : containers_system_allocate(alignment, bytes);
}

static void radix(void) {
  ContainersPool pool;
  containers_pool_init(&pool, limited_allocate);
  ContainersRadix t = containers_radix_create(&pool);
  ContainersRecord row, list[64];
  const ContainersRange all = {0};
  assert(!containers_radix_replace(&t, (ContainersRecord){1, 0, 1}));
  assert(!containers_radix_select(&t, 0, &row));
  for (unsigned i = 0; i < 32; ++i)
    assert(containers_radix_set(&t, (ContainersRecord){i, i, i + 1}) == 1);
  ContainersRadix saved = containers_radix_snapshot(&t);
  // The 33rd record splits the leaf. Fail each allocator request in turn.
  unsigned failures = 0;
  for (int step = 0; step < 64; ++step) {
    containers_pool_trim(&pool);
    allocation_limit = step;
    int rc = containers_radix_set(&t, (ContainersRecord){32, 0, 99});
    allocation_limit = -1;
    if (rc == 1)
      break;
    ++failures;
    assert(rc == -1 && containers_radix_validate(&t) && t.root == saved.root);
  }
  assert(failures && containers_radix_count(&t) == 33);
  assert(containers_radix_set(&t, (ContainersRecord){UINT64_MAX, 1, 42}) == 1);
  assert(containers_radix_set(&t, (ContainersRecord){1, 1, 57}) == 0);
  assert(containers_radix_erase(&t, 0) == 1 && !containers_radix_erase(&t, 0));
  assert(containers_radix_validate(&t) && containers_radix_validate(&saved));
  assert(containers_radix_count(&saved) == 32 && containers_radix_get(&saved, 1, &row) && row.hash == 2);
  assert(!containers_radix_get(&saved, UINT64_MAX, &row));
  assert(containers_radix_list(&t, all, list, 64) == 33);
  for (unsigned i = 0; i < 33; ++i) {
    assert(containers_radix_select(&t, i, &row) && row.key == list[i].key);
    assert(row.key == (i < 32 ? i + 1 : UINT64_MAX));
  }
  assert(!containers_radix_summary(&t, (ContainersRange){0, 0, true}).count);
  assert(!containers_radix_list(&t, (ContainersRange){19, 7, true}, list, 64));
  assert(containers_radix_summary(&t, (ContainersRange){UINT64_MAX, 0, false}).hash == 42);
  assert(containers_radix_list(&t, (ContainersRange){8, 25, true}, list, 5) == 5);
  assert(list[0].key == 8 && list[4].key == 12);
  containers_radix_destroy(&saved);
  saved = containers_radix_snapshot(&t);
  for (unsigned i = 0; i < 33; ++i) {
    assert(containers_radix_select(&saved, i, &row));
    assert(containers_radix_erase(&t, row.key)==1 && containers_radix_validate(&t));
  }
  assert(!t.root && containers_radix_count(&saved)==33 && containers_radix_validate(&saved));
  containers_radix_destroy(&t);
  containers_radix_destroy(&saved);
  containers_pool_destroy(&pool);
  assert(!pool.stats.live_bytes && !pool.stats.reserved_bytes);
}

int main(void) {
  id_pools();
  radix();
  bytes();
  arrays();
  buffers();
  maps();
  puts("PASS containers: ID pools, growth, overflow, allocation rollback, bounded buffers, map relocation, ordered radix");
  return 0;
}
