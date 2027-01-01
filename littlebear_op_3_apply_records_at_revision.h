#ifndef LITTLEBEAR_OP_3_APPLY_RECORDS_AT_REVISION_H
#define LITTLEBEAR_OP_3_APPLY_RECORDS_AT_REVISION_H
#include "littlebear_owner_authorization.h"
#include "littlebear_models.h"
#include "littlebear_namespaces.h"
#include "littlebear_exchange.h"
#include "littlebear_index_sync.h"
#include "littlebear_write_record_batch.h"
#include "littlebear_record_batch_codec.h"
#include "littlebear_request_lifetime.h"
#include "littlebear_subscriber_delivery.h"
/* Operation 3: authorize once, require the supplied revision, apply the batch,
 * publish only after unlock, and acknowledge completion. */
typedef struct LittlebearApplyRecordsAtRevisionState {
  LittlebearRecordBatch batch;
  bool writable, locked, succeeded;
  uint64_t before;
  size_t write_limit;
} LittlebearApplyRecordsAtRevisionState;
static inline bool littlebear_apply_records_at_revision_prepare(LittlebearTask *t, LittlebearNamespace ns, bool writable,
                                    uint64_t epoch, uint64_t revision, LittlebearBytes payload,
                                    size_t write_limit) {
  if (!littlebear_task_prepare(t, lb_op_apply_records_at_revision, ns, epoch, revision, payload) ||
      !littlebear_task_allocate(t, sizeof(LittlebearApplyRecordsAtRevisionState))) return false;
  LittlebearApplyRecordsAtRevisionState *w = (LittlebearApplyRecordsAtRevisionState *)t->state;
  w->writable = writable;
  w->write_limit = write_limit;
  return true;
}
/* Called after submitted I/O has drained, on success, rejection or disconnect. */
static inline void littlebear_apply_records_at_revision_release(LittlebearTask *t, LittlebearDirectory *namespaces, size_t *active_writers) {
  LittlebearApplyRecordsAtRevisionState *w = (LittlebearApplyRecordsAtRevisionState *)t->state;
  if (!w || !w->locked) return;
  LittlebearNamespaceEntry *entry = littlebear_directory_entry(namespaces, t->ns);
  assert(entry && entry->writing && *active_writers);
  entry->writing = false;
  w->locked = false;
  --*active_writers;
  t->changed = true;
}
static inline void littlebear_apply_records_at_revision_dispose(LittlebearTask *t) {
  LittlebearApplyRecordsAtRevisionState *w = (LittlebearApplyRecordsAtRevisionState *)t->state;
  if (w) {
    assert(!w->locked);
    if (!littlebear_task_drain(t)) abort();
    free(w->batch.changes);
  }
  littlebear_task_dispose(t);
}
static inline void littlebear_apply_records_at_revision_reject(LittlebearTask *t, LittlebearDirectory *namespaces, size_t *active_writers) {
  if (!littlebear_task_stop(t, lb_abort_reject)) return;
  littlebear_reply_rejected(&t->reply);
  t->phase = lb_task_done;
  littlebear_apply_records_at_revision_release(t, namespaces, active_writers);
}
static inline bool littlebear_apply_records_at_revision_restart_reply(LittlebearTask *t, const LittlebearDirectory *namespaces, uint64_t epoch) {
  LittlebearNamespaceEntry *entry = littlebear_directory_entry(namespaces, t->ns);
  bool busy = entry && entry->writing;
  littlebear_reply_header(&t->reply, entry ? lb_status_retry : lb_status_absent, epoch,
                  entry ? entry->revision : 0);
  if (entry && !busy && !littlebear_exchange_begin(littlebear_index_source(&entry->value), &t->reply)) return false;
  return !t->reply.failed;
}
static inline void littlebear_apply_records_at_revision_restart(LittlebearTask *t, LittlebearDirectory *namespaces,
                                       uint64_t epoch, size_t *active_writers) {
  if (!littlebear_task_stop(t, lb_abort_restart)) return;
  if (!littlebear_apply_records_at_revision_restart_reply(t, namespaces, epoch)) {
    littlebear_apply_records_at_revision_reject(t, namespaces, active_writers);
    return;
  }
  t->phase = lb_task_done;
  littlebear_apply_records_at_revision_release(t, namespaces, active_writers);
}
static inline void littlebear_apply_records_at_revision_step(LittlebearTask *t, LittlebearDirectory *namespaces, uint64_t epoch, LittlebearStore *records, size_t *active_writers, size_t budget) {
  LittlebearApplyRecordsAtRevisionState *w = (LittlebearApplyRecordsAtRevisionState *)t->state;
  if (t->phase == lb_task_done) return;
  if (t->abort_status == lb_abort_reject) { littlebear_apply_records_at_revision_reject(t, namespaces, active_writers); return; }
  if (t->abort_status == lb_abort_restart) { littlebear_apply_records_at_revision_restart(t, namespaces, epoch, active_writers); return; }
  t->waiting_capacity = false;
  if (t->phase == lb_task_new) {
    uint64_t version = littlebear_namespace_revision(namespaces, t->ns);
    bool absent = !littlebear_directory_entry(namespaces, t->ns);
    if (!w->writable) { littlebear_apply_records_at_revision_reject(t, namespaces, active_writers); return; }
    if (littlebear_namespace_writing(namespaces, t->ns)) {
      littlebear_reply_header(&t->reply, lb_status_retry, epoch, version);
      t->phase = lb_task_done;
      return;
    }
    if (t->epoch != epoch || t->version != version) { littlebear_apply_records_at_revision_restart(t, namespaces, epoch, active_writers); return; }
    if (!littlebear_decode_record_batch(&w->batch, littlebear_buffer_bytes(&t->payload))) { littlebear_apply_records_at_revision_reject(t, namespaces, active_writers); return; }
    /* This operation owns namespace creation, the write guard and its revision. */
    size_t slots = CT_MIN(w->batch.count, CT_MIN(w->write_limit, records->pending_limit));
    if (!littlebear_pending_reserve(&t->pending, slots)) { littlebear_apply_records_at_revision_reject(t, namespaces, active_writers); return; }
    w->before = t->version;
    if (absent && littlebear_store_create_namespace(records, t->ns).code != lb_error_ok) {
      littlebear_apply_records_at_revision_reject(t, namespaces, active_writers); return;
    }
    LittlebearNamespaceEntry *entry = littlebear_directory_entry(namespaces, t->ns);
    entry->writing = true;
    w->locked = true;
    ++*active_writers;
    if (absent || w->batch.count) entry->revision = ++t->version;
    t->phase = lb_task_active;
  }
  LittlebearBatchResult result = littlebear_write_record_batch(&w->batch, &t->pending, records, t->ns,
                                                *active_writers, budget);
  switch (result) {
  case lb_batch_pending: return;
  case lb_batch_capacity: t->waiting_capacity = true; return;
  case lb_batch_conflict: littlebear_apply_records_at_revision_restart(t, namespaces, epoch, active_writers); return;
  case lb_batch_failed: littlebear_apply_records_at_revision_reject(t, namespaces, active_writers); return;
  case lb_batch_finished: break;
  }
  littlebear_reply_header(&t->reply, lb_status_ok, epoch, t->version);
  if (t->reply.failed) { littlebear_apply_records_at_revision_reject(t, namespaces, active_writers); return; }
  t->publication = (LittlebearPublication) {w->before, t->version, epoch,
                               littlebear_namespace_fingerprint(namespaces, t->ns), w->batch.records_payload};
  w->succeeded = true;
  t->phase = lb_task_done;
  t->publish = w->before != t->version;
  littlebear_apply_records_at_revision_release(t, namespaces, active_writers);
}
static inline void littlebear_apply_records_at_revision_resume(LittlebearTask *t, LittlebearDirectory *namespaces, uint64_t epoch,
                                      LittlebearStore *records, size_t *active_writers, size_t budget) {
  littlebear_apply_records_at_revision_step(t, namespaces, epoch, records, active_writers, budget);
  LittlebearApplyRecordsAtRevisionState *w = (LittlebearApplyRecordsAtRevisionState *)t->state;
  if (w) t->state_bytes = sizeof(*w) + (w->batch.changes ? w->batch.count * sizeof(LittlebearChange) : 0);
}
static inline bool littlebear_apply_records_at_revision_begin(LittlebearTask *t, LittlebearChannel *ch, const LittlebearRequest *request, size_t write_limit) {
  if (!ch || !littlebear_auth_verify(&ch->auth, request)) return false;
  bool ok = littlebear_apply_records_at_revision_prepare(t, littlebear_name(ch->name), true, request->epoch,
                                               request->revision, request->payload, write_limit);
  return ok;
}
static inline bool littlebear_apply_records_at_revision_finish(LittlebearTask *t, LittlebearChannel *ch, LittlebearSubscribers *subscribers) {
  if (!littlebear_reply_valid(&t->reply)) return false;
  uint8_t status = t->reply.data[0] & 0x7f;
  if (status == lb_status_absent || (status == lb_status_retry && t->reply.size > 17))
    littlebear_subscription_reset_revision(subscribers, ch,
                                littlebear_integer(littlebear_bytes_make(t->reply.data + 9, 8)));
  return true;
}
#endif
