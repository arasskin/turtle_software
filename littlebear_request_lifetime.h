#ifndef LITTLEBEAR_REQUEST_LIFETIME_H
#define LITTLEBEAR_REQUEST_LIFETIME_H
#include "littlebear_models.h"
#include "littlebear_namespaces.h"
#include "littlebear_storage.h"
#include "littlebear_codec.h"
/* Stable kernel-visible slots, independent of the operation using them. */
typedef struct LittlebearPendingIo {
  LittlebearStoreRequest first, *extra;
  size_t extra_count;
} LittlebearPendingIo;
typedef enum { lb_task_new, lb_task_active, lb_task_done } LittlebearTaskPhase;
typedef enum { lb_abort_none, lb_abort_restart, lb_abort_reject } LittlebearTaskAbort;
typedef struct LittlebearTask {
  unsigned operation;
  LittlebearNamespace ns;
  uint64_t epoch, version;
  LittlebearBuffer payload, reply;
  LittlebearPendingIo pending;
  /* The operation defines this allocation's type and releases its children.
   * Lifetime code frees the allocation only after operation cleanup and I/O drain. */
  void *state;
  size_t state_bytes; /* allocation plus children, maintained by the operation */
  LittlebearTaskPhase phase;
  LittlebearTaskAbort abort_status;
  bool waiting_capacity;
  LittlebearReplyKind reply_kind;
  /* Outward effects consumed by the caller before borrowed payload bytes die. */
  bool changed, publish;
  LittlebearPublication publication;
} LittlebearTask;
static inline LittlebearStoreRequest *littlebear_pending_slot(LittlebearPendingIo *io, size_t slot) {
  return slot ? &io->extra[slot - 1] : &io->first;
}
static inline LittlebearStoreRequest *littlebear_task_io(LittlebearTask *t, size_t slot) {
  return littlebear_pending_slot(&t->pending, slot);
}
static inline bool littlebear_pending_reserve(LittlebearPendingIo *io, size_t slots) {
  assert(!io->extra && !io->extra_count);
  if (slots <= 1) return true;
  io->extra = (LittlebearStoreRequest *)calloc(slots - 1, sizeof(*io->extra));
  if (!io->extra) return false;
  io->extra_count = slots - 1;
  return true;
}
static inline bool littlebear_task_io_ready(LittlebearTask *t) {
  for (size_t i = 0; i <= t->pending.extra_count; ++i) {
    LittlebearStoreRequest *r = littlebear_task_io(t, i);
    if (r->owner && r->state == lb_phase_ready) return true;
  }
  return false;
}
static inline bool littlebear_task_drain(LittlebearTask *t) {
  bool drained = true;
  for (size_t i = 0; i <= t->pending.extra_count; ++i) {
    LittlebearStoreRequest *r = littlebear_task_io(t, i);
    if (!r->owner) continue;
    if (r->state == lb_phase_submitted) drained = false;
    else littlebear_store_cancel(r);
  }
  return drained;
}
static inline bool littlebear_task_stop(LittlebearTask *t, LittlebearTaskAbort reason) {
  t->waiting_capacity = false;
  t->abort_status = reason;
  return littlebear_task_drain(t);
}
static inline void littlebear_task_dispose(LittlebearTask *t) {
  if (!littlebear_task_drain(t)) abort();
  assert(!t->changed);
  littlebear_buffer_free(&t->payload);
  littlebear_buffer_free(&t->reply);
  free(t->pending.extra);
  free(t->state);
  memset(t, 0, sizeof(*t));
}
static inline bool littlebear_task_prepare(LittlebearTask *t, unsigned operation, LittlebearNamespace ns,
                                   uint64_t epoch, uint64_t revision, LittlebearBytes payload) {
  memset(t, 0, sizeof(*t));
  t->operation = operation;
  t->ns = ns;
  t->epoch = epoch;
  t->version = revision;
  return littlebear_append(&t->payload, payload.data, payload.size);
}
static inline bool littlebear_task_allocate(LittlebearTask *t, size_t bytes) {
  assert(!t->state);
  t->state = calloc(1, bytes);
  if (!t->state) return false;
  t->state_bytes = bytes;
  return true;
}
static inline void littlebear_task_ready(LittlebearTask *t, LittlebearBuffer *reply) {
  memset(t, 0, sizeof(*t));
  t->reply = *reply;
  memset(reply, 0, sizeof(*reply));
  t->phase = lb_task_done;
}
#endif
