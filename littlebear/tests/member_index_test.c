#define _POSIX_C_SOURCE 200809L
#define LB_MEMBER_IDS 1
#include "check.h"
#include "../../littlebear_index_sync.h"
enum { PARENTS = 258, MEMBERS = 67, CAP = PARENTS * MEMBERS };
static uint64_t expected[PARENTS][MEMBERS];
static LittlebearReconItem rows[CAP], listed[CAP];
static uint64_t prefix[CAP + 1];
static uint64_t random_word(void) {
  static uint64_t x = 0x76543210abcdefffULL;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  return x;
}
static uint64_t key(size_t i) { return i == PARENTS - 1 ? UINT64_MAX : (uint64_t)i << 45; }
static uint64_t member(size_t j) { return j == MEMBERS - 1 ? UINT64_MAX : (uint64_t)j << 43; }
static bool scalar(size_t i) { return i % 5 == 1; }
static unsigned lower_bound(LittlebearRecordId id, unsigned n) {
  unsigned lo = 0;
  while (lo < n) {
    unsigned m = lo + (n - lo) / 2;
    if (rows[m].id < id)
      lo = m + 1;
    else
      n = m;
  }
  return lo;
}
static void verify_against_model(LittlebearIndex *t) {
  CHECK(!t->root || containers_radix_check_node(t->root, 0, 0, 64, littlebear_weight));
  unsigned n = 0;
  for (unsigned i = 0; i < PARENTS; i++) {
    ContainersRecord r;
    bool present = containers_radix_get(t, key(i), &r);
    unsigned start = n;
    for (unsigned j = 0; j < MEMBERS; j++)
      if (expected[i][j]) {
        CHECK(present);
        CHECK(littlebear_index_get(t, littlebear_pair(key(i), member(j))) ==
              littlebear_vpointer(expected[i][j] & LB_OFFSET_MASK & ~3ULL, 1));
        rows[n] = (LittlebearReconItem){littlebear_pair(key(i), member(j)), expected[i][j]};
        prefix[n + 1] = prefix[n] ^ expected[i][j];
        ++n;
      }
    CHECK(present == (n > start));
    if (present && littlebear_members(r.value)) {
      LittlebearIndex sub = {littlebear_members(r.value), t->pool};
      CHECK(containers_radix_validate(&sub) && containers_radix_count(&sub) == n - start);
    }
  }
  CHECK(n == containers_radix_count(t) && prefix[n] == containers_radix_hash(t));
  CHECK(littlebear_index_list_cb(t, (LittlebearReconRange){0}, listed, CAP) == n);
  for (unsigned i = 0; i < n; i++) {
    LittlebearRecordId id;
    CHECK(littlebear_index_select_id(t, i, &id) && id == rows[i].id);
    CHECK(listed[i].id == id && listed[i].fingerprint == rows[i].fingerprint);
  }
  LittlebearRecordId end;
  CHECK(!littlebear_index_select_id(t, n, &end));
  for (int trial = 0; trial < 200; trial++) {
    LittlebearRecordId a = littlebear_pair(key(random_word() % PARENTS), member(random_word() % MEMBERS));
    LittlebearRecordId b = littlebear_pair(key(random_word() % PARENTS), member(random_word() % MEMBERS));
    if (a > b) {
      LittlebearRecordId tmp = a;
      a = b;
      b = tmp;
    }
    if (trial % 7 == 0 || a == b)
      b = 0;
    if (trial % 3 == 0 && a && (!b || a + 1 < b))
      --a;
    unsigned i = lower_bound(a, n), j = b ? lower_bound(b, n) : n;
    LittlebearReconRange range = {a, b};
    LittlebearReconSummary s;
    CHECK(littlebear_index_summarize_cb(t, range, &s));
    CHECK(s.count == j - i && s.fingerprint == (prefix[j] ^ prefix[i]));
    size_t cap = random_word() % 100;
    size_t count = littlebear_index_list_cb(t, range, listed, cap);
    CHECK(count == CT_MIN(cap, j - i));
    for (size_t x = 0; x < count; x++) {
      CHECK(listed[x].id == rows[i + x].id);
      CHECK(listed[x].fingerprint == rows[i + x].fingerprint);
    }
  }
}
static void update(LittlebearIndex *t, unsigned i, unsigned j, bool erase) {
  uint64_t *value = &expected[i][j], hash = random_word() | 1;
  uint64_t loc = littlebear_vpointer(hash & LB_OFFSET_MASK & ~3ULL, 1);
  LittlebearRecordId id = littlebear_pair(key(i), member(j));
  if (erase)
    CHECK(littlebear_index_erase(t, id) == (*value != 0));
  else if (*value && (hash & 2))
    CHECK(littlebear_index_replace(t, id, loc, hash));
  else
    CHECK(littlebear_index_set(t, id, loc, hash) == (*value == 0));
  *value = erase ? 0 : hash;
}
static size_t budget;
static void *limited(size_t alignment, size_t bytes) {
  if (!budget)
    return NULL;
  --budget;
  return containers_system_allocate(alignment, bytes);
}

