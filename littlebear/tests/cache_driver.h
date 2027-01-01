#ifndef LB_TEST_CACHE_DRIVER_H
#define LB_TEST_CACHE_DRIVER_H
#include "../../littlebear_op_0_begin_owner_sync.h"
#include "../../littlebear_op_1_continue_reconciliation.h"
#include "../../littlebear_op_2_fetch_records.h"
#include "../../littlebear_op_3_apply_records_at_revision.h"
#include "../../littlebear_op_6_stream_record_changes.h"
/* Test-only in-process driver for exercising the real operation state machines.
 * Tests supply an already-authorized writable flag; network authorization remains
 * in the operation begin handlers reached through server.c. */
typedef struct lb_test_cache {
  LittlebearStore cache;
  uint64_t epoch, generation;
  size_t active_writers;
  /* One notification after unlock. A verified update carries borrowed records
   * valid for this call; abort/restart or an unchanged revision passes NULL. */
  void (*changed)(void *context, LittlebearNamespace ns, const LittlebearPublication *publication);
  void *changed_context;
} lb_test_cache;
static inline LittlebearNamespaceEntry *lb_test_cache_entry(lb_test_cache *s, LittlebearNamespace ns) {
  return littlebear_directory_entry(&s->cache.namespaces, ns);
}
static inline uint64_t lb_test_cache_revision(lb_test_cache *s, LittlebearNamespace ns) {
  LittlebearNamespaceEntry *e = lb_test_cache_entry(s, ns);
  return e ? e->revision : 0;
}
static inline bool lb_test_cache_writing(lb_test_cache *s, LittlebearNamespace ns) {
  LittlebearNamespaceEntry *e = lb_test_cache_entry(s, ns);
  return e && e->writing;
}
static inline uint64_t lb_test_cache_fingerprint(lb_test_cache *s, LittlebearNamespace ns) {
  LittlebearNamespaceEntry *e = lb_test_cache_entry(s, ns);
  return e ? containers_radix_hash(&e->value) : 0;
}
static inline LittlebearStoreResult lb_test_cache_create(lb_test_cache *s, const char *path, uint64_t epoch,
                                                uint64_t capacity) {
  LittlebearStoreResult rc = littlebear_store_create(&s->cache, path, capacity, 64, 0, NULL, containers_system_allocate);
  if (rc.code == lb_error_ok)
    s->epoch = epoch;
  return rc;
}
static inline void lb_test_cache_destroy(lb_test_cache *s) {
  LittlebearStoreResult rc = littlebear_store_destroy(&s->cache);
  assert(rc.code == lb_error_ok);
  (void)rc;
}
static inline void lb_test_flush(LittlebearTask *t, lb_test_cache *s) {
  if (!t->changed) return;
  ++s->generation;
  if (s->changed) s->changed(s->changed_context, t->ns, t->publish ? &t->publication : NULL);
  t->changed = false;
}
static inline void lb_test_task_dispose(LittlebearTask *t, lb_test_cache *s) {
  if (!littlebear_task_drain(t)) abort();
  switch (t->operation) {
  case 3: littlebear_apply_records_at_revision_release(t, &s->cache.namespaces, &s->active_writers); break;
  case 6: littlebear_stream_record_changes_release(t, &s->cache.namespaces, &s->active_writers); break;
  default: break;
  }
  lb_test_flush(t, s);
  switch (t->operation) {
  case 2: littlebear_fetch_records_dispose(t); break;
  case 3: littlebear_apply_records_at_revision_dispose(t); break;
  case 6: littlebear_stream_record_changes_dispose(t); break;
  default: littlebear_task_dispose(t); break;
  }
}
static inline void lb_test_task_step_budget(LittlebearTask *t, lb_test_cache *s, size_t budget) {
  switch (t->operation) {
  case 0: littlebear_begin_owner_sync_resume(t, &s->cache.namespaces, s->epoch, budget); break;
  case 1: littlebear_continue_reconciliation_resume(t, &s->cache.namespaces, s->epoch, budget); break;
  case 2: littlebear_fetch_records_resume(t, &s->cache.namespaces, s->epoch, &s->cache, budget); break;
  case 3: littlebear_apply_records_at_revision_resume(t, &s->cache.namespaces, s->epoch, &s->cache, &s->active_writers, budget); break;
  case 6: littlebear_stream_record_changes_resume(t, &s->cache.namespaces, s->epoch, &s->cache, &s->active_writers, budget); break;
  default: littlebear_reply_rejected(&t->reply); t->phase = lb_task_done; break;
  }
  lb_test_flush(t, s);
}
static inline void lb_test_task_step(LittlebearTask *t, lb_test_cache *s) {
  lb_test_task_step_budget(t, s, SIZE_MAX);
}
static inline void lb_test_task_restart(LittlebearTask *t, lb_test_cache *s) {
  t->abort_status = lb_abort_restart;
  lb_test_task_step(t, s);
}
static inline bool lb_test_task_prepare(LittlebearTask *t, unsigned op, LittlebearNamespace ns, bool writable,
                                        uint64_t epoch, uint64_t revision, LittlebearBytes payload) {
  bool ok;
  switch (op) {
  case 2: ok = littlebear_fetch_records_prepare(t, ns, epoch, revision, payload); break;
  case 3: ok = littlebear_apply_records_at_revision_prepare(t, ns, writable, epoch, revision, payload, 1); break;
  case 6: ok = littlebear_stream_record_changes_prepare(t, ns, writable, epoch, revision, payload, 1); break;
  default: ok = littlebear_task_prepare(t, op, ns, epoch, revision, payload); break;
  }
  if (!ok) { littlebear_reply_rejected(&t->reply); t->phase = lb_task_done; }
  return ok;
}
/* These test queries cross the operation boundary deliberately; production
 * transport accounting and scheduling never inspect operation-private state. */
