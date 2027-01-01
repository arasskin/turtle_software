#ifndef LITTLEBEAR_STORAGE_URING_H
#define LITTLEBEAR_STORAGE_URING_H
#include "littlebear_storage.h"
#include <liburing.h>
static inline bool littlebear_uring_enqueue(struct io_uring *ring, LittlebearStoreRequest *request, void *tag) {
  struct io_uring_sqe *sqe;
  LittlebearStoreIoOperation op = CT_ZERO;
  if (!request->owner || request->state != lb_phase_ready)
    return false;
  sqe = io_uring_get_sqe(ring);
  if (!sqe)
    return false;
  littlebear_store_start_io(request, &op);
  if (op.writing)
    io_uring_prep_write(sqe, op.fd, op.buffer, op.length, op.offset);
  else
    io_uring_prep_read(sqe, op.fd, op.buffer, op.length, op.offset);
  io_uring_sqe_set_data(sqe, tag ? tag : request);
  return true;
}
static inline LittlebearStoreResult littlebear_uring_complete(const struct io_uring_cqe *cqe) {
  return littlebear_store_complete_io((LittlebearStoreRequest *)io_uring_cqe_get_data(cqe), cqe->res);
}
#endif
