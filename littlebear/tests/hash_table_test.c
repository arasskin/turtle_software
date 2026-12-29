#include "check.h"
#include "namespaces.h"

typedef struct {
  lb_namespace key;
  lb_index value;
} row;
typedef struct {
  row items[4096];
  size_t size;
} model;
static lb_index *find(model *m, lb_namespace k) {
  for (size_t i = 0; i < m->size; i++)
    if (m->items[i].key.low64 == k.low64 && m->items[i].key.high64 == k.high64)
      return &m->items[i].value;
  return NULL;
}
static lb_index *put(model *m, lb_namespace k) {
  lb_index *v = find(m, k);
  if (v)
    return v;
  CHECK(m->size < COUNT(m->items));
  m->items[m->size] = (row){.key = k};
  return &m->items[m->size++].value;
}
static bool erase(model *m, lb_namespace k) {
  lb_index *v = find(m, k);
  if (!v)
    return false;
  for (size_t i = 0; i < m->size; i++)
    if (v == &m->items[i].value) {
      m->items[i] = m->items[--m->size];
      return true;
    }
  abort();
}
bool same(lb_index a, lb_index b) {
  return a.root == b.root && a.pool == b.pool;
}
void verify(lb_directory *t, model *expected) {
  CHECK(t->count == expected->size);
  bool seen[4096] = {0};
  for (size_t i = 0; i < t->count; i++) {
    lb_namespace k = t->entries[i].key;
    lb_index *v = find(expected, k);
    CHECK(v && same(t->entries[i].value, *v));
    size_t j = 0;
    while (&expected->items[j].value != v)
      ++j;
    CHECK(!seen[j]);
    seen[j] = true;
    lb_index *got = lb_directory_get(t, k);
    CHECK(got && same(*got, *v));
    CHECK(same(*lb_directory_get(t, k), *v));
  }
}
static size_t allocation_calls = 0, fail_at = 0;
void *test_allocate(size_t alignment, size_t bytes) {
  if (++allocation_calls == fail_at)
    return NULL;
  return aligned_memory(alignment, bytes);
}
void presence_and_boundaries(void) {
  CHECK(sizeof(lb_index) == 2 * sizeof(void *));
  lb_directory t = lb_directory_create(0, test_allocate);
  CHECK(!!t.initialized && allocation_calls == 0);
  CHECK(!t.entries && !t.slots && !t.capacity && !t.buckets);
  model expected = {0};
  const lb_namespace keys[] = {
      {0, 0}, {0, UINT64_MAX}, {UINT64_MAX, 0}, (lb_namespace){UINT64_MAX, UINT64_MAX}};
  for (size_t i = 0; i < COUNT(keys); i++) {
    lb_namespace key = keys[i];
    CHECK(!lb_directory_get(&t, key));
    CHECK(lb_directory_insert(&t, key, (lb_index){0}));
    CHECK(!lb_directory_get(&t, key)->root);
    lb_directory_get(&t, key)->root = (ct_radix_branch *)(uintptr_t)42;
    put(&expected, key)->root = (ct_radix_branch *)(uintptr_t)42;
    verify(&t, &expected);
  }
  // Existing values can change without allocation.
  allocation_calls = 0;
  fail_at = 1;
  *lb_directory_get(&t, keys[0]) = (lb_index){0};
  *put(&expected, keys[0]) = (lb_index){0};
  CHECK(allocation_calls == 0);
  verify(&t, &expected);
  for (size_t i = 0; i < COUNT(keys); i++) {
    lb_namespace key = keys[i];
    CHECK(lb_directory_erase(&t, key));
    CHECK(!lb_directory_erase(&t, key));
    erase(&expected, key);
    verify(&t, &expected);
  }
  CHECK(allocation_calls == 0);
  fail_at = 0;
  CHECK(lb_directory_insert(&t, (lb_namespace){UINT64_MAX, UINT64_MAX}, (lb_index){0}));
  lb_directory_clear(&t);
  verify(&t, &expected);
  lb_directory_destroy(&t);
  CHECK(!t.initialized);
  CHECK(!lb_directory_insert(&t, (lb_namespace){0}, (lb_index){0}));
  CHECK(!lb_directory_reserve(&t, 1));
  CHECK(!lb_directory_erase(&t, (lb_namespace){0}));
  lb_directory_clear(&t);
  lb_directory_destroy(&t);
}
void collisions_and_deletion(void) {
  lb_directory t = lb_directory_create(0, ct_system_allocate);
  model expected = {0};
  // All share the exact hash. Equality must still use high64, without an early
  // capacity failure from the former table's two-choice collisions.
  for (uint64_t i = 0; i < 512; ++i) {
    lb_namespace k = {123, i};
    lb_index v = {0};
    v.root = (ct_radix_branch *)(uintptr_t)(i + 1);
    CHECK(lb_directory_insert(&t, k, v));
    *put(&expected, k) = v;
  }
  verify(&t, &expected);
  for (uint64_t i = 0; i < 512; i += 2) {
    CHECK(lb_directory_erase(&t, (lb_namespace){123, i}));
    CHECK(erase(&expected, (lb_namespace){123, i}));
  }
  verify(&t, &expected);
  CHECK(!lb_directory_get(&t, (lb_namespace){123, 999}));
  lb_directory_destroy(&t);
}
void allocation_failures(void) {
  lb_directory invalid = lb_directory_create(SIZE_MAX, ct_system_allocate);
  CHECK(!invalid.initialized);
  invalid = lb_directory_create(0, NULL);
  CHECK(!invalid.initialized);
  // Fail every allocation in eager creation, then every allocation while
  // lazily building a directory through multiple value and index growths.
  size_t creation_failures = 0, insert_failures = 0, populated_failures = 0;
  for (size_t failure = 1;; ++failure) {
    allocation_calls = 0;
    fail_at = failure;
    lb_directory t = lb_directory_create(1024, test_allocate);
    if (t.initialized) {
      lb_directory_destroy(&t);
      break;
    }
    ++creation_failures;
  }
  CHECK(creation_failures >= 2);
  for (size_t failure = 1;; ++failure) {
    allocation_calls = 0;
    fail_at = failure;
    lb_directory t = lb_directory_create(0, test_allocate);
    model expected = {0};
    bool failed = false;
    generator gen = seeded(123);
    for (size_t i = 0; i < 1024; ++i) {
      lb_namespace k = {draw(&gen), draw(&gen)};
      lb_index v = {0};
      v.root = (ct_radix_branch *)(uintptr_t)(i + 1);
      if (!lb_directory_insert(&t, k, v)) {
        failed = true;
        ++insert_failures;
        populated_failures += expected.size != 0;
        verify(&t, &expected);
        CHECK(!lb_directory_get(&t, k));
        fail_at = 0;
        CHECK(lb_directory_insert(&t, k, v));
      }
      *put(&expected, k) = v;
    }
    verify(&t, &expected);
    lb_directory_destroy(&t);
    if (!failed)
      break;
  }
  CHECK(insert_failures > 10 && populated_failures > 5);
  // reserve can relocate values before the index allocation fails. Contents
  // must remain searchable; old value addresses are intentionally not retained.
  size_t reserve_failures = 0;
  for (size_t failure = 1;; ++failure) {
    fail_at = 0;
    lb_directory t = lb_directory_create(0, test_allocate);
    model expected = {0};
    for (uint64_t i = 0; i < 16; ++i) {
      CHECK(lb_directory_insert(&t, (lb_namespace){i, i}, (lb_index){0}));
      put(&expected, (lb_namespace){i, i});
    }
    allocation_calls = 0;
    fail_at = failure;
    bool ok = lb_directory_reserve(&t, 4096);
    verify(&t, &expected);
    fail_at = 0;
    CHECK(lb_directory_reserve(&t, 4096));
    verify(&t, &expected);
    lb_directory_destroy(&t);
    if (ok)
      break;
    ++reserve_failures;
  }
  CHECK(reserve_failures >= 2);
  printf("Dense allocation failures checked: create=%zu insert=%zu reserve=%zu\n",
         creation_failures, insert_failures, reserve_failures);
}
void random_operations(void) {
  lb_directory t = lb_directory_create(1, ct_system_allocate);
  generator gen = seeded(0xBEA4);
  lb_namespace keys[4096] = {{UINT64_MAX, UINT64_MAX}, {0, 0}};
  for (size_t i = 2; i < COUNT(keys); i++) {
    keys[i].low64 = draw(&gen);
    keys[i].high64 = draw(&gen);
  }
  model expected = {0};
  for (size_t step = 0; step < 50000; ++step) {
    lb_namespace key = keys[draw(&gen) % COUNT(keys)];
    switch (draw(&gen) % 4) {
    case 0:
      CHECK(lb_directory_erase(&t, key) == (erase(&expected, key) != 0));
      break;
    case 1:
    case 2: {
      lb_index v = {0};
      v.root = (ct_radix_branch *)(uintptr_t)draw(&gen);
      lb_index *entry = lb_directory_get(&t, key);
      if (entry)
        *entry = v;
      else
        CHECK(lb_directory_insert(&t, key, v));
      *put(&expected, key) = v;
      break;
    }
    default:
      break;
    }
    lb_index *reference = find(&expected, key);
    lb_index *found = lb_directory_get(&t, key);
    CHECK((found != NULL) == (reference != NULL));
    if (found != NULL)
      CHECK(same(*found, *reference));
    CHECK(t.count == expected.size);
    if (step % 997 == 0)
      verify(&t, &expected);
  }
  CHECK(t.buckets > 1);
  verify(&t, &expected);
  lb_directory_destroy(&t);
}

