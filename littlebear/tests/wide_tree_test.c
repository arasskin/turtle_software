#include "check.h"
#include "index.h"
#include "../../containers/tree.h"

/* Reference allocator for the legacy treap tests below. */
typedef struct treap_arenas {
  ct_pool by_rank[CT_TREE_RANK_COUNT];
} treap_arenas;
static inline void treap_arenas_init(treap_arenas *arenas, ct_allocate_fn allocate) {
  for (unsigned i = 0; i < CT_TREE_RANK_COUNT; ++i)
    ct_pool_init(&arenas->by_rank[i], allocate);
}
static inline void treap_arenas_destroy(treap_arenas *arenas) {
  for (unsigned i = 0; i < CT_TREE_RANK_COUNT; ++i)
    ct_pool_destroy(&arenas->by_rank[i]);
}
typedef struct treap_header {
  ct_node *root;
  treap_arenas *arenas;
  unsigned rank;
} treap_header;
static inline void *treap_allocate(void *p, unsigned rank, size_t n) {
  return ct_pool_allocate(&((treap_arenas *)p)->by_rank[rank], n);
}
static inline void treap_release(void *p, unsigned rank, void *memory, size_t n) {
  ct_pool_deallocate(&((treap_arenas *)p)->by_rank[rank], memory, n);
}
static inline ct_tree treap_view(const treap_header *h) {
  ct_tree t = CT_ZERO;
  t.root = h->root;
  t.rank = h->rank;
  t.key_hash = lb_key_hash;
  t.allocator.context = h->arenas;
  t.allocator.allocate = treap_allocate;
  t.allocator.deallocate = treap_release;
  return t;
}
static inline treap_header treap_create(treap_arenas *arenas) {
  treap_header h = CT_ZERO;
  h.arenas = arenas;
  return h;
}


static bool equal(ct_record a, ct_record b) {
  return a.key == b.key && a.value == b.value && a.hash == b.hash;
}

typedef struct controlled_allocator {
  treap_arenas *arenas;
  size_t *budget;
} controlled_allocator;
void *allocate(void *context, unsigned rank, size_t bytes) {
  controlled_allocator *a = context;
  if (*a->budget != SIZE_MAX) {
    if (!*a->budget)
      return NULL;
    --*a->budget;
  }
  return treap_allocate(a->arenas, rank, bytes);
}
void release(void *context, unsigned rank, void *p, size_t bytes) {
  treap_release(((controlled_allocator *)context)->arenas, rank, p, bytes);
}
uint64_t ranks(uint64_t k) { return k == UINT64_MAX ? 0 : lb_key_hash(k); }
ct_record entry(uint64_t k) { return (ct_record){k, k ^ 73, lb_key_hash(k ^ 123)}; }
static void verify_snapshot(const ct_tree *t, const ct_record *expected, size_t n) {
  ct_record actual[2001];
  CHECK(ct_node_count(t->root) == n && n <= COUNT(actual));
  CHECK(ct_tree_list(t, (ct_range){0}, actual, n) == n);
  for (size_t i = 0; i < n; i++)
    CHECK(equal(actual[i], expected[i]));
}
static int by_key(const void *a, const void *b) {
  uint64_t x = ((const ct_record *)a)->key, y = ((const ct_record *)b)->key;
  return (x > y) - (x < y);
}
static void check_empty(treap_arenas *arenas) {
  treap_arenas_destroy(arenas);
  for (size_t i = 0; i < COUNT(arenas->by_rank); i++)
    CHECK(!arenas->by_rank[i].stats.live_bytes && !arenas->by_rank[i].stats.reserved_bytes);
}
// A maximum-rank key creates one node at each rank. Two namespaces share
// those chunks, and destroying either tree must leave the other intact.
void rank_placement(void) {
  treap_arenas arenas = {0};
  treap_arenas_init(&arenas, NULL);
  treap_header a = treap_create(&arenas), b = treap_create(&arenas);
  ct_tree first = treap_view(&a), second = treap_view(&b);
  first.key_hash = second.key_hash = ranks;
  CHECK(ct_tree_set(&first, entry(UINT64_MAX)) == 1);
  CHECK(first.rank + 1 == CT_TREE_RANK_COUNT);
  CHECK(ct_tree_set(&second, entry(UINT64_MAX)) == 1);
  const size_t bytes = sizeof(ct_node) + 4 * sizeof(ct_slot);
  for (size_t i = 0; i < COUNT(arenas.by_rank); i++) {
    CHECK(arenas.by_rank[i].stats.live_bytes == 2 * bytes);
    CHECK(arenas.by_rank[i].stats.chunk_allocations == 1);
  }
  CHECK(ct_tree_erase(&first, UINT64_MAX) == 1);
  for (size_t i = 0; i < COUNT(arenas.by_rank); i++)
    CHECK(arenas.by_rank[i].stats.live_bytes == bytes);
  CHECK(ct_tree_validate(&second) && ct_node_count(second.root) == 1);
  ct_tree_destroy(&first);
  ct_tree_destroy(&second);
  check_empty(&arenas);
}

