#ifndef LITTLEBEAR_EXCHANGE_H
#define LITTLEBEAR_EXCHANGE_H
#include "littlebear_codec.h"
#include "littlebear_reconcile.h"
static inline bool littlebear_exchange_begin(LittlebearReconSource source, LittlebearBuffer *reply) {
  LittlebearReconWorkspace work;
  uint8_t bytes[4096];
  LittlebearReconOutput out = {bytes, sizeof(bytes), 0, 0};
  if (littlebear_recon_begin(source, &work, &out) != lb_recon_status_complete)
    return false;
  return littlebear_append(reply, bytes, out.size);
}
static inline bool littlebear_exchange_receive(LittlebearReconSource source, LittlebearBytes packet, LittlebearBuffer *reply) {
  LittlebearReconWorkspace work;
  LittlebearReconCursor cursor = CT_ZERO;
  uint8_t bytes[4096];
  LittlebearRecordId have[32], need[32];
  size_t turns;
  LittlebearReconDifferences diff = {have, 32, 0, need, 32, 0};
  LittlebearReconOutput out = {bytes, sizeof(bytes), 0, 0};
  LittlebearReconBytes input = {packet.data, packet.size};
  if (!littlebear_append(reply, lb_recon_MAGIC, sizeof(lb_recon_MAGIC)))
    return false;
  for (turns = 0; turns <= LB_MAX_RECORDS; ++turns) {
    LittlebearReconStatus rc =
        littlebear_recon_receive(source, lb_recon_role_responder, input, &cursor, &work, &out, &diff, 64);
    if (rc != lb_recon_status_complete && rc != lb_recon_status_more &&
        rc != lb_recon_status_output_full && rc != lb_recon_status_differences_full)
      return false;
    if (out.size > 4 && !littlebear_append(reply, bytes + 4, out.size - 4))
      return false;
    if (reply->size > LB_MAX_PACKET)
      return false;
    if (rc == lb_recon_status_complete)
      return true;
  }
  return false;
}
static inline bool littlebear_exchange_equal(LittlebearBytes request, LittlebearBytes reply) {
  if (littlebear_bytes_equal(reply, littlebear_bytes_make(lb_recon_MAGIC, sizeof(lb_recon_MAGIC))))
    return true;
  return request.size >= 7 && request.size == reply.size &&
         !memcmp(request.data, lb_recon_MAGIC, 4) && !memcmp(reply.data, lb_recon_MAGIC, 4) &&
         request.data[4] == lb_recon_kind_offer && reply.data[4] == lb_recon_kind_answer &&
         !request.data[5] && !reply.data[5] && request.data[6] <= lb_recon_LEAF_IDS &&
         request.size == 7 + (size_t)request.data[6] * (lb_recon_ID_BYTES + 8) &&
         !memcmp(request.data + 6, reply.data + 6, request.size - 6);
}
#endif
