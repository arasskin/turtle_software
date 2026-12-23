#ifndef LB_OP_9_PRESENCE_H
#define LB_OP_9_PRESENCE_H
#include "models.h"
#include "owner_authorization.h"
#include "subscriber_delivery.h"
#include "request_lifetime.h"

/* Complete volatile image. Authorize on the same channel as durable writes.
 * Never enter the namespace directory or advance a record revision. */
static inline bool lb_presence_begin(lb_task *t, channel *ch, const lb_request *request,
                                     lb_subscribers *subscribers) {
  if (!ch || request->payload.size < 4 || request->payload.size > 65536 ||
      !lb_auth_verify(&ch->auth, request)) return false;
  subscribers_presence(subscribers, lb_name(ch->name), request->payload);
  lb_buffer empty = CT_ZERO;
  lb_task_ready(t, &empty);
  t->operation = lb_op_presence;
  t->reply_kind = lb_reply_silent;
  return true;
}
#endif
