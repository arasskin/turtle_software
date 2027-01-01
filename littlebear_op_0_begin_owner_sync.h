#ifndef LITTLEBEAR_OP_0_BEGIN_OWNER_SYNC_H
#define LITTLEBEAR_OP_0_BEGIN_OWNER_SYNC_H
#include "littlebear_models.h"
#include "littlebear_namespaces.h"
#include "littlebear_owner_authorization.h"
#include "littlebear_request_lifetime.h"
#include "littlebear_subscriber_delivery.h"
#include "littlebear_exchange.h"
#include "littlebear_index_sync.h"
/* Operation 0: begin a fresh owner sync with the first reconciliation packet.
 * The current server version anchors subsequent rounds; no prior version is required. */
static inline void littlebear_begin_owner_sync_reject(LittlebearTask *t) {
  if (!littlebear_task_stop(t, lb_abort_reject)) return;
  littlebear_reply_rejected(&t->reply);
  t->phase = lb_task_done;
}
static inline void littlebear_begin_owner_sync_resume(LittlebearTask *t, LittlebearDirectory *namespaces, uint64_t epoch, size_t budget) {
  if (t->phase == lb_task_done) return;
  if (t->abort_status == lb_abort_reject) { littlebear_begin_owner_sync_reject(t); return; }
  t->waiting_capacity = false;
  (void)budget;
  uint64_t version = littlebear_namespace_revision(namespaces, t->ns);
  bool absent = !littlebear_directory_entry(namespaces, t->ns);
  if (littlebear_namespace_writing(namespaces, t->ns)) {
    littlebear_reply_header(&t->reply, lb_status_retry, epoch, version);
  } else {
    LittlebearBuffer compared = CT_ZERO;
    LittlebearIndex empty = CT_ZERO;
    LittlebearIndex *tree = littlebear_directory_get(namespaces, t->ns);
    littlebear_reply_header(&t->reply, absent ? lb_status_absent : lb_status_ok, epoch, version);
    if (!littlebear_exchange_receive(littlebear_index_source(tree ? tree : &empty), littlebear_buffer_bytes(&t->payload),
                             &compared) || !littlebear_append(&t->reply, compared.data, compared.size)) {
      littlebear_buffer_free(&compared);
      littlebear_begin_owner_sync_reject(t);
      return;
    }
    littlebear_buffer_free(&compared);
  }
  t->phase = lb_task_done;
}
static inline bool littlebear_begin_owner_sync_begin(LittlebearTask *t, LittlebearChannel *ch, const LittlebearRequest *request) {
  if (!ch) return false;
  bool ok = littlebear_task_prepare(t, lb_op_begin_owner_sync, littlebear_name(ch->name),
                            request->epoch, request->revision, request->payload);
  return ok;
}
static inline bool littlebear_begin_owner_sync_finish(LittlebearTask *t, LittlebearChannel *ch, LittlebearSubscribers *subscribers) {
  if (!littlebear_reply_valid(&t->reply)) return false;
  uint8_t status = t->reply.data[0];
  if (status == lb_status_ok || status == lb_status_absent) {
    ch->needs_reconcile = false;
    memset(&ch->auth, 0, sizeof(ch->auth));
    ch->auth.pushing = true;
    bool needs_upload = status == lb_status_absent ||
        !littlebear_exchange_equal(littlebear_buffer_bytes(&t->payload), littlebear_bytes_make(t->reply.data + 17, t->reply.size - 17));
    // Owner presence can change even when all durable records match.
    bool wants_presence = !t->epoch && t->version == UINT64_MAX;
    if (needs_upload || wants_presence) {
      if (!littlebear_buffer_reserve(&t->reply, t->reply.size + 32)) littlebear_begin_owner_sync_reject(t);
      else {
        littlebear_auth_challenge(&ch->auth);
        memmove(t->reply.data + 49, t->reply.data + 17, t->reply.size - 17);
        memcpy(t->reply.data + 17, ch->auth.challenge, 32);
        t->reply.size += 32;
        t->reply.data[0] |= LB_CHALLENGE_FLAG;
      }
    }
  }
  if (!littlebear_reply_valid(&t->reply)) return false;
  if ((t->reply.data[0] & 0x7f) == lb_status_absent)
    littlebear_subscription_reset_revision(subscribers, ch,
                                littlebear_integer(littlebear_bytes_make(t->reply.data + 9, 8)));
  return true;
}
#endif
