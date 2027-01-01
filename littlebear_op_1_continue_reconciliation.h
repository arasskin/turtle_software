#ifndef LITTLEBEAR_OP_1_CONTINUE_RECONCILIATION_H
#define LITTLEBEAR_OP_1_CONTINUE_RECONCILIATION_H
#include "littlebear_models.h"
#include "littlebear_namespaces.h"
#include "littlebear_exchange.h"
#include "littlebear_index_sync.h"
#include "littlebear_owner_authorization.h"
#include "littlebear_request_lifetime.h"
#include "littlebear_subscriber_delivery.h"
/* Operation 1: compare fingerprints; issue an owner challenge only on a
 * differing exchange, preserving the equal-state optimization. */
static inline void littlebear_continue_reconciliation_reject(LittlebearTask *t) {
  if (!littlebear_task_stop(t, lb_abort_reject)) return;
  littlebear_reply_rejected(&t->reply);
  t->phase = lb_task_done;
}
static inline bool littlebear_continue_reconciliation_restart_reply(LittlebearTask *t, const LittlebearDirectory *namespaces, uint64_t epoch) {
  LittlebearNamespaceEntry *entry = littlebear_directory_entry(namespaces, t->ns);
  bool busy = entry && entry->writing;
  littlebear_reply_header(&t->reply, entry ? lb_status_retry : lb_status_absent, epoch,
                  entry ? entry->revision : 0);
  if (entry && !busy && !littlebear_exchange_begin(littlebear_index_source(&entry->value), &t->reply)) return false;
  return !t->reply.failed;
}
static inline void littlebear_continue_reconciliation_restart(LittlebearTask *t, const LittlebearDirectory *namespaces, uint64_t epoch) {
  if (!littlebear_task_stop(t, lb_abort_restart)) return;
  if (!littlebear_continue_reconciliation_restart_reply(t, namespaces, epoch)) { littlebear_continue_reconciliation_reject(t); return; }
  t->phase = lb_task_done;
}
static inline void littlebear_continue_reconciliation_resume(LittlebearTask *t, LittlebearDirectory *namespaces, uint64_t epoch, size_t budget) {
  if (t->phase == lb_task_done) return;
  if (t->abort_status == lb_abort_reject) { littlebear_continue_reconciliation_reject(t); return; }
  if (t->abort_status == lb_abort_restart) { littlebear_continue_reconciliation_restart(t, namespaces, epoch); return; }
  t->waiting_capacity = false;
  (void)budget;
  uint64_t version = littlebear_namespace_revision(namespaces, t->ns);
  if (littlebear_namespace_writing(namespaces, t->ns)) {
    littlebear_reply_header(&t->reply, lb_status_retry, epoch, version);
    t->phase = lb_task_done;
    return;
  }
  if (t->epoch != epoch || t->version != version) { littlebear_continue_reconciliation_restart(t, namespaces, epoch); return; }
  LittlebearBuffer compared = CT_ZERO;
  LittlebearIndex empty = CT_ZERO;
  LittlebearIndex *tree = littlebear_directory_get(namespaces, t->ns);
  littlebear_reply_header(&t->reply, lb_status_ok, epoch, version);
  if (!littlebear_exchange_receive(littlebear_index_source(tree ? tree : &empty), littlebear_buffer_bytes(&t->payload),
                           &compared) || !littlebear_append(&t->reply, compared.data, compared.size))
    littlebear_continue_reconciliation_reject(t);
  else t->phase = lb_task_done;
  littlebear_buffer_free(&compared);
}
static inline bool littlebear_continue_reconciliation_begin(LittlebearTask *t, LittlebearChannel *ch, const LittlebearRequest *request) {
  if (!ch) return false;
  bool ok = littlebear_task_prepare(t, lb_op_continue_reconciliation, littlebear_name(ch->name),
                            request->epoch, request->revision, request->payload);
  return ok;
}
static inline bool littlebear_continue_reconciliation_finish(LittlebearTask *t, LittlebearChannel *ch, LittlebearSubscribers *subscribers) {
  LittlebearAuth *auth = ch ? &ch->auth : NULL;
  if (!littlebear_reply_valid(&t->reply)) return false;
  if (t->reply.data[0] == lb_status_ok && auth && auth->pushing && !auth->issued &&
      !littlebear_exchange_equal(littlebear_buffer_bytes(&t->payload), littlebear_bytes_make(t->reply.data + 17, t->reply.size - 17))) {
    if (!littlebear_buffer_reserve(&t->reply, t->reply.size + 32)) littlebear_continue_reconciliation_reject(t);
    else {
      littlebear_auth_challenge(auth);
      memmove(t->reply.data + 49, t->reply.data + 17, t->reply.size - 17);
      memcpy(t->reply.data + 17, auth->challenge, 32);
      t->reply.size += 32;
      t->reply.data[0] |= LB_CHALLENGE_FLAG;
    }
  }
  if (!littlebear_reply_valid(&t->reply)) return false;
  uint8_t status = t->reply.data[0] & 0x7f;
  if (status == lb_status_absent || (status == lb_status_retry && t->reply.size > 17))
    littlebear_subscription_reset_revision(subscribers, ch,
                                littlebear_integer(littlebear_bytes_make(t->reply.data + 9, 8)));
  return true;
}
#endif
