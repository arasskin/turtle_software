#ifndef LITTLEBEAR_OP_5_CLOSE_CHANNEL_H
#define LITTLEBEAR_OP_5_CLOSE_CHANNEL_H
#include "littlebear_namespace_channels.h"
#include "littlebear_models.h"
#include "littlebear_subscriber_delivery.h"
#include "littlebear_request_lifetime.h"
/* Operation 5: release the subscription and its namespace-bound channel. */
static inline bool littlebear_close_channel_begin(LittlebearTask *t,
                                         const LittlebearRequest *request) {
  LittlebearBuffer reply = CT_ZERO;
  littlebear_reply_header(&reply, lb_status_ok, request->epoch, request->revision);
  littlebear_task_ready(t, &reply);
  t->operation = lb_op_close_channel;
  return true;
}
static inline bool littlebear_close_channel_finish(LittlebearTask *t, LittlebearPeer *peer, LittlebearSubscribers *subscribers) {
  if (!littlebear_reply_valid(&t->reply)) return false;
  if ((t->reply.data[0] & 0x7f) == lb_status_ok) {
    LittlebearChannel *ch = littlebear_namespace_channel(peer);
    littlebear_subscription_remove(subscribers, ch->subscription);
    littlebear_namespace_channel_release(peer);
  }
  return true;
}
#endif