void grows_past_former_limit(void) {
  lb_directory t = lb_directory_create(0, ct_system_allocate);
  const size_t total = 262145;
  generator gen = seeded(876);
  lb_namespace *keys = malloc(total * sizeof(*keys));
  CHECK(keys);
  for (size_t i = 0; i < total; ++i) {
    keys[i].low64 = draw(&gen);
    keys[i].high64 = draw(&gen);
    lb_index v = {0};
    v.root = (ct_radix_branch *)(uintptr_t)(i + 1);
    CHECK(lb_directory_insert(&t, keys[i], v));
  }
  CHECK(t.count == total);
  for (size_t i = 0; i < total; ++i)
    CHECK(lb_directory_get(&t, keys[i])->root == (ct_radix_branch *)(uintptr_t)(i + 1));
  free(keys);
  lb_directory_destroy(&t);
}
void actual_namespaces(void) {
  ct_pool pool = {0};
  ct_pool_init(&pool, NULL);
  lb_directory t = lb_directory_create(1, ct_system_allocate);
  const lb_namespace a = {1, 2}, b = {3, 4};
  CHECK(lb_directory_insert(&t, a, lb_index_create(&pool)));
  CHECK(lb_directory_insert(&t, b, lb_index_create(&pool)));
  CHECK(lb_index_set(lb_directory_get(&t, a), 10, 11, UINT64_MAX) == 1);
  CHECK(lb_index_set(lb_directory_get(&t, b), 20, 22, UINT64_MAX) == 1);
  CHECK(lb_directory_reserve(&t, 16));
  CHECK(lb_index_get(lb_directory_get(&t, a), 10) == 11);
  CHECK(lb_index_get(lb_directory_get(&t, a), 20) == 0);
  CHECK(lb_index_get(lb_directory_get(&t, b), 20) == 22);
  CHECK(lb_index_erase(lb_directory_get(&t, a), 10) == 1);
  CHECK(lb_directory_get(&t, a));
  CHECK(!lb_directory_get(&t, a)->root);
  CHECK(lb_directory_erase(&t, a));
  CHECK(lb_directory_get(&t, a) == NULL);
  CHECK(lb_index_erase(lb_directory_get(&t, b), 20) == 1);
  lb_directory_clear(&t);
  CHECK(lb_directory_get(&t, b) == NULL);
  lb_directory_destroy(&t);
  ct_pool_destroy(&pool);
  CHECK(!pool.stats.live_bytes && !pool.stats.reserved_bytes);
}
int main(void) {
  presence_and_boundaries();
  collisions_and_deletion();
  allocation_failures();
  random_operations();
  grows_past_former_limit();
  actual_namespaces();
  puts("PASS: dense namespace presence, full keys, collisions, growth/failure, 50,000 random "
       "operations, and live trees");
}
