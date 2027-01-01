#define LB_MEMBER_IDS 1
#include "check.h"
#include "cache_driver.h"

static const LittlebearNamespace ns = {11, 7};
static uint64_t add(LittlebearBuffer *batch, LittlebearRecordId id, uint64_t payload) {
  LittlebearBuffer input = {0};
  littlebear_write_id(&input, id);
  littlebear_u64(&input, payload);
  uint64_t hash = XXH64(input.data, input.size, 0);
  littlebear_buffer_free(&input);
  littlebear_write_id(batch, id);
  littlebear_u8(batch, 1);
  littlebear_u32(batch, 16);
  littlebear_u64(batch, hash);
  littlebear_u64(batch, payload);
  return hash;
}
static void storage(void) {
  lb_test_cache s = {0};
  char path[] = "/tmp/littlebear-members-XXXXXX";
  int fd = mkstemp(path);
  CHECK(fd >= 0);
  close(fd);
  CHECK(lb_test_cache_create(&s, path, 19, 1 << 20).code == lb_error_ok);
  CHECK(unlink(path) == 0);
  LittlebearBuffer b = {0}, reply = {0};
  LittlebearRecordId zero = littlebear_pair(UINT64_MAX, 0), last = littlebear_pair(UINT64_MAX, UINT64_MAX);
  littlebear_u32(&b, 2);
  add(&b, last, 123);
  add(&b, last, 456);
  CHECK(lb_test_handle(&s, 3, ns, true, s.epoch, 0, littlebear_buffer_bytes(&b), &reply));
  CHECK(reply.data[0] == lb_status_rejected && !lb_test_cache_entry(&s, ns));
  littlebear_buffer_free(&reply);
  /* Tamper with the high word. The fingerprint covers both key halves. */
  b.data[4] ^= 1;
  CHECK(lb_test_handle(&s, 3, ns, true, s.epoch, 0, littlebear_buffer_bytes(&b), &reply));
  CHECK(reply.data[0] == lb_status_rejected && !lb_test_cache_entry(&s, ns));
  littlebear_buffer_free(&reply);
  littlebear_buffer_clear(&b);
  littlebear_u32(&b, 3);
  uint64_t x = add(&b, last, 3);
  uint64_t y = add(&b, zero, 2);
  uint64_t z = add(&b, 0, 1);
  LittlebearTask task = {0};
  CHECK(lb_test_task_prepare(&task, 3, ns, true, s.epoch, 0, littlebear_buffer_bytes(&b)));
  lb_test_write_window(&task, 3);
  lb_test_task_step(&task, &s);
  CHECK(s.cache.pending_count == 3);
  for (int i = 2; i >= 0; --i)
    CHECK(lb_test_perform(littlebear_task_io(&task, i)).code == lb_error_ok);
  lb_test_task_step(&task, &s);
  CHECK(task.phase == lb_task_done && lb_test_write_succeeded(&task));
  CHECK(lb_test_cache_fingerprint(&s, ns) == (x ^ y ^ z));
  lb_test_task_dispose(&task, &s);
  littlebear_buffer_clear(&b);
  littlebear_u32(&b, 2);
  littlebear_write_id(&b, last);
  littlebear_write_id(&b, zero);
  CHECK(lb_test_handle(&s, 2, ns, false, s.epoch, 1, littlebear_buffer_bytes(&b), &reply));
  LittlebearReader r = {littlebear_buffer_bytes(&reply), false};
  CHECK(littlebear_read_u8(&r) == lb_status_ok && littlebear_read_u64(&r) == s.epoch && littlebear_read_u64(&r) == 1);
  CHECK(littlebear_read_u32(&r) == 2);
  CHECK(littlebear_read_id(&r) == zero && littlebear_read_u32(&r) == 16 && littlebear_read_u64(&r) == y &&
        littlebear_read_u64(&r) == 2);
  CHECK(littlebear_read_id(&r) == last && littlebear_read_u32(&r) == 16 && littlebear_read_u64(&r) == x &&
        littlebear_read_u64(&r) == 3);
  CHECK(littlebear_reader_end(&r));
  littlebear_buffer_free(&reply);
  LittlebearStoreRequest pending = {0};
  unsigned char bytes[16];
  CHECK(littlebear_store_prepare_read(&s.cache, &pending, ns, zero, bytes, sizeof bytes).code ==
        lb_error_ok);
  CHECK(littlebear_store_erase_record(&s.cache, ns, zero).code == lb_error_busy);
  CHECK(littlebear_store_erase_record(&s.cache, ns, last).code == lb_error_ok);
  CHECK(lb_test_perform(&pending).code == lb_error_ok);
  CHECK(littlebear_integer(littlebear_bytes_make(bytes, 8)) == y);
  CHECK(lb_test_cache_fingerprint(&s, ns) == (y ^ z));
  CHECK(littlebear_store_clear_namespace(&s.cache, ns, 1).code == lb_error_more_work);
  CHECK(lb_test_cache_fingerprint(&s, ns) == y);
  CHECK(littlebear_store_clear_namespace(&s.cache, ns, 1).code == lb_error_ok);
  CHECK(!s.cache.index_pool.stats.live_bytes);
  littlebear_buffer_free(&b);
  lb_test_cache_destroy(&s);
}

