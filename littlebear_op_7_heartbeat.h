#ifndef LITTLEBEAR_OP_7_HEARTBEAT_H
#define LITTLEBEAR_OP_7_HEARTBEAT_H
#include "littlebear_models.h"
#include "littlebear_codec.h"
#include "littlebear_request_lifetime.h"
/* Operation 7 is connection-scoped: no channel, namespace or owner checks. */
static inline bool littlebear_heartbeat_begin(LittlebearTask *t) {
  LittlebearBuffer reply = CT_ZERO;
  littlebear_reply_header(&reply, lb_status_ok, 0, 0);
  littlebear_task_ready(t, &reply);
  t->operation = lb_op_heartbeat;
  return true;
}
static inline bool littlebear_heartbeat_finish(LittlebearTask *t) {
  return littlebear_reply_valid(&t->reply);
}
#endif
