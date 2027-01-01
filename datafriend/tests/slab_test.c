#define _POSIX_C_SOURCE 200809L
#include "containers_pool.h"
#include "containers_tree.h"
#include "../../littlebear/tests/check.h"
static void require(bool ok, const char *why) {
  if (!ok) {
    fprintf(stderr, "%s\n", why);
    abort();
  }
}
static bool same_tree(ContainersTree *a, ContainersTree *b) {
  ContainersRecord left[2500], right[2500];
  CHECK(containers_node_count(a->root) == 2500 && containers_node_count(b->root) == 2500);
  CHECK(containers_tree_list(a, (ContainersRange){0}, left, 2500) == 2500 &&
        containers_tree_list(b, (ContainersRange){0}, right, 2500) == 2500);
  return !memcmp(left, right, sizeof(left));
}
static void *allocate(void *pool, unsigned rank, size_t n) {
  (void)rank;
  return pool ? containers_pool_allocate(pool, n) : malloc(n);
}
static void release(void *pool, unsigned rank, void *p, size_t n) {
  (void)rank;
  if (pool)
    containers_pool_deallocate(pool, p, n);
  else
    free(p);
}
uint64_t key_hash(uint64_t key) { return key * UINT64_C(11400714819323198485); }

typedef struct {
  void *p;
  size_t bytes;
  uint8_t marker;
} slab;
static void check_release(ContainersPool *pool, slab *b) {
  if (!b->p)
    return;
  for (size_t i = 0; i < b->bytes; i++)
    require(((uint8_t *)b->p)[i] == b->marker, "slab overlap/corruption");
  containers_pool_deallocate(pool, b->p, b->bytes);
  b->p = NULL;
}
int main(void) {
  ContainersPool pool = {0};
  containers_pool_init(&pool, NULL);
  size_t sizes[64], n = 0;
  for (size_t cap = 4; cap < 1500; cap += cap / 4)
    sizes[n++] = 24 + 8 * cap;
  slab live[4000] = {0};
  generator gen = seeded(735);
  for (size_t step = 0; step < 40000; ++step) {
    slab *b = &live[draw(&gen) % COUNT(live)];
    check_release(&pool, b);
    b->bytes = sizes[draw(&gen) % n];
    b->marker = (uint8_t)draw(&gen);
    b->p = containers_pool_allocate(&pool, b->bytes);
    CHECK(b->p && (uintptr_t)b->p % 8 == 0);
    memset(b->p, b->marker, b->bytes);
    if (step % 1000 == 0)
      containers_pool_trim(&pool); // must preserve every live slab
  }
  for (size_t i = 0; i < COUNT(live); i++)
    check_release(&pool, &live[i]);
  require(pool.stats.live_bytes == 0 && pool.stats.fallback_live_bytes == 0, "slab leak");
  require(pool.stats.chunk_frees > 0 && pool.stats.fallback_allocations > 0, "unexercised paths");
  containers_pool_trim(&pool);
  require(pool.stats.reserved_bytes == 0, "trim retained chunks");
  // Fill multiple chunks in one class, release/reuse without a system allocation.
  void *slabs[3000];
  for (size_t i = 0; i < 3000; ++i)
    slabs[i] = containers_pool_allocate(&pool, 56);
  containers_pool_deallocate(&pool, slabs[100], 56);
  const size_t allocs = pool.stats.chunk_allocations;
  slabs[100] = containers_pool_allocate(&pool, 56);
  require(pool.stats.chunk_allocations == allocs, "free slab not reused");
  for (size_t i = 0; i < COUNT(slabs); i++)
    containers_pool_deallocate(&pool, slabs[i], 56);
  require(pool.stats.reserved_bytes == CT_CHUNK_BYTES, "empty chunk cache is unbounded");
  containers_pool_trim(&pool);
  {
    ContainersTreeStats reference_stats = {0}, survivor_stats = {0};
    ContainersNodeAllocator allocator = {&pool, allocate, release};
    ContainersTree reference = {NULL, 0, key_hash, {NULL, allocate, release}, &reference_stats};
    ContainersTree survivor = {NULL, 0, key_hash, allocator, &survivor_stats};
    for (size_t i = 0; i < 2500; ++i) {
      ContainersRecord r = {key_hash(i), i + 1, i + 1};
      require(containers_tree_set(&survivor, r) == 1 && containers_tree_set(&reference, r) == 1, "tree insert");
    }
    {
      ContainersTree temporary = {NULL, 0, key_hash, allocator, NULL};
      for (size_t i = 0; i < 2500; ++i)
        require(containers_tree_set(&temporary, (ContainersRecord){key_hash(i), i + 7, i + 7}) == 1,
                "temporary insert");
      require(containers_tree_validate(&temporary), "tree validation");
      containers_tree_destroy(&temporary);
    }
    containers_pool_trim(&pool);
    require(containers_tree_validate(&survivor), "tree validation");
    require(same_tree(&survivor, &reference), "shared pool lifetime");
    require(containers_tree_shape(survivor.root, survivor.rank) ==
                containers_tree_shape(reference.root, reference.rank),
            "allocator changed shape");
    require(survivor_stats.copied_bytes == reference_stats.copied_bytes,
            "allocator changed copies");
    require(containers_tree_erase(&survivor, key_hash(71)) == 1 &&
                containers_tree_set(&survivor, (ContainersRecord){UINT64_MAX, 7, 7}) == 1,
            "survivor edit");
    require(containers_tree_erase(&reference, key_hash(71)) == 1 &&
                containers_tree_set(&reference, (ContainersRecord){UINT64_MAX, 7, 7}) == 1,
            "reference edit");
    require(same_tree(&survivor, &reference), "shared root edits");
    containers_tree_destroy(&survivor);
    containers_tree_destroy(&reference);
  }
  require(pool.stats.live_bytes == 0, "shared roots leaked");
  containers_pool_trim(&pool);
  require(pool.stats.reserved_bytes == 0, "shared trim failed");
  containers_pool_destroy(&pool);
  puts("PASS: slab overlap/alignment, every size class, fallback, reuse, reclamation, shared roots "
       "and edits");
}
