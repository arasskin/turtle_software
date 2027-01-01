#ifndef LITTLEBEAR_OP_8_SUBSCRIBE_TO_RECORDS_H
#define LITTLEBEAR_OP_8_SUBSCRIBE_TO_RECORDS_H
#include "littlebear_namespace_channels.h"
#include "littlebear_models.h"
#include "littlebear_namespaces.h"
#include "littlebear_exchange.h"
#include "littlebear_index_sync.h"
#include "littlebear_subscriber_delivery.h"
#include "littlebear_request_lifetime.h"
/* Operation 8: subscribe with a one-byte delivery mode:
 * 0 = reconciliation notifications; 1 = record batches with reconciliation fallback; 2 also opts into presence. */
static inline bool littlebear_subscribe_to_records_begin(LittlebearTask *t, const LittlebearDirectory *namespaces, uint64_t epoch, LittlebearChannel *ch,
                                                        const LittlebearRequest *request) {
  LittlebearBuffer reply = CT_ZERO;
  if (request->payload.size != 1 || request->payload.data[0] > 2) return false;
  LittlebearNamespaceEntry *entry = littlebear_directory_entry(namespaces, littlebear_name(ch->name));
  bool busy = entry && entry->writing;
  littlebear_reply_header(&reply, busy ? lb_status_retry : entry ? lb_status_ok : lb_status_absent, epoch, entry ? entry->revision : 0);
  bool ok = !reply.failed;
  if (entry && !busy) ok = ok && littlebear_exchange_begin(littlebear_index_source(&entry->value), &reply);
  littlebear_task_ready(t, &reply);
  t->operation = lb_op_subscribe_to_records;
  return ok && littlebear_append(&t->payload, request->payload.data, request->payload.size);
}
static inline bool littlebear_subscribe_to_records_finish(LittlebearTask *t, LittlebearPeer *peer, LittlebearSubscribers *subscribers) {
  LittlebearChannel *ch = littlebear_namespace_channel(peer);
  if (!littlebear_reply_valid(&t->reply)) return false;
  /* A rejected mode must not advance the subscriber's announced revision. */
  if ((t->reply.data[0] & 0x7f) == lb_status_rejected) return true;
  ch->subscribed = true;
  ch->optimistic = t->payload.data[0] != 0;
  if (!littlebear_subscription_add(subscribers, peer, ch)) return false;
  ch->subscription->presence_enabled = t->payload.data[0] == 2;
  if (!ch->subscription->presence_enabled) littlebear_presence_clear(subscribers, ch->subscription);
  uint8_t status = t->reply.data[0] & 0x7f;
  if (status == lb_status_absent || (status == lb_status_ok && t->reply.size > 17))
    littlebear_subscription_reset_revision(subscribers, ch,
                                littlebear_integer(littlebear_bytes_make(t->reply.data + 9, 8)));
  return true;
}
#endif
