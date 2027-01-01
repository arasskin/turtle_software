#ifndef LITTLEBEAR_OP_2_FETCH_RECORDS_H
#define LITTLEBEAR_OP_2_FETCH_RECORDS_H
#include "littlebear_models.h"
#include "littlebear_namespaces.h"
#include "littlebear_exchange.h"
#include "littlebear_index_sync.h"
#include "littlebear_storage.h"
#include "littlebear_request_lifetime.h"
#include "littlebear_subscriber_delivery.h"
/* Operation 2: fetch a stable revision. Recheck after every I/O yield so a
 * concurrent owner cannot produce a reply mixing different revisions. */
typedef struct LittlebearFetchRecordsState {
  LittlebearRecordId *keys;
  size_t count, position;
  LittlebearBuffer records, read_buffer;
} LittlebearFetchRecordsState;
static inline bool littlebear_fetch_records_prepare(LittlebearTask *t, LittlebearNamespace ns, uint64_t epoch,
                                           uint64_t revision, LittlebearBytes payload) {
  return littlebear_task_prepare(t, lb_op_fetch_records, ns, epoch, revision, payload) &&
      littlebear_task_allocate(t, sizeof(LittlebearFetchRecordsState));
}
static inline void littlebear_fetch_records_dispose(LittlebearTask *t) {
  LittlebearFetchRecordsState *f = (LittlebearFetchRecordsState *)t->state;
  if (!littlebear_task_drain(t)) abort();
  if (f) {
    free(f->keys);
    littlebear_buffer_free(&f->records);
    littlebear_buffer_free(&f->read_buffer);
  }
  littlebear_task_dispose(t);
}
static inline void littlebear_fetch_records_reject(LittlebearTask *t) {
  if (!littlebear_task_stop(t, lb_abort_reject)) return;
  littlebear_reply_rejected(&t->reply);
  t->phase = lb_task_done;
}
static inline int littlebear_fetch_key_order(const void *a, const void *b) {
  LittlebearRecordId x = *(const LittlebearRecordId *)a, y = *(const LittlebearRecordId *)b;
  return (x > y) - (x < y);
}
static inline bool littlebear_fetch_records_decode(LittlebearFetchRecordsState *f, LittlebearBytes payload) {
  LittlebearReader r = {payload, false};
  uint32_t count = littlebear_read_u32(&r);
  if (r.failed || count > LB_MAX_RECORDS || count > r.data.size / sizeof(*f->keys)) return false;
  if (count) {
    f->keys = (LittlebearRecordId *)calloc(count, sizeof(*f->keys));
    if (!f->keys) return false;
  }
  f->count = count;
  for (size_t i = 0; i < count; ++i) f->keys[i] = littlebear_read_id(&r);
  if (!littlebear_reader_end(&r)) return false;
  if (count > 1) qsort(f->keys, count, sizeof(*f->keys), littlebear_fetch_key_order);
  for (size_t i = 1; i < count; ++i)
    if (f->keys[i - 1] == f->keys[i]) return false;
  return true;
}
static inline bool littlebear_fetch_records_restart_reply(LittlebearTask *t, const LittlebearDirectory *namespaces, uint64_t epoch) {
  LittlebearNamespaceEntry *entry = littlebear_directory_entry(namespaces, t->ns);
  bool busy = entry && entry->writing;
  littlebear_reply_header(&t->reply, entry ? lb_status_retry : lb_status_absent, epoch,
                  entry ? entry->revision : 0);
  if (entry && !busy && !littlebear_exchange_begin(littlebear_index_source(&entry->value), &t->reply)) return false;
  return !t->reply.failed;
}
static inline void littlebear_fetch_records_restart(LittlebearTask *t, const LittlebearDirectory *namespaces, uint64_t epoch) {
  if (!littlebear_task_stop(t, lb_abort_restart)) return;
  if (!littlebear_fetch_records_restart_reply(t, namespaces, epoch)) { littlebear_fetch_records_reject(t); return; }
  t->phase = lb_task_done;
}
static inline void littlebear_fetch_records_step(LittlebearTask *t, LittlebearDirectory *namespaces, uint64_t epoch, LittlebearStore *records, size_t budget) {
  LittlebearFetchRecordsState *f = (LittlebearFetchRecordsState *)t->state;
  if (t->phase == lb_task_done) return;
  if (t->abort_status == lb_abort_reject) { littlebear_fetch_records_reject(t); return; }
  if (t->abort_status == lb_abort_restart) { littlebear_fetch_records_restart(t, namespaces, epoch); return; }
  t->waiting_capacity = false;
  uint64_t version = littlebear_namespace_revision(namespaces, t->ns);
  bool busy = littlebear_namespace_writing(namespaces, t->ns);
  if (t->phase == lb_task_new && busy) {
    littlebear_reply_header(&t->reply, lb_status_retry, epoch, version);
    t->phase = lb_task_done;
    return;
  }
  if (t->phase != lb_task_new && t->pending.first.state == lb_phase_finished && t->pending.first.outcome.code != lb_error_ok) {
    littlebear_fetch_records_reject(t); return;
  }
  if (t->epoch != epoch || t->version != version || busy ||
      !littlebear_directory_entry(namespaces, t->ns)) {
    littlebear_fetch_records_restart(t, namespaces, epoch); return;
  }
  if (t->phase == lb_task_new) {
    if (!littlebear_fetch_records_decode(f, littlebear_buffer_bytes(&t->payload))) { littlebear_fetch_records_reject(t); return; }
    littlebear_u32(&f->records, (uint32_t)f->count);
    t->phase = lb_task_active;
  } else if (t->pending.first.state == lb_phase_finished) {
    if (t->pending.first.outcome.code != lb_error_ok) { littlebear_fetch_records_reject(t); return; }
    littlebear_write_id(&f->records, f->keys[f->position]);
    littlebear_blob(&f->records, littlebear_bytes_make(f->read_buffer.data, t->pending.first.transferred));
    if (f->records.failed || f->records.size > LB_MAX_FRAME - 32) {
      littlebear_fetch_records_reject(t); return;
    }
    ++f->position;
    t->pending.first.state = lb_phase_idle;
  } else if (t->pending.first.owner) return;
  while (f->position < f->count) {
    LittlebearStoreResult rc;
    if (!budget--) return;
    if (!littlebear_buffer_reserve(&f->read_buffer, 65535)) { littlebear_fetch_records_reject(t); return; }
    rc = littlebear_store_prepare_read(records, &t->pending.first, t->ns,
                              f->keys[f->position], f->read_buffer.data, 65535);
    if (rc.code == lb_error_pending_full) { t->waiting_capacity = true; return; }
    if (rc.code == lb_error_busy) { littlebear_fetch_records_restart(t, namespaces, epoch); return; }
    if (rc.code != lb_error_ok) { littlebear_fetch_records_reject(t); return; }
    if (t->pending.first.owner) return;
    ++f->position;
  }
  littlebear_reply_header(&t->reply, lb_status_ok, epoch, t->version);
  if (!littlebear_append(&t->reply, f->records.data, f->records.size)) { littlebear_fetch_records_reject(t); return; }
  t->phase = lb_task_done;
}
static inline void littlebear_fetch_records_resume(LittlebearTask *t, LittlebearDirectory *namespaces, uint64_t epoch,
                                          LittlebearStore *records, size_t budget) {
  littlebear_fetch_records_step(t, namespaces, epoch, records, budget);
  LittlebearFetchRecordsState *f = (LittlebearFetchRecordsState *)t->state;
  if (f) t->state_bytes = sizeof(*f) + (f->keys ? f->count * sizeof(*f->keys) : 0) +
      f->records.capacity + f->read_buffer.capacity;
}
static inline bool littlebear_fetch_records_begin(LittlebearTask *t, LittlebearChannel *ch, const LittlebearRequest *request) {
  if (!ch) return false;
  bool ok = littlebear_fetch_records_prepare(t, littlebear_name(ch->name),
                            request->epoch, request->revision, request->payload);
  return ok;
}
static inline bool littlebear_fetch_records_finish(LittlebearTask *t, LittlebearChannel *ch, LittlebearSubscribers *subscribers) {
  if (!littlebear_reply_valid(&t->reply)) return false;
  uint8_t status = t->reply.data[0] & 0x7f;
  if (status == lb_status_absent || (status == lb_status_retry && t->reply.size > 17))
    littlebear_subscription_reset_revision(subscribers, ch,
                                littlebear_integer(littlebear_bytes_make(t->reply.data + 9, 8)));
  return true;
}
#endif
