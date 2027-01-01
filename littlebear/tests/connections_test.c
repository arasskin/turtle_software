#define _POSIX_C_SOURCE 200809L
#include "../../littlebear_client_connections.h"
#include "cache_driver.h"
#include <stdio.h>

static void test_subscribers_changed(void *context, LittlebearNamespace ns, const LittlebearPublication *p) {
  littlebear_subscribers_changed(context, ns, p);
}
static uint64_t random_state = 71;
static uint64_t random_value(void) {
  random_state = random_state * UINT64_C(6364136223846793005) + 1;
  return random_state >> 16;
}
static void check_timers(LittlebearConnections *s) {
  for (size_t i = 0; i < s->timer_count; ++i) {
    assert(s->timers[i]->timer_index == i);
    if (i) assert(s->timers[(i - 1) / 2]->deadline <= s->timers[i]->deadline);
  }
}
static void pool_and_timers(void) {
  LittlebearBufferPool buffers = CT_ZERO;
  LittlebearSubscribers subscribers = CT_ZERO;
  LittlebearConnections s = CT_ZERO;
  s.buffers = &buffers; s.subscribers = &subscribers;
  subscribers.context = &s;
  subscribers.reserve = littlebear_connection_delivery_reserve;
  subscribers.wake = littlebear_connection_delivery_wake;
  LittlebearClient *clients[1031];
  s.memory_budget = 32 * 1024 * 1024;
  for (size_t i = 0; i < 1031; ++i) {
    clients[i] = littlebear_connection_take(&s);
    assert(clients[i]);
    clients[i]->fd = (int)i;
    littlebear_timer_touch(&s, clients[i], random_value() % 100000);
    littlebear_queue_push(&s.ready, clients[i]);
    littlebear_queue_push(&s.ready, clients[i]);
  }
  assert(s.count == 1031 && s.slab_count == 9);
  for (size_t i = 0; i < 1031; ++i) {
    assert(clients[i]->receive.owner == clients[i]);
    assert(littlebear_queue_pop(&s.ready) == clients[i]);
  }
  assert(!littlebear_queue_pop(&s.ready));
  for (size_t i = 0; i < 10000; ++i) {
    LittlebearClient *c = clients[random_value() % 1031];
    if (random_value() % 3) littlebear_timer_touch(&s, c, random_value() % 100000);
    else littlebear_timer_remove(&s, c);
    check_timers(&s);
  }
  for (size_t i = 0; i < 1031; ++i) {
    LittlebearClient *c = clients[i];
    littlebear_queue_push(&s.ready, c);
    littlebear_queue_push(&s.submission_wait, c);
    littlebear_queue_push(&s.ready, c);
    littlebear_connection_release(&s, c);
    LittlebearClient *reused = littlebear_connection_take(&s);
    assert(reused == c && reused->timer_index == SIZE_MAX && !reused->queue);
    assert(reused->receive.owner == reused && !reused->closing);
    littlebear_connection_release(&s, reused);
    check_timers(&s);
  }
  assert(!s.count && !s.timer_count && !s.ready.head && !s.submission_wait.head);
  littlebear_connections_destroy(&s);
  littlebear_buffers_trim(&buffers); assert(!buffers.allocated); containers_map_free(&subscribers.watches);
}
static void buffers_and_budget(void) {
  LittlebearBufferPool buffers = CT_ZERO;
  LittlebearSubscribers subscribers = CT_ZERO;
  LittlebearConnections s = CT_ZERO;
  s.buffers = &buffers; s.subscribers = &subscribers;
  subscribers.context = &s;
  subscribers.reserve = littlebear_connection_delivery_reserve;
  subscribers.wake = littlebear_connection_delivery_wake;
  LittlebearBuffer a = CT_ZERO, b = CT_ZERO;
  s.memory_budget = 32 * 1024 * 1024;
  assert(littlebear_buffer_borrow(&s, &a, 100));
  uint8_t *original = a.data;
  assert(a.capacity == 128);
  littlebear_buffer_return(s.buffers, &a);
  assert(!a.data && s.buffers->cached == 128);
  assert(littlebear_buffer_borrow(&s, &b, 100) && b.data == original);
  littlebear_buffer_return(s.buffers, &b);
  assert(littlebear_buffer_borrow(&s, &a, LB_MAX_FRAME + 4));
  assert(a.capacity == LB_MAX_FRAME + 4);
  littlebear_buffer_return(s.buffers, &a);
  assert(s.buffers->cached == 128);
  s.memory_budget = 64;
  assert(!littlebear_buffer_borrow(&s, &a, 100) && !s.buffers->allocated);
  assert(littlebear_buffer_borrow(&s, &a, 64));
  assert(!littlebear_buffer_borrow(&s, &b, 64));
  littlebear_buffer_return(s.buffers, &a);
  littlebear_connections_destroy(&s);
  littlebear_buffers_trim(&buffers); assert(!buffers.allocated); containers_map_free(&subscribers.watches);

  s.buffers = &buffers; s.subscribers = &subscribers;
  s.memory_budget = sizeof(LittlebearClientSlab) + 8 * sizeof(LittlebearClient *);
  LittlebearClient *c = littlebear_connection_take(&s);
  assert(c);
  size_t used = littlebear_connection_memory(&s);
  s.memory_budget = used;
  LittlebearClient *others[7];
  for (size_t i = 0; i < 7; ++i) assert((others[i] = littlebear_connection_take(&s)));
  assert(!littlebear_connection_take(&s)); /* no budget for timer growth */
  littlebear_connection_release(&s, c);
  for (size_t i = 0; i < 7; ++i) littlebear_connection_release(&s, others[i]);
  littlebear_connections_destroy(&s);
  littlebear_buffers_trim(&buffers); assert(!buffers.allocated); containers_map_free(&subscribers.watches);
}
static void subscriptions(void) {
  LittlebearBufferPool buffers = CT_ZERO;
  LittlebearSubscribers subscribers = CT_ZERO;
  LittlebearConnections s = CT_ZERO;
  s.buffers = &buffers; s.subscribers = &subscribers;
  subscribers.context = &s;
  subscribers.reserve = littlebear_connection_delivery_reserve;
  subscribers.wake = littlebear_connection_delivery_wake;
  LittlebearChannel channels[3] = CT_ZERO;
  LittlebearNamespace a = {11, 22}, collision = {11, 33};
  s.memory_budget = 32 * 1024 * 1024;
  LittlebearClient *c = littlebear_connection_take(&s), *d = littlebear_connection_take(&s);
  assert(c && d);
  for (size_t i = 0; i < 3; ++i) {
    channels[i].id = (uint32_t)i + 100;
    memcpy(channels[i].name, i == 2 ? &collision : &a, 16);
    assert(littlebear_subscription_add(s.subscribers, i == 1 ? &d->peer : &c->peer, &channels[i]));
    littlebear_subscription_clean(channels[i].subscription);
  }
  littlebear_queue_remove(c); littlebear_queue_remove(d);
  assert(s.subscribers->watch_count == 2);
  littlebear_subscribers_changed(s.subscribers, a, NULL);
  littlebear_subscribers_changed(s.subscribers, a, NULL); /* coalesced dirty entries and runnable clients */
  assert(s.ready.head && s.ready.head->queue_next && !s.ready.head->queue_next->queue_next);
  assert(c->peer.dirty_head == channels[0].subscription && !c->peer.dirty_head->dirty_next);
  assert(d->peer.dirty_head == channels[1].subscription && !d->peer.dirty_head->dirty_next);
  assert(!channels[2].subscription->dirty);
  LittlebearChannel moved = channels[0];
  memset(&channels[0], 0, sizeof(channels[0]));
  assert(moved.subscription->channel_id == 100); /* no pointer into movable array */
  littlebear_subscription_remove(s.subscribers, moved.subscription);
  littlebear_subscription_remove(s.subscribers, channels[1].subscription);
  assert(s.subscribers->watch_count == 1 && !c->peer.dirty_head && !d->peer.dirty_head);
  littlebear_subscribers_changed(s.subscribers, collision, NULL);
  assert(c->peer.dirty_head == channels[2].subscription);
  littlebear_subscription_remove(s.subscribers, channels[2].subscription);
  assert(!s.subscribers->watches.size && !s.subscribers->watch_count && !s.subscribers->subscription_count);
  littlebear_connection_release(&s, c); littlebear_connection_release(&s, d);
  littlebear_connections_destroy(&s);
  littlebear_buffers_trim(&buffers); assert(!buffers.allocated); containers_map_free(&subscribers.watches);
}
static void task_yield_and_unlock(void) {
  char path[] = "/tmp/littlebear-connections-XXXXXX";
  int fd = mkstemp(path);
  lb_test_cache service = CT_ZERO;
  LittlebearBufferPool buffers = CT_ZERO;
  LittlebearSubscribers subscribers = CT_ZERO;
  LittlebearConnections s = CT_ZERO;
  s.buffers = &buffers; s.subscribers = &subscribers;
  subscribers.context = &s;
  subscribers.reserve = littlebear_connection_delivery_reserve;
  subscribers.wake = littlebear_connection_delivery_wake;
  LittlebearTask task = CT_ZERO;
  LittlebearBuffer payload = CT_ZERO;
  LittlebearChannel ch = CT_ZERO;
  LittlebearNamespace ns = {17, 23};
  assert(fd >= 0);
  close(fd);
  assert(lb_test_cache_create(&service, path, 5, 1024 * 1024).code == lb_error_ok);
  unlink(path);
  s.memory_budget = 16 * 1024 * 1024;
  service.changed = test_subscribers_changed;
  service.changed_context = s.subscribers;
  LittlebearClient *c = littlebear_connection_take(&s);
  assert(c);
  memcpy(ch.name, &ns, 16);
  ch.id = 7;
  /* The publication path resolves subscriptions through the channel index. */
  c->peer.channels = &ch;
  c->peer.channel_count = 1;
  assert(containers_map_put(&c->peer.channel_index, ch.id, 0));
  assert(littlebear_subscription_add(s.subscribers, &c->peer, &ch));
  littlebear_subscription_clean(ch.subscription);
  littlebear_queue_remove(c);
  littlebear_u32(&payload, 193);
  for (uint64_t i = 0; i < 193; ++i) {
    littlebear_u64(&payload, i);
    littlebear_u8(&payload, 0); /* synchronous deletion of absent records */
  }
  assert(lb_test_task_prepare(&task, 3, ns, true, 5, 0, littlebear_buffer_bytes(&payload)));
  lb_test_task_step_budget(&task, &service, 64);
  assert(lb_test_write_batch(&task)->position == 64 && lb_test_write_locked(&task) && task.phase != lb_task_done);
  assert(!c->peer.dirty_head && !c->queue);
  lb_test_task_dispose(&task, &service); /* aborted write unlock must wake its subscribers */
  assert(c->peer.dirty_head == ch.subscription && c->queue == &s.ready);
  littlebear_subscription_clean(ch.subscription);
  littlebear_queue_remove(c);
  assert(lb_test_task_prepare(&task, 3, ns, true, 5,
                      lb_test_cache_revision(&service, ns), littlebear_buffer_bytes(&payload)));
  for (size_t i = 1; i <= 3; ++i) {
    lb_test_task_step_budget(&task, &service, 64);
    assert(lb_test_write_batch(&task)->position == i * 64 && lb_test_write_locked(&task) && !c->peer.dirty_head);
  }
  lb_test_task_step_budget(&task, &service, 64);
  assert(task.phase == lb_task_done && !lb_test_write_locked(&task) && c->peer.dirty_head);
  lb_test_task_dispose(&task, &service);
  littlebear_buffer_free(&payload);
  littlebear_subscription_remove(s.subscribers, ch.subscription);
  containers_map_free(&c->peer.channel_index);
  c->peer.channels = NULL;
  c->peer.channel_count = 0;
  littlebear_connection_release(&s, c);
  littlebear_connections_destroy(&s);
  littlebear_buffers_trim(&buffers); assert(!buffers.allocated); containers_map_free(&subscribers.watches);
  lb_test_cache_destroy(&service);
}
static void capacity_fifo(void) {
  LittlebearBufferPool buffers = CT_ZERO;
  LittlebearSubscribers subscribers = CT_ZERO;
  LittlebearConnections s = CT_ZERO;
  s.buffers = &buffers; s.subscribers = &subscribers;
  subscribers.context = &s;
  subscribers.reserve = littlebear_connection_delivery_reserve;
  subscribers.wake = littlebear_connection_delivery_wake;
  LittlebearStore store = CT_ZERO;
  s.memory_budget = 16 * 1024 * 1024;
  LittlebearClient *a = littlebear_connection_take(&s), *b = littlebear_connection_take(&s), *fresh = littlebear_connection_take(&s);
  assert(a && b && fresh);
  store.pending_limit = store.pending_count = 1;
  littlebear_storage_wait_push(&s, a);
  littlebear_storage_wait_push(&s, b);
  littlebear_storage_wait_push(&s, a); /* idempotent */
  littlebear_queue_push(&s.ready, b); /* unrelated notification preserves FIFO position */
  assert(littlebear_connection_next(&s, &store) == b && b->storage_queued);
  littlebear_queue_push(&s.ready, fresh);
  store.pending_count = 0;
  assert(littlebear_connection_next(&s, &store) == a);
  store.pending_count = 1; /* oldest waiter consumes the only slot */
  assert(littlebear_connection_next(&s, &store) == fresh);
  assert(!littlebear_connection_next(&s, &store)); /* no runnable busy polling */
  littlebear_queue_push(&s.ready, b); /* timeout/close can run despite full storage */
  assert(littlebear_connection_next(&s, &store) == b);
  littlebear_storage_wait_remove(&s, b);
  assert(!s.storage_head && !s.storage_tail && !s.storage_wait_count);
  littlebear_storage_wait_push(&s, a);
  littlebear_storage_wait_push(&s, b);
  littlebear_storage_wait_push(&s, fresh);
  littlebear_connection_release(&s, b); /* cancellation in the middle */
  assert(s.storage_head == a && a->storage_next == fresh && fresh->storage_prev == a);
  littlebear_connection_release(&s, a);
  littlebear_connection_release(&s, fresh);
  assert(!s.storage_wait_count);
  littlebear_connections_destroy(&s);
  littlebear_buffers_trim(&buffers); assert(!buffers.allocated); containers_map_free(&subscribers.watches);
}
static LittlebearBuffer write_payload(void) {
  LittlebearBuffer payload = CT_ZERO;
  littlebear_u32(&payload, 2);
  for (uint64_t id = 1; id <= 2; ++id) {
    LittlebearBuffer hashed = CT_ZERO, value = CT_ZERO;
    littlebear_u64(&hashed, id);
    littlebear_append(&hashed, "test", 4);
    littlebear_u64(&value, XXH64(hashed.data, hashed.size, 0));
    littlebear_append(&value, "test", 4);
    littlebear_u64(&payload, id);
    littlebear_u8(&payload, 1);
    littlebear_blob(&payload, littlebear_buffer_bytes(&value));
    littlebear_buffer_free(&hashed);
    littlebear_buffer_free(&value);
  }
  return payload;
}
static void capacity_resume(void) {
  char path[] = "/tmp/littlebear-capacity-XXXXXX";
  int fd = mkstemp(path);
  lb_test_cache service = CT_ZERO;
  LittlebearTask writer = CT_ZERO, reader = CT_ZERO, other = CT_ZERO;
  LittlebearStoreRequest blocker = CT_ZERO, conflict = CT_ZERO;
  LittlebearNamespace a = {41, 1}, b = {42, 1};
  LittlebearBuffer payload = write_payload(), ids = CT_ZERO, reply = CT_ZERO;
  char read_buffer[64];
  assert(fd >= 0);
  close(fd);
  assert(lb_test_cache_create(&service, path, 5, 1024 * 1024).code == lb_error_ok);
  unlink(path);
  service.cache.pending_limit = 1;
  assert(littlebear_store_create_namespace(&service.cache, a).code == lb_error_ok);
  assert(littlebear_store_prepare_write(&service.cache, &blocker, a, 1, "block", 5, 0).code == lb_error_ok);
  assert(littlebear_store_prepare_read(&service.cache, &conflict, a, 1, read_buffer, 64).code == lb_error_busy);
  assert(lb_test_task_prepare(&writer, 3, b, true, 5, 0, littlebear_buffer_bytes(&payload)));
  lb_test_task_step(&writer, &service);
  assert(writer.waiting_capacity && lb_test_write_locked(&writer) && lb_test_write_batch(&writer)->position == 0 && !writer.pending.first.owner);
  assert(writer.phase == lb_task_active && !writer.reply.size && service.cache.pending_count == 1);
  uint64_t version = writer.version;
  assert(littlebear_store_cancel(&blocker).code == lb_error_cancelled);
  lb_test_task_step(&writer, &service);
  assert(!writer.waiting_capacity && writer.pending.first.owner && writer.version == version);
  assert(lb_test_perform(&writer.pending.first).code == lb_error_ok);
  /* Exhaust capacity between records: resume must not skip/reapply record 1. */
  assert(littlebear_store_prepare_write(&service.cache, &blocker, a, 1, "block", 5, 0).code == lb_error_ok);
  lb_test_task_step(&writer, &service);
  assert(writer.waiting_capacity && lb_test_write_batch(&writer)->position == 1 && lb_test_write_locked(&writer) && !writer.reply.size);
  assert(littlebear_store_cancel(&blocker).code == lb_error_cancelled);
  lb_test_task_step(&writer, &service);
  assert(writer.pending.first.owner && writer.pending.first.key == 2);
  assert(lb_test_perform(&writer.pending.first).code == lb_error_ok);
  lb_test_task_step(&writer, &service);
  assert(writer.phase == lb_task_done && !lb_test_write_locked(&writer) && writer.reply.data[0] == 0);
  lb_test_task_dispose(&writer, &service);
  assert(littlebear_index_summary(littlebear_directory_get(&service.cache.namespaces, b),
                          (ContainersRange){0, 0, false}).count == 2);

  littlebear_u32(&ids, 2); littlebear_u64(&ids, 1); littlebear_u64(&ids, 2);
  assert(littlebear_store_prepare_write(&service.cache, &blocker, a, 1, "block", 5, 0).code == lb_error_ok);
  assert(lb_test_task_prepare(&reader, 2, b, false, 5, version, littlebear_buffer_bytes(&ids)));
  lb_test_task_step(&reader, &service);
  assert(reader.waiting_capacity && reader.phase == lb_task_active && ((LittlebearFetchRecordsState *)reader.state)->position == 0);
  /* A different writer changes the namespace while the read is parked. */
  assert(lb_test_task_prepare(&other, 3, b, true, 5, version, littlebear_buffer_bytes(&payload)));
  lb_test_task_step(&other, &service);
  assert(other.waiting_capacity && lb_test_write_locked(&other));
  assert(littlebear_store_cancel(&blocker).code == lb_error_cancelled);
  lb_test_task_step(&reader, &service);
  assert(reader.phase == lb_task_done && reader.reply.data[0] == 1 && !reader.pending.first.owner);
  lb_test_task_dispose(&reader, &service);
  lb_test_task_dispose(&other, &service); /* disconnect while waiting releases the namespace lock */
  assert(!lb_test_cache_writing(&service, b) && !service.cache.pending_count);

  /* The synchronous API cannot wait on an externally owned request. */
  assert(littlebear_store_prepare_write(&service.cache, &blocker, a, 1, "block", 5, 0).code == lb_error_ok);
  assert(lb_test_handle(&service, 3, b, true, 5, lb_test_cache_revision(&service, b),
                   littlebear_buffer_bytes(&payload), &reply));
  assert(reply.data[0] == 1 && !lb_test_cache_writing(&service, b));
  assert(littlebear_store_cancel(&blocker).code == lb_error_cancelled);
  littlebear_buffer_free(&reply); littlebear_buffer_free(&ids); littlebear_buffer_free(&payload);
  lb_test_cache_destroy(&service);
}
static bool check_trailer(LittlebearAuth *auth, LittlebearBytes key, LittlebearBytes binding, LittlebearBytes packet) {
  LittlebearRequest request = CT_ZERO;
  request.op = lb_op_stream_record_changes;
  request.public_key = key;
  LittlebearReader reader = {packet, false};
  return littlebear_read_owner_proof(&reader, packet, binding, &request) && littlebear_auth_verify(auth, &request);
}
static void owner_sessions(void) {
  uint8_t pk[crypto_sign_PUBLICKEYBYTES], sk[crypto_sign_SECRETKEYBYTES], sig[crypto_sign_BYTES];
  uint8_t exporter[LB_BINDING_BYTES], other[LB_BINDING_BYTES];
  assert(littlebear_auth_initialize() && !crypto_sign_keypair(pk, sk));
  randombytes_buf(exporter, sizeof exporter);
  randombytes_buf(other, sizeof other);
  LittlebearBytes key = littlebear_bytes_make(pk, sizeof pk), binding = littlebear_bytes_make(exporter, sizeof exporter);
  LittlebearBytes plain = CT_ZERO;
  LittlebearAuth owner = CT_ZERO, sibling = CT_ZERO;
  littlebear_auth_challenge(&owner);
  littlebear_auth_challenge(&sibling);
  LittlebearBuffer start = CT_ZERO, next = CT_ZERO;
  littlebear_u64(&next, 1);
  littlebear_u64(&start, 0);
  littlebear_append(&start, exporter, sizeof exporter);
  littlebear_append(&start, owner.challenge, sizeof owner.challenge);
  assert(!crypto_sign_detached(sig, NULL, start.data, start.size, sk));
  sodium_memzero(sk, sizeof sk);
  littlebear_append(&start, sig, sizeof sig);
  LittlebearBytes proof = littlebear_buffer_bytes(&start);
  assert(!check_trailer(&owner, key, binding, littlebear_buffer_bytes(&next)));
  assert(!check_trailer(&owner, key, littlebear_bytes_make(other, sizeof other), proof));
  assert(!check_trailer(&owner, key, plain, proof));
  assert(!check_trailer(&sibling, key, binding, proof));
  start.data[start.size - 1] ^= 1;
  assert(!check_trailer(&owner, key, binding, proof));
  start.data[start.size - 1] ^= 1;
  assert(check_trailer(&owner, key, binding, proof));
  assert(!check_trailer(&owner, key, binding, proof));
  assert(!check_trailer(&sibling, key, binding, littlebear_buffer_bytes(&next)));
  assert(!check_trailer(&owner, key, plain, littlebear_buffer_bytes(&next)));
  next.data[7] = 2;
  assert(!check_trailer(&owner, key, binding, littlebear_buffer_bytes(&next)));
  next.data[7] = 1;
  littlebear_u8(&next, 0);
  assert(!check_trailer(&owner, key, binding, littlebear_buffer_bytes(&next)));
  --next.size;
  assert(check_trailer(&owner, key, binding, littlebear_buffer_bytes(&next)));
  assert(!check_trailer(&owner, key, binding, littlebear_buffer_bytes(&next)));
  littlebear_auth_challenge(&owner);
  assert(!check_trailer(&owner, key, binding, proof));
  assert(!check_trailer(&owner, key, binding, littlebear_buffer_bytes(&next)));
  littlebear_buffer_free(&next);
  littlebear_buffer_free(&start);
}
int main(void) {
  owner_sessions();
  pool_and_timers();
  buffers_and_budget();
  subscriptions();
  task_yield_and_unlock();
  capacity_fifo();
  capacity_resume();
  puts("PASS: stable connection slabs, reuse, deduplicated queues, 10,000 timer mutations, pooled buffers/budget, targeted subscriptions and bounded tasks with abort/completion wakeups");
  return 0;
}
