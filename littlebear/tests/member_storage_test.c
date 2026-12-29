#define LB_MEMBER_IDS 1
#include "check.h"
#include "cache_driver.h"

static const lb_namespace ns = {11, 7};
static uint64_t add(lb_buffer *batch, lb_record_id id, uint64_t payload) {
  lb_buffer input = {0};
  lb_write_id(&input, id);
  lb_u64(&input, payload);
  uint64_t hash = XXH64(input.data, input.size, 0);
  lb_buffer_free(&input);
  lb_write_id(batch, id);
  lb_u8(batch, 1);
  lb_u32(batch, 16);
  lb_u64(batch, hash);
  lb_u64(batch, payload);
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
  lb_buffer b = {0}, reply = {0};
  lb_record_id zero = lb_pair(UINT64_MAX, 0), last = lb_pair(UINT64_MAX, UINT64_MAX);
  lb_u32(&b, 2);
  add(&b, last, 123);
  add(&b, last, 456);
  CHECK(lb_test_handle(&s, 3, ns, true, s.epoch, 0, lb_buffer_bytes(&b), &reply));
  CHECK(reply.data[0] == lb_status_rejected && !lb_test_cache_entry(&s, ns));
  lb_buffer_free(&reply);
  /* Tamper with the high word. The fingerprint covers both key halves. */
  b.data[4] ^= 1;
  CHECK(lb_test_handle(&s, 3, ns, true, s.epoch, 0, lb_buffer_bytes(&b), &reply));
  CHECK(reply.data[0] == lb_status_rejected && !lb_test_cache_entry(&s, ns));
  lb_buffer_free(&reply);
  lb_buffer_clear(&b);
  lb_u32(&b, 3);
  uint64_t x = add(&b, last, 3);
  uint64_t y = add(&b, zero, 2);
  uint64_t z = add(&b, 0, 1);
  lb_task task = {0};
  CHECK(lb_test_task_prepare(&task, 3, ns, true, s.epoch, 0, lb_buffer_bytes(&b)));
  lb_test_write_window(&task, 3);
  lb_test_task_step(&task, &s);
  CHECK(s.cache.pending_count == 3);
  for (int i = 2; i >= 0; --i)
    CHECK(lb_test_perform(lb_task_io(&task, i)).code == lb_error_ok);
  lb_test_task_step(&task, &s);
  CHECK(task.phase == lb_task_done && lb_test_write_succeeded(&task));
  CHECK(lb_test_cache_fingerprint(&s, ns) == (x ^ y ^ z));
  lb_test_task_dispose(&task, &s);
  lb_buffer_clear(&b);
  lb_u32(&b, 2);
  lb_write_id(&b, last);
  lb_write_id(&b, zero);
  CHECK(lb_test_handle(&s, 2, ns, false, s.epoch, 1, lb_buffer_bytes(&b), &reply));
  lb_reader r = {lb_buffer_bytes(&reply), false};
  CHECK(lb_read_u8(&r) == lb_status_ok && lb_read_u64(&r) == s.epoch && lb_read_u64(&r) == 1);
  CHECK(lb_read_u32(&r) == 2);
  CHECK(lb_read_id(&r) == zero && lb_read_u32(&r) == 16 && lb_read_u64(&r) == y &&
        lb_read_u64(&r) == 2);
  CHECK(lb_read_id(&r) == last && lb_read_u32(&r) == 16 && lb_read_u64(&r) == x &&
        lb_read_u64(&r) == 3);
  CHECK(lb_reader_end(&r));
  lb_buffer_free(&reply);
  lb_store_request pending = {0};
  unsigned char bytes[16];
  CHECK(lb_store_prepare_read(&s.cache, &pending, ns, zero, bytes, sizeof bytes).code ==
        lb_error_ok);
  CHECK(lb_store_erase_record(&s.cache, ns, zero).code == lb_error_busy);
  CHECK(lb_store_erase_record(&s.cache, ns, last).code == lb_error_ok);
  CHECK(lb_test_perform(&pending).code == lb_error_ok);
  CHECK(lb_integer(lb_bytes_make(bytes, 8)) == y);
  CHECK(lb_test_cache_fingerprint(&s, ns) == (y ^ z));
  CHECK(lb_store_clear_namespace(&s.cache, ns, 1).code == lb_error_more_work);
  CHECK(lb_test_cache_fingerprint(&s, ns) == y);
  CHECK(lb_store_clear_namespace(&s.cache, ns, 1).code == lb_error_ok);
  CHECK(!s.cache.index_pool.stats.live_bytes);
  lb_buffer_free(&b);
  lb_test_cache_destroy(&s);
}

static void exchange(void) {
  lb_index a = lb_index_create(NULL), b = lb_index_create(NULL);
  for (unsigned i = 0; i < 1024; i++) {
    lb_record_id id = lb_pair(UINT64_MAX, i);
    CHECK(lb_index_set(&a, id, lb_vpointer(i * 32, 8), lb_key_hash(i)) == 1);
    if (i != 123)
      CHECK(lb_index_set(&b, id, lb_vpointer(i * 32, 8), lb_key_hash(i)) == 1);
  }
  lb_record_id extra = lb_pair(UINT64_MAX, UINT64_MAX);
  CHECK(lb_index_set(&b, extra, lb_vpointer(0, 8), 99) == 1);
  lb_buffer request = {0}, reply = {0};
  CHECK(lb_exchange_begin(lb_index_source(&a), &request));
  CHECK(request.data[3] == 4);
  unsigned seen = 0;
  for (unsigned turns = 0; request.size > 4; ++turns) {
    CHECK(turns < 10);
    CHECK(lb_exchange_receive(lb_index_source(&b), lb_buffer_bytes(&request), &reply));
    lb_recon_workspace work;
    lb_recon_cursor at = {0};
    lb_record_id have[32], need[32];
    lb_recon_differences diff = {have, 32, 0, need, 32, 0};
    CHECK(lb_buffer_reserve(&request, 65536));
    lb_recon_output out = {request.data, request.capacity, 0, 0};
    lb_recon_bytes packet = {reply.data, reply.size};
    CHECK(lb_recon_receive(lb_index_source(&a), lb_recon_role_initiator, packet, &at, &work, &out,
                           &diff, SIZE_MAX) == lb_recon_status_complete);
    if (diff.have_count) {
      CHECK(diff.have_count == 1 && have[0] == lb_pair(UINT64_MAX, 123) && !(seen & 1));
      seen |= 1;
    }
    if (diff.need_count) {
      CHECK(diff.need_count == 1 && need[0] == extra && !(seen & 2));
      seen |= 2;
    }
    request.size = out.size;
    lb_buffer_clear(&reply);
  }
  CHECK(seen == 3);
  uint8_t invalid[] = {'L', 'B', 'R', 4, 18 << 2, 0};
  CHECK(!lb_exchange_receive(lb_index_source(&b), lb_bytes_make(invalid, sizeof invalid), &reply));
  lb_buffer_free(&reply);
  lb_buffer_free(&request);
  lb_index_destroy(&a);
  lb_index_destroy(&b);
}
int main(void) {
  storage();
  exchange();
  puts("PASS member batch validation, parallel writes, fetch, erase, clear and LBR4 exchange");
}