static void exchange(void) {
  LittlebearIndex a = littlebear_index_create(NULL), b = littlebear_index_create(NULL);
  for (unsigned i = 0; i < 1024; i++) {
    LittlebearRecordId id = littlebear_pair(UINT64_MAX, i);
    CHECK(littlebear_index_set(&a, id, littlebear_vpointer(i * 32, 8), littlebear_key_hash(i)) == 1);
    if (i != 123)
      CHECK(littlebear_index_set(&b, id, littlebear_vpointer(i * 32, 8), littlebear_key_hash(i)) == 1);
  }
  LittlebearRecordId extra = littlebear_pair(UINT64_MAX, UINT64_MAX);
  CHECK(littlebear_index_set(&b, extra, littlebear_vpointer(0, 8), 99) == 1);
  LittlebearBuffer request = {0}, reply = {0};
  CHECK(littlebear_exchange_begin(littlebear_index_source(&a), &request));
  CHECK(request.data[3] == 4);
  unsigned seen = 0;
  for (unsigned turns = 0; request.size > 4; ++turns) {
    CHECK(turns < 10);
    CHECK(littlebear_exchange_receive(littlebear_index_source(&b), littlebear_buffer_bytes(&request), &reply));
    LittlebearReconWorkspace work;
    LittlebearReconCursor at = {0};
    LittlebearRecordId have[32], need[32];
    LittlebearReconDifferences diff = {have, 32, 0, need, 32, 0};
    CHECK(littlebear_buffer_reserve(&request, 65536));
    LittlebearReconOutput out = {request.data, request.capacity, 0, 0};
    LittlebearReconBytes packet = {reply.data, reply.size};
    CHECK(littlebear_recon_receive(littlebear_index_source(&a), lb_recon_role_initiator, packet, &at, &work, &out,
                           &diff, SIZE_MAX) == lb_recon_status_complete);
    if (diff.have_count) {
      CHECK(diff.have_count == 1 && have[0] == littlebear_pair(UINT64_MAX, 123) && !(seen & 1));
      seen |= 1;
    }
    if (diff.need_count) {
      CHECK(diff.need_count == 1 && need[0] == extra && !(seen & 2));
      seen |= 2;
    }
    request.size = out.size;
    littlebear_buffer_clear(&reply);
  }
  CHECK(seen == 3);
  uint8_t invalid[] = {'L', 'B', 'R', 4, 18 << 2, 0};
  CHECK(!littlebear_exchange_receive(littlebear_index_source(&b), littlebear_bytes_make(invalid, sizeof invalid), &reply));
  littlebear_buffer_free(&reply);
  littlebear_buffer_free(&request);
  littlebear_index_destroy(&a);
  littlebear_index_destroy(&b);
}
int main(void) {
  storage();
  exchange();
  puts("PASS member batch validation, parallel writes, fetch, erase, clear and LBR4 exchange");
}
