#include "packets.h"
#include "check.h"
#include "../../littlebear_index_sync.h"

static void test_list_boundaries(ContainersPool *pool) {
  LittlebearIndex index = littlebear_index_create(pool);
  LittlebearReconItem items[100];
  for (unsigned i = 0; i < 99; ++i)
    CHECK(littlebear_index_set(&index, (uint64_t)i << 32, i+1, i) == 1);
  CHECK(littlebear_index_set(&index, UINT64_MAX, 1, 99) == 1);
  LittlebearReconSource source = littlebear_index_source(&index);
  CHECK(source.list(source.context, (LittlebearReconRange){0}, NULL, 0) == 0);
  CHECK(source.list(source.context, (LittlebearReconRange){0}, items, 100) == 100);
  for (unsigned i = 0; i < 100; ++i) {
    CHECK(items[i].id == (i == 99 ? UINT64_MAX : (uint64_t)i << 32));
    CHECK(items[i].fingerprint == i);
  }
  CHECK(source.list(source.context, (LittlebearReconRange){1, UINT64_MAX}, items, 100) == 98);
  CHECK(source.list(source.context, (LittlebearReconRange){UINT64_MAX, 0}, items, 100) == 1);
  CHECK(items[0].id == UINT64_MAX);
  littlebear_index_destroy(&index);
}

int main(void) {
  ContainersPool pool = {0};
  containers_pool_init(&pool, NULL);
  test_list_boundaries(&pool);
  LittlebearIndex a = littlebear_index_create(&pool), b = littlebear_index_create(&pool);
  bool expected_have[4000] = {0}, expected_need[4000] = {0}, got_have[4000] = {0},
       got_need[4000] = {0};
  for (uint64_t i = 1; i < 4000; ++i) {
    const uint64_t id = i, hash = littlebear_key_hash(i);
    const bool changed = i >= 1500 && i < 1600;
    if (i < 3000)
      CHECK(littlebear_index_set(&a, id, 1, hash) == 1);
    if (i >= 1000)
      CHECK(littlebear_index_set(&b, id, 1, changed ? littlebear_key_hash(i + 4000) : hash) == 1);
    if (i < 1000 || changed)
      expected_have[id] = true;
    if (i >= 3000 || changed)
      expected_need[id] = true;
  }

  LittlebearReconWorkspace work = {0};
  uint8_t memory[4096];
  LittlebearReconOutput out = {memory, sizeof(memory), 0, 0};
  CHECK(littlebear_recon_begin(littlebear_index_source(&a), &work, &out) == lb_recon_status_complete);
  packets batch = {0};
  append_packet(&batch, out);
  bool to_b = true;
  size_t turns = 0;
  while (batch.count) {
    CHECK(++turns < 100);
    packets next = {0};
    for (size_t i = 0; i < batch.count; i++) {
      LittlebearReconCursor cursor = {0};
      uint64_t have[32], need[32];
      LittlebearReconDifferences differences = {have, 32, 0, need, 32, 0};
      for (;;) {
        const LittlebearReconStatus code =
            littlebear_recon_receive(littlebear_index_source(to_b ? &b : &a),
                             to_b ? lb_recon_role_responder : lb_recon_role_initiator,
                             batch.data[i], &cursor, &work, &out, &differences, 3);
        CHECK(code == lb_recon_status_complete || code == lb_recon_status_more ||
              code == lb_recon_status_output_full || code == lb_recon_status_differences_full);
        if (!to_b) {
          for (size_t j = 0; j < differences.have_count; j++) {
            CHECK(have[j] < 4000);
            got_have[have[j]] = true;
          }
          for (size_t j = 0; j < differences.need_count; j++) {
            CHECK(need[j] < 4000);
            got_need[need[j]] = true;
          }
        }
        if (out.size > sizeof(lb_recon_MAGIC))
          append_packet(&next, out);
        if (code == lb_recon_status_complete)
          break;
      }
    }
    drop_packets(&batch);
    batch = next;
    to_b = !to_b;
  }
  CHECK(!memcmp(got_have, expected_have, sizeof(got_have)) &&
        !memcmp(got_need, expected_need, sizeof(got_need)));
  CHECK(containers_radix_validate(&a) && containers_radix_validate(&b));
  littlebear_index_destroy(&a);
  littlebear_index_destroy(&b);
  containers_pool_destroy(&pool);
  puts("PASS: ordered radix reconciliation with independent hashes and 100 same-key "
       "content edits");
}
