#ifndef LITTLEBEAR_OP_9_PRESENCE_H
#define LITTLEBEAR_OP_9_PRESENCE_H
#include "littlebear_models.h"
#include "littlebear_owner_authorization.h"
#include "littlebear_subscriber_delivery.h"
#include "littlebear_request_lifetime.h"

/* One complete image of transient published facts on this channel.
 * Authorize as for durable writes. Presence creates no directory entry
 * and never advances the record revision. */
static inline bool littlebear_presence_begin(LittlebearTask *t, LittlebearChannel *ch, const LittlebearRequest *request,
                                     LittlebearSubscribers *subscribers) {
  if (!ch || request->payload.size < 4 || request->payload.size > 65536 ||
      !littlebear_auth_verify(&ch->auth, request)) return false;
  littlebear_subscribers_presence(subscribers, littlebear_name(ch->name), request->payload);
  LittlebearBuffer empty = CT_ZERO;
  littlebear_task_ready(t, &empty);
  t->operation = lb_op_presence;
  t->reply_kind = lb_reply_silent;
  return true;
}
#endif