static inline LittlebearRecordBatch *lb_test_write_batch(LittlebearTask *t) {
  assert(t->state && (t->operation == 3 || t->operation == 6));
  return t->operation == 3 ? &((LittlebearApplyRecordsAtRevisionState *)t->state)->batch :
                            &((LittlebearStreamRecordChangesState *)t->state)->batch;
}
static inline bool lb_test_write_locked(LittlebearTask *t) {
  return t->operation == 3 ? ((LittlebearApplyRecordsAtRevisionState *)t->state)->locked :
                            ((LittlebearStreamRecordChangesState *)t->state)->locked;
}
static inline bool lb_test_write_succeeded(LittlebearTask *t) {
  return t->operation == 3 ? ((LittlebearApplyRecordsAtRevisionState *)t->state)->succeeded :
                            ((LittlebearStreamRecordChangesState *)t->state)->succeeded;
}
static inline void lb_test_write_window(LittlebearTask *t, size_t slots) {
  if (t->operation == 3) ((LittlebearApplyRecordsAtRevisionState *)t->state)->write_limit = slots;
  else ((LittlebearStreamRecordChangesState *)t->state)->write_limit = slots;
}
static inline LittlebearStreamRecordChangesState *lb_test_stream(LittlebearTask *t) {
  assert(t->operation == 6);
  return (LittlebearStreamRecordChangesState *)t->state;
}
static inline LittlebearStoreResult lb_test_perform(LittlebearStoreRequest *request) {
  for (;;) {
    LittlebearStoreIoOperation op = CT_ZERO;
    LittlebearStoreResult rc = littlebear_store_start_io(request, &op);
    ssize_t n;
    if (rc.code != lb_error_ok)
      return rc;
    n = op.writing ? pwrite(op.fd, op.buffer, op.length, (off_t)op.offset)
                   : pread(op.fd, op.buffer, op.length, (off_t)op.offset);
    rc = littlebear_store_complete_io(request, n < 0 ? -errno : (int)n);
    if (rc.code != lb_error_more_io)
      return rc;
  }
}
static inline bool lb_test_handle(lb_test_cache *s, unsigned op, LittlebearNamespace ns, bool writable,
                             uint64_t epoch, uint64_t revision, LittlebearBytes payload,
                             LittlebearBuffer *reply) {
  LittlebearTask t;
  lb_test_task_prepare(&t, op, ns, writable, epoch, revision, payload);
  while (t.phase != lb_task_done) {
    lb_test_task_step(&t, s);
    /* This synchronous convenience API cannot drive another task's I/O. Keep
     * its existing retry response instead of spinning on external work. */
    if (t.waiting_capacity)
      lb_test_task_restart(&t, s);
    if (t.pending.first.owner)
      lb_test_perform(&t.pending.first);
  }
  *reply = t.reply;
  memset(&t.reply, 0, sizeof(t.reply));
  lb_test_task_dispose(&t, s);
  return !reply->failed;
}
#endif
