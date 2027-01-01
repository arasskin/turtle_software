#define _POSIX_C_SOURCE 200809L
#include "../../littlebear_client_connections.h"
#include "../../littlebear_op_9_presence.h"
#include "../../littlebear_op_0_begin_owner_sync.h"
#include <stdio.h>

static LittlebearClient *peer(LittlebearConnections *s, LittlebearNamespace ns) {
  LittlebearClient *c = littlebear_connection_take(s);
  assert(c);
  c->fd = 1; /* Ownership tests do not submit real socket operations. */
  c->peer.channels = calloc(1, sizeof(LittlebearChannel));
  assert(c->peer.channels);
  c->peer.channel_capacity = c->peer.channel_count = 1;
  LittlebearChannel *ch = c->peer.channels;
  ch->id = 9;
  ch->known = ch->optimistic = ch->subscribed = true;
  memcpy(ch->name, &ns, 16);
  assert(containers_map_put(&c->peer.channel_index, ch->id, 0));
  assert(littlebear_subscription_add(s->subscribers, &c->peer, ch));
  littlebear_subscription_clean(ch->subscription);
  littlebear_queue_remove(c);
  littlebear_connection_account(s, c);
  return c;
}
static void drop(LittlebearConnections *s, LittlebearClient *c) {
  littlebear_subscription_remove(s->subscribers, c->peer.channels[0].subscription);
  littlebear_output_update_release(s->subscribers, &c->peer);
  free(c->peer.channels);
  containers_map_free(&c->peer.channel_index);
  littlebear_connection_release(s, c);
}
static void deliver(LittlebearConnections *s, LittlebearClient *c, uint64_t revision) {
  LittlebearSubscription *sub = c->peer.channels[0].subscription;
  assert(sub->head && !sub->resync);
  littlebear_delivery_start(s->subscribers, sub, c->peer.channels);
  assert(c->peer.channels[0].announced == revision);
  assert(littlebear_client_output_size(c) == 12 + c->peer.output_update->size);
  littlebear_output_update_release(s->subscribers, &c->peer);
}
static void shared_lifetime(void) {
  LittlebearBufferPool buffers = CT_ZERO;
  LittlebearSubscribers subscribers = CT_ZERO;
  LittlebearConnections s = CT_ZERO;
  s.buffers = &buffers; s.subscribers = &subscribers;
  subscribers.context = &s;
  subscribers.reserve = littlebear_connection_delivery_reserve;
  subscribers.wake = littlebear_connection_delivery_wake;
  LittlebearNamespace ns = {1, 2};
  uint8_t records[100] = {0};
  s.memory_budget = 64 * 1024 * 1024;
  littlebear_subscribers_published(s.subscribers, ns, 0, 1, 5, 11, littlebear_bytes_make(records, sizeof(records)));
  assert(!s.subscribers->update_bytes); /* No subscribers means no retained history. */
  LittlebearClient *a = peer(&s, ns), *b = peer(&s, ns);
  LittlebearSubscription *as = a->peer.channels[0].subscription, *bs = b->peer.channels[0].subscription;
  as->presence_enabled = true;
  assert(littlebear_operation_signed(lb_op_presence));
  // Exercise the production handler with an established owner session.
  LittlebearChannel publisher = CT_ZERO;
  memcpy(publisher.name, &ns, sizeof ns);
  LittlebearTask task = CT_ZERO;
  LittlebearRequest request = CT_ZERO;
  request.op = lb_op_presence;
  request.payload = littlebear_bytes_make(records, sizeof records);
  request.session = true;
  request.sequence = 1;
  uint8_t key[LB_PUBLIC_KEY_BYTES] = {0};
  request.public_key = littlebear_bytes_make(key, sizeof key);
  assert(!littlebear_presence_begin(&task, &publisher, &request, &subscribers));
  assert(!as->presence);
  publisher.auth.issued = publisher.auth.authenticated = true;
  publisher.auth.sequence = 1;
  for (unsigned i = 0; i < 20; ++i) {
    records[0] = (uint8_t)i;
    assert(littlebear_presence_begin(&task, &publisher, &request, &subscribers));
    assert(task.reply_kind == lb_reply_silent && task.operation == lb_op_presence);
    littlebear_task_dispose(&task);
    ++request.sequence;
    assert(as->presence && !bs->presence && as->presence->refs==1);
    assert(subscribers.update_bytes==sizeof(LittlebearSharedUpdate)+17+sizeof(records));
  }
  LittlebearBuffer reply = CT_ZERO;
  uint32_t id = 0;
  assert(littlebear_subscriber_next(&subscribers, &a->peer, NULL, 0, &reply, &id));
  assert(a->peer.output_update->data[0]==lb_status_presence && a->peer.output_update->data[17]==19);
  assert(!as->presence && !a->peer.channels[0].announced);
  littlebear_output_update_release(&subscribers,&a->peer);
  assert(!a->peer.delivery_bytes && !subscribers.update_bytes);
  littlebear_subscription_clean(as);
  records[0] = 0;
  littlebear_subscribers_published(s.subscribers, ns, 0, 1, 5, 11, littlebear_bytes_make(records, sizeof(records)));
  LittlebearSharedUpdate *first = as->head->update;
  assert(first == bs->head->update && first->refs == 2);
  assert(s.subscribers->update_bytes == sizeof(*first) + 25 + sizeof(records));
  assert(s.subscribers->delivery_count == 2);
  littlebear_subscribers_published(s.subscribers, ns, 1, 2, 5, 22, littlebear_bytes_make(records, sizeof(records)));
  assert(as->head->next && bs->head->next && as->tail->update == bs->tail->update);
  littlebear_subscribers_changed(s.subscribers, ns, NULL); /* Notifications do not replace queued data. */
  littlebear_delivery_start(s.subscribers, as, a->peer.channels);
  assert(a->peer.output_update == first && first->refs == 2);
  /* Detaching a channel cannot free the body's outstanding socket reference. */
  littlebear_subscription_remove(s.subscribers, as);
  a->peer.channels[0].subscription = NULL;
  assert(first->refs == 2 && a->peer.output_update->data[0] == 5);
  deliver(&s, b, 1);
  assert(first->refs == 1);
  deliver(&s, b, 2);
  assert(s.subscribers->update_bytes == sizeof(*first) + first->size);
  littlebear_output_update_release(s.subscribers, &a->peer);
  assert(!s.subscribers->update_bytes && !s.subscribers->delivery_count);
  drop(&s, a); drop(&s, b);
  littlebear_connections_destroy(&s);
  littlebear_buffers_trim(&buffers); assert(!buffers.allocated); containers_map_free(&subscribers.watches);
}
static void namespaces_over_eight_mib(void) {
  LittlebearBufferPool buffers = CT_ZERO;
  LittlebearSubscribers subscribers = CT_ZERO;
  LittlebearConnections s = CT_ZERO;
  s.buffers = &buffers; s.subscribers = &subscribers;
  subscribers.context = &s;
  subscribers.reserve = littlebear_connection_delivery_reserve;
  subscribers.wake = littlebear_connection_delivery_wake;
  LittlebearClient *peers[600];
  uint8_t records[16384] = {0};
  s.memory_budget = 64 * 1024 * 1024;
  for (size_t i = 0; i < 600; ++i) {
    LittlebearNamespace ns = {i + 1, 99};
    peers[i] = peer(&s, ns);
    littlebear_subscribers_published(s.subscribers, ns, 0, 1, 5, i, littlebear_bytes_make(records, sizeof(records)));
  }
  assert(s.subscribers->update_bytes > 8 * 1024 * 1024);
  for (size_t i = 0; i < 600; ++i) {
    assert(!peers[i]->peer.channels[0].subscription->resync);
    deliver(&s, peers[i], 1);
    drop(&s, peers[i]);
  }
  assert(!s.subscribers->update_bytes && !s.subscribers->delivery_count);
  littlebear_connections_destroy(&s);
  littlebear_buffers_trim(&buffers); assert(!buffers.allocated); containers_map_free(&subscribers.watches);
}
static void slow_peer(void) {
  LittlebearBufferPool buffers = CT_ZERO;
  LittlebearSubscribers subscribers = CT_ZERO;
  LittlebearConnections s = CT_ZERO;
  s.buffers = &buffers; s.subscribers = &subscribers;
  subscribers.context = &s;
  subscribers.reserve = littlebear_connection_delivery_reserve;
  subscribers.wake = littlebear_connection_delivery_wake;
  LittlebearNamespace ns = {44, 55};
  uint8_t records[65536] = {0};
  s.memory_budget = 64 * 1024 * 1024;
  LittlebearClient *fast = peer(&s, ns), *slow = peer(&s, ns);
  LittlebearSubscription *ss = slow->peer.channels[0].subscription;
  littlebear_subscribers_published(s.subscribers, ns, 0, 1, 5, 1, littlebear_bytes_make(records, sizeof(records)));
  littlebear_delivery_start(s.subscribers, ss, slow->peer.channels);
  LittlebearSharedUpdate *in_flight = slow->peer.output_update;
  deliver(&s, fast, 1);
  uint64_t revision = 1;
  while (!ss->resync) {
    assert(++revision < 400);
    littlebear_subscribers_published(s.subscribers, ns, revision - 1, revision, 5, revision,
                          littlebear_bytes_make(records, sizeof(records)));
    deliver(&s, fast, revision);
    assert(!fast->peer.delivery_bytes && slow->peer.delivery_bytes <= LB_DELIVERY_LIMIT);
  }
  assert(!ss->head && !ss->tail && slow->peer.output_update == in_flight);
  assert(in_flight->refs == 1 && s.subscribers->update_bytes == sizeof(*in_flight) + in_flight->size);
  /* Bytes already submitted survive overflow; after they complete and a fresh
   * opening establishes the base, normal delta delivery can resume. */
  littlebear_output_update_release(s.subscribers, &slow->peer);
  slow->peer.channels[0].announced = revision;
  ss->resync = false;
  littlebear_subscribers_published(s.subscribers, ns, revision, revision + 1, 5, revision + 1,
                        littlebear_bytes_make(records, sizeof(records)));
  deliver(&s, fast, revision + 1);
  deliver(&s, slow, revision + 1);
  assert(!s.subscribers->update_bytes && !s.subscribers->delivery_count);
  drop(&s, fast); drop(&s, slow);
  littlebear_connections_destroy(&s);
  littlebear_buffers_trim(&buffers); assert(!buffers.allocated); containers_map_free(&subscribers.watches);
}
static void pressure_and_gap(void) {
  LittlebearBufferPool buffers = CT_ZERO;
  LittlebearSubscribers subscribers = CT_ZERO;
  LittlebearConnections s = CT_ZERO;
  s.buffers = &buffers; s.subscribers = &subscribers;
  subscribers.context = &s;
  subscribers.reserve = littlebear_connection_delivery_reserve;
  subscribers.wake = littlebear_connection_delivery_wake;
  LittlebearNamespace x = {77, 88}, y = {88, 99};
  uint8_t records[1024] = {0};
  s.memory_budget = 64 * 1024 * 1024;
  LittlebearClient *a = peer(&s, x), *b = peer(&s, y);
  LittlebearSubscription *as = a->peer.channels[0].subscription, *bs = b->peer.channels[0].subscription;
  littlebear_subscribers_published(s.subscribers, x, 0, 1, 5, 1, littlebear_bytes_make(records, sizeof(records)));
  LittlebearSharedUpdate *saved = as->head->update;
  s.memory_budget = littlebear_connection_memory(&s);
  littlebear_subscribers_published(s.subscribers, y, 0, 1, 5, 1, littlebear_bytes_make(records, sizeof(records)));
  assert(bs->resync && !bs->head);
  assert(as->head->update == saved && !as->resync); /* No global purge. */
  s.memory_budget = 64 * 1024 * 1024;
  /* An aborted or otherwise missing revision breaks only this chain. */
  littlebear_subscribers_published(s.subscribers, x, 2, 3, 5, 3, littlebear_bytes_make(records, sizeof(records)));
  assert(as->resync && !as->head && !s.subscribers->update_bytes);
  drop(&s, a); drop(&s, b);
  littlebear_connections_destroy(&s);
  littlebear_buffers_trim(&buffers); assert(!buffers.allocated); containers_map_free(&subscribers.watches);
}
static void equal_owner_opening(void) {
  for (unsigned presence = 0; presence <= 1; ++presence) {
    LittlebearChannel ch = CT_ZERO;
    LittlebearTask task = CT_ZERO;
    LittlebearRequest open = CT_ZERO;
    open.revision = presence ? UINT64_MAX : 0;
    assert(littlebear_begin_owner_sync_begin(&task, &ch, &open));
    littlebear_reply_header(&task.reply, lb_status_ok, 1, 4);
    assert(littlebear_append(&task.reply, "LBR\3", 4));
    task.phase = lb_task_done;
    assert(littlebear_begin_owner_sync_finish(&task, &ch, NULL));
    assert(ch.auth.issued == presence);
    assert(task.reply.size == 21 + presence * LB_CHALLENGE_BYTES);
    littlebear_task_dispose(&task);
  }
}

int main(void) {
  equal_owner_opening();
  shared_lifetime();
  namespaces_over_eight_mib();
  slow_peer();
  pressure_and_gap();
  puts("PASS: shared update ownership, ordered delivery, 600 namespaces, slow-peer isolation and bounded fallback");
  return 0;
}