/* Fail each allocation during inline promotion, child split and a split
 * of the outer leaf. The fourth case grows a three-edge child directory
 * before failing to allocate its new leaf. Its capacity may have increased,
 * but no child or old file reference may be lost. */
static void allocation_failures(void) {
  for (unsigned scenario = 0; scenario < 4; ++scenario) {
    for (unsigned limit = 0;; ++limit) {
      CHECK(limit < 64);
      ContainersPool pool;
      containers_pool_init(&pool, limited);
      LittlebearIndex t = littlebear_index_create(&pool);
      unsigned n = scenario == 0 ? 1 : CT_RADIX_BLOCK + (scenario == 3);
      budget = SIZE_MAX;
      for (unsigned i = 0; i < n; ++i) {
        LittlebearRecordId id = scenario == 2 ? littlebear_pair(i, 1) : littlebear_pair(0, i);
        CHECK(littlebear_index_set(&t, id, littlebear_vpointer(i * 32, 1), i + 1) == 1);
      }
      uint64_t before = containers_radix_hash(&t);
      size_t live = pool.stats.live_bytes;
      budget = limit;
      LittlebearRecordId id = scenario == 2 ? littlebear_pair(n, 1) : littlebear_pair(0, scenario == 3 ? 48 : n);
      int inserted = littlebear_index_set(&t, id, littlebear_vpointer(n * 32, 1), 99);
      if (inserted != 1) {
        CHECK(inserted == -1 && !littlebear_index_get(&t, id));
        CHECK(containers_radix_hash(&t) == before && containers_radix_count(&t) == n);
        if (scenario != 3) CHECK(pool.stats.live_bytes == live);
      }
      for (unsigned i = 0; i < n; ++i) {
        LittlebearRecordId old = scenario == 2 ? littlebear_pair(i, 1) : littlebear_pair(0, i);
        CHECK(littlebear_index_get(&t, old) == littlebear_vpointer(i * 32, 1));
      }
      littlebear_index_destroy(&t);
      CHECK(!pool.stats.live_bytes);
      containers_pool_destroy(&pool);
      if (inserted == 1)
        break;
    }
  }
}
int main(void) {
  allocation_failures();
  ContainersPool pool = {0};
  LittlebearIndex t = littlebear_index_create(&pool);
  verify_against_model(&t);
  for (unsigned j = 0; j < MEMBERS; j++)
    update(&t, 0, j, false);
  update(&t, PARENTS - 1, MEMBERS - 1, false);
  update(&t, 1, 0, false);
  update(&t, 1, 1, false);
  update(&t, 1, 1, true);
  CHECK(!littlebear_members(containers_radix_find_record(t.root, key(1))->value));
  verify_against_model(&t);
  for (int k = 0; k < 40000; k++) {
    unsigned i = random_word() % PARENTS;
    update(&t, i, scalar(i) ? 0 : random_word() % MEMBERS, random_word() % 3 == 0);
    if (k % 1000 == 0)
      verify_against_model(&t);
  }
  for (unsigned i = 0; i < PARENTS; i++) {
    for (unsigned j = 0; j < MEMBERS; j++)
      if (expected[i][j])
        update(&t, i, j, true);
    if (!(i % 12))
      verify_against_model(&t);
  }
  verify_against_model(&t);
  littlebear_index_destroy(&t);
  CHECK(pool.stats.live_bytes == 0);
  containers_pool_destroy(&pool);
  puts("PASS mixed inserts, updates, erasures, counts, hashes, ranks, lists, ranges and endpoints");
}