// Fail each allocation along successful insert/delete paths, including joining
// neighbors and promotion to the maximum rank. Every failure preserves content.
void failures(void) {
  generator gen = seeded(174);
  ct_record base[513];
  for (size_t i = 0; i < 512; ++i)
    base[i] = entry(draw(&gen));
  base[512] = entry(UINT64_MAX);
  size_t insert_failures = 0, delete_failures = 0;
  for (int removing = 0; removing <= 1; ++removing)
    for (size_t trial = 0; trial < 80; ++trial) {
      const uint64_t key = trial == 0 ? UINT64_MAX : removing ? base[trial].key : draw(&gen);
      bool completed = false;
      for (size_t allowed = 0; allowed < 64 && !completed; ++allowed) {
        treap_arenas arenas = {0};
        treap_arenas_init(&arenas, NULL);
        size_t budget = SIZE_MAX;
        {
          controlled_allocator allocator = {&arenas, &budget};
          ct_tree tree = {0};
          tree.key_hash = ranks;
          tree.allocator = (ct_node_allocator){&allocator, allocate, release};
          for (size_t i = 0; i < COUNT(base); i++)
            if (removing || base[i].key != key)
              CHECK(ct_tree_set(&tree, base[i]) == 1);
          ct_record before[514];
          size_t n = ct_node_count(tree.root);
          CHECK(n <= 513 && ct_tree_list(&tree, (ct_range){0}, before, n) == n);
          const uint64_t shape = ct_tree_shape(tree.root, tree.rank);
          budget = allowed;
          int result = removing ? ct_tree_erase(&tree, key) : ct_tree_set(&tree, entry(key));
          if (result >= 0) {
            CHECK(result == 1);
            completed = true;
          } else {
            verify_snapshot(&tree, before, n);
            CHECK(ct_tree_shape(tree.root, tree.rank) == shape);
            if (removing)
              delete_failures++;
            else
              insert_failures++;
          }
          CHECK(ct_tree_validate(&tree));
          if (completed) {
            if (removing) {
              size_t j = 0;
              while (j < n && before[j].key != key)
                ++j;
              CHECK(j < n);
              --n;
              memmove(before + j, before + j + 1, (n - j) * sizeof(*before));
            } else {
              before[n++] = entry(key);
              qsort(before, n, sizeof(*before), by_key);
            }
          }
          verify_snapshot(&tree, before, n);
          ct_tree_destroy(&tree);
        }
        check_empty(&arenas);
      }
      CHECK(completed);
    }
  CHECK(insert_failures > 10 && delete_failures > 0);
  printf("PASS: failed %zu insert and %zu delete allocations without losing records\n",
         insert_failures, delete_failures);
}

void model(void) {
  treap_arenas arenas = {0};
  treap_arenas_init(&arenas, NULL);
  ct_pool pool;
  ct_pool_init(&pool, NULL);
  lb_index h = lb_index_create(&pool);
  ct_tree tree = treap_view(&(treap_header){.arenas = &arenas});
  ct_record expected[2001] = {0};
  generator gen = seeded(857);
  for (size_t i = 0; i < 20000; i++) {
    size_t slot = draw(&gen) % 2000;
    if (i % 13 == 0)
      slot = 2000;
    uint64_t k = slot == 2000 ? UINT64_MAX : slot;
    if (draw(&gen) % 3) {
      ct_record r = {.key = k, .value = draw(&gen) | 1};
      r.hash = draw(&gen);
      if (expected[slot].value)
        CHECK(lb_index_replace(&h, k, r.value, r.hash));
      else
        CHECK(lb_index_set(&h, k, r.value, r.hash) == 1);
      CHECK(ct_tree_set(&tree, r) >= 0);
      expected[slot] = r;
    } else {
      CHECK(lb_index_erase(&h, k) == (expected[slot].value != 0));
      CHECK(ct_tree_erase(&tree, k) == (expected[slot].value != 0));
      expected[slot].value = 0;
    }
    if (i % 53)
      continue;
    CHECK(ct_radix_validate(&h));
    CHECK(ct_tree_validate(&tree));
    uint64_t hash = 0, range_hash = 0;
    ct_record records[2001], range[900], actual;
    size_t n = 0, count = 0;
    for (size_t j = 0; j < COUNT(expected); j++) {
      ct_record r = expected[j];
      if (!r.value)
        continue;
      records[n] = r;
      hash ^= r.hash;
      CHECK(lb_index_find(&h, r.key, &actual) && equal(actual, r));
      CHECK(lb_index_select(&h, n, &actual) && equal(actual, r));
      ++n;
      if (j >= 100 && j < 1000) {
        range_hash ^= r.hash;
        ++count;
      }
    }
    verify_snapshot(&tree, records, n);
    CHECK(ct_radix_hash(&h) == hash);
    ct_range bounds = {100, 1000, true};
    ct_summary summary = lb_index_summary(&h, bounds);
    CHECK(summary.hash == range_hash && summary.count == count);
    CHECK(ct_radix_list(&h, bounds, range, count) == count);
    size_t pos = 0;
    for (size_t j = 100; j < 1000; j++)
      if (expected[j].value)
        CHECK(equal(range[pos++], expected[j]));
  }
  ct_tree_destroy(&tree);
  lb_index_destroy(&h);
  ct_pool_destroy(&pool);
  CHECK(!h.root);
  check_empty(&arenas);
}
int main(void) {
  rank_placement();
  failures();
  model();
  puts("PASS: ordered radix and wide-tree reference, counts/ranges/rank selection, and 20,000 model operations");
}
