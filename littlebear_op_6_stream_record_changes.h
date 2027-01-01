#ifndef LITTLEBEAR_OP_6_STREAM_RECORD_CHANGES_H
#define LITTLEBEAR_OP_6_STREAM_RECORD_CHANGES_H
#include "littlebear_owner_authorization.h"
#include "littlebear_models.h"
#include "littlebear_namespaces.h"
#include "littlebear_exchange.h"
#include "littlebear_index_sync.h"
#include "littlebear_write_record_batch.h"
#include "littlebear_record_batch_codec.h"
#include "littlebear_request_lifetime.h"
#include "littlebear_subscriber_delivery.h"
/* Operation 6: accept an older revision, but verify the resulting fingerprint.
 * Successful network uploads are silent; mismatch requests reconciliation. */
typedef struct LittlebearStreamRecordChangesState {
  LittlebearRecordBatch batch;
  bool writable, locked, succeeded;
  uint64_t before;
  size_t write_limit;
  uint64_t expected;
  bool no_ack;
} LittlebearStreamRecordChangesState;
static inline bool littlebear_stream_record_changes_prepare(LittlebearTask *t, LittlebearNamespace ns, bool writable,
                                    uint64_t epoch, uint64_t revision, LittlebearBytes payload,
                                    size_t write_limit) {
  if (!littlebear_task_prepare(t, lb_op_stream_record_changes, ns, epoch, revision, payload) ||
      !littlebear_task_allocate(t, sizeof(LittlebearStreamRecordChangesState))) return false;
  LittlebearStreamRecordChangesState *w = (LittlebearStreamRecordChangesState *)t->state;
  w->writable = writable;
  w->write_limit = write_limit;
  return true;
}
/* Called after submitted I/O has drained, on success, rejection or disconnect. */
static inline void littlebear_stream_record_changes_release(LittlebearTask *t, LittlebearDirectory *namespaces, size_t *active_writers) {
  LittlebearStreamRecordChangesState *w = (LittlebearStreamRecordChangesState *)t->state;
  if (!w || !w->locked) return;
  LittlebearNamespaceEntry *entry = littlebear_directory_entry(namespaces, t->ns);
  assert(entry && entry->writing && *active_writers);
  entry->writing = false;
  w->locked = false;
  --*active_writers;
  t->changed = true;
}
static inline void littlebear_stream_record_changes_dispose(LittlebearTask *t) {
  LittlebearStreamRecordChangesState *w = (LittlebearStreamRecordChangesState *)t->state;
  if (w) {
    assert(!w->locked);
    if (!littlebear_task_drain(t)) abort();
    free(w->batch.changes);
  }
  littlebear_task_dispose(t);
}
static inline void littlebear_stream_record_changes_reject(LittlebearTask *t, LittlebearDirectory *namespaces, size_t *active_writers) {
  if (!littlebear_task_stop(t, lb_abort_reject)) return;
  littlebear_reply_rejected(&t->reply);
  t->phase = lb_task_done;
  littlebear_stream_record_changes_release(t, namespaces, active_writers);
}
static inline bool littlebear_stream_record_changes_restart_reply(LittlebearTask *t, const LittlebearDirectory *namespaces, uint64_t epoch) {
  LittlebearNamespaceEntry *entry = littlebear_directory_entry(namespaces, t->ns);
  bool busy = entry && entry->writing;
  littlebear_reply_header(&t->reply, entry ? lb_status_retry : lb_status_absent, epoch,
                  entry ? entry->revision : 0);
  if (entry && !busy && !littlebear_exchange_begin(littlebear_index_source(&entry->value), &t->reply)) return false;
  return !t->reply.failed;
}
static inline void littlebear_stream_record_changes_restart(LittlebearTask *t, LittlebearDirectory *namespaces,
                                       uint64_t epoch, size_t *active_writers) {
  if (!littlebear_task_stop(t, lb_abort_restart)) return;
  if (!littlebear_stream_record_changes_restart_reply(t, namespaces, epoch)) {
    littlebear_stream_record_changes_reject(t, namespaces, active_writers);
    return;
  }
  t->phase = lb_task_done;
  littlebear_stream_record_changes_release(t, namespaces, active_writers);
}
static inline void littlebear_stream_record_changes_step(LittlebearTask *t, LittlebearDirectory *namespaces, uint64_t epoch, LittlebearStore *records, size_t *active_writers, size_t budget) {
  LittlebearStreamRecordChangesState *w = (LittlebearStreamRecordChangesState *)t->state;
  if (t->phase == lb_task_done) return;
  if (t->abort_status == lb_abort_reject) { littlebear_stream_record_changes_reject(t, namespaces, active_writers); return; }
  if (t->abort_status == lb_abort_restart) { littlebear_stream_record_changes_restart(t, namespaces, epoch, active_writers); return; }
  t->waiting_capacity = false;
  if (t->phase == lb_task_new) {
    uint64_t version = littlebear_namespace_revision(namespaces, t->ns);
    bool absent = !littlebear_directory_entry(namespaces, t->ns);
    if (!w->writable) { littlebear_stream_record_changes_reject(t, namespaces, active_writers); return; }
    if (littlebear_namespace_writing(namespaces, t->ns)) {
      littlebear_reply_header(&t->reply, lb_status_retry, epoch, version);
      t->phase = lb_task_done;
      return;
    }
    if (t->epoch != epoch) { littlebear_stream_record_changes_restart(t, namespaces, epoch, active_writers); return; }
    t->version = version;
    LittlebearReader payload = {littlebear_buffer_bytes(&t->payload), false};
    w->expected = littlebear_read_u64(&payload);
    if (payload.failed || !littlebear_decode_record_batch(&w->batch, payload.data)) { littlebear_stream_record_changes_reject(t, namespaces, active_writers); return; }
    /* This operation owns namespace creation, the write guard and its revision. */
    size_t slots = CT_MIN(w->batch.count, CT_MIN(w->write_limit, records->pending_limit));
    if (!littlebear_pending_reserve(&t->pending, slots)) { littlebear_stream_record_changes_reject(t, namespaces, active_writers); return; }
    w->before = t->version;
    if (absent && littlebear_store_create_namespace(records, t->ns).code != lb_error_ok) {
      littlebear_stream_record_changes_reject(t, namespaces, active_writers); return;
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
  case lb_batch_conflict: littlebear_stream_record_changes_restart(t, namespaces, epoch, active_writers); return;
  case lb_batch_failed: littlebear_stream_record_changes_reject(t, namespaces, active_writers); return;
  case lb_batch_finished: break;
  }
  if (littlebear_namespace_fingerprint(namespaces, t->ns) != w->expected) {
    LittlebearNamespaceEntry *entry = littlebear_directory_entry(namespaces, t->ns);
    littlebear_reply_header(&t->reply, lb_status_retry, epoch, t->version);
    if (!littlebear_exchange_begin(littlebear_index_source(&entry->value), &t->reply)) littlebear_stream_record_changes_reject(t, namespaces, active_writers);
    else {
      t->phase = lb_task_done;
      littlebear_stream_record_changes_release(t, namespaces, active_writers);
    }
    return;
  }
  if (!w->no_ack) {
    littlebear_reply_header(&t->reply, lb_status_ok, epoch, t->version);
    if (t->reply.failed) { littlebear_stream_record_changes_reject(t, namespaces, active_writers); return; }
  }
  t->publication = (LittlebearPublication) {w->before, t->version, epoch,
                               littlebear_namespace_fingerprint(namespaces, t->ns), w->batch.records_payload};
  w->succeeded = true;
  t->phase = lb_task_done;
  t->publish = w->before != t->version;
  littlebear_stream_record_changes_release(t, namespaces, active_writers);
}
static inline void littlebear_stream_record_changes_resume(LittlebearTask *t, LittlebearDirectory *namespaces, uint64_t epoch,
                                      LittlebearStore *records, size_t *active_writers, size_t budget) {
  littlebear_stream_record_changes_step(t, namespaces, epoch, records, active_writers, budget);
  LittlebearStreamRecordChangesState *w = (LittlebearStreamRecordChangesState *)t->state;
  if (w) t->state_bytes = sizeof(*w) + (w->batch.changes ? w->batch.count * sizeof(LittlebearChange) : 0);
}
static inline bool littlebear_stream_record_changes_begin(LittlebearTask *t, LittlebearChannel *ch, const LittlebearRequest *request, size_t write_limit) {
  if (!ch || !littlebear_auth_verify(&ch->auth, request)) return false;
  if (ch->needs_reconcile) {
    LittlebearBuffer empty = CT_ZERO;
    littlebear_task_ready(t, &empty);
    t->operation = lb_op_stream_record_changes;
    t->reply_kind = lb_reply_silent;
    return true;
  }
  bool ok = littlebear_stream_record_changes_prepare(t, littlebear_name(ch->name), true, request->epoch,
                                               request->revision, request->payload, write_limit);
  if (t->state) ((LittlebearStreamRecordChangesState *)t->state)->no_ack = true;
  return ok;
}
static inline bool littlebear_stream_record_changes_finish(LittlebearTask *t, LittlebearChannel *ch, LittlebearSubscribers *subscribers) {
  if (t->reply_kind == lb_reply_silent) return true;
  LittlebearStreamRecordChangesState *w = (LittlebearStreamRecordChangesState *)t->state;
  if (w && w->no_ack && w->succeeded) { t->reply_kind = lb_reply_silent; return true; }
  if (!littlebear_reply_valid(&t->reply)) return false;
  uint8_t status = t->reply.data[0] & 0x7f;
  if (status == lb_status_absent || (status == lb_status_retry && t->reply.size > 17))
    littlebear_subscription_reset_revision(subscribers, ch,
                                littlebear_integer(littlebear_bytes_make(t->reply.data + 9, 8)));

  if (status == lb_status_retry) {
    ch->needs_reconcile = true;
    t->reply.size = 17;
    t->reply.data[0] = lb_status_reconcile_required;
  }
  t->reply_kind = status == lb_status_ok ? lb_reply_silent : lb_reply_event;
  return true;
}
#endif
