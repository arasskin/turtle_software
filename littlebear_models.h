#ifndef LITTLEBEAR_MODELS_H
#define LITTLEBEAR_MODELS_H
#include "containers_base.h"
#include "containers_buffer.h"
#include "containers_map.h"
/* Shared specification of Littlebear's world: values, shapes and rules.
 * Any component may import this file. Parsing, execution, allocation policy and
 * operation-private progress remain with the components that own them. */
enum {
  LB_MAX_FRAME = 8 * 1024 * 1024,
  LB_MAX_PACKET = LB_MAX_FRAME - 2048,
  LB_MAX_RECORDS = 1000000,
  LB_NAMESPACE_BYTES = 16,
  LB_PUBLIC_KEY_BYTES = 32,
  LB_CHALLENGE_BYTES = 32,
  LB_SIGNATURE_BYTES = 64,
  LB_BINDING_BYTES = 32,
  LB_REPLY_HEADER_BYTES = 17,
  LB_CHALLENGE_FLAG = 0x80
};
#ifdef LB_MEMBER_IDS
static const uint8_t lb_envelope_magic[] = {'L', 'B', 'S', 8};
static const uint8_t lb_session_magic[] = {'L', 'B', 'S', 9};
#else
static const uint8_t lb_envelope_magic[] = {'L', 'B', 'S', 6};
static const uint8_t lb_session_magic[] = {'L', 'B', 'S', 7};
#endif

/* Byte views borrow memory; buffers own their allocation. */
typedef struct LittlebearBytes {
  const uint8_t *data;
  size_t size;
} LittlebearBytes;
typedef ContainersBuffer LittlebearBuffer;
static inline LittlebearBytes littlebear_bytes_make(const void *p, size_t n) {
  LittlebearBytes b = {(const uint8_t *)p, n};
  return b;
}
static inline LittlebearBytes littlebear_buffer_bytes(const LittlebearBuffer *b) {
  return littlebear_bytes_make(b->data, b->size);
}
static inline bool littlebear_bytes_equal(LittlebearBytes a, LittlebearBytes b) {
  return a.size == b.size && (!a.size || memcmp(a.data, b.data, a.size) == 0);
}

/* Operation IDs. Keep these values stable across transports. */
typedef enum LittlebearOperationId {
  lb_op_begin_owner_sync = 0,
  lb_op_continue_reconciliation = 1,
  lb_op_fetch_records = 2,
  lb_op_apply_records_at_revision = 3,
  /* Wire ID 4 is retired; subscription modes now use operation 8. */
  lb_op_close_channel = 5,
  lb_op_stream_record_changes = 6,
  lb_op_heartbeat = 7,
  lb_op_subscribe_to_records = 8,
  lb_op_presence = 9,
  lb_operation_limit = 10
} LittlebearOperationId;
static inline bool littlebear_operation_supported(unsigned op) {
  switch (op) {
  case lb_op_begin_owner_sync:
  case lb_op_continue_reconciliation:
  case lb_op_fetch_records:
  case lb_op_apply_records_at_revision:
  case lb_op_close_channel:
  case lb_op_stream_record_changes:
  case lb_op_heartbeat:
  case lb_op_presence:
  case lb_op_subscribe_to_records:
    return true;
  default:
    return false;
  }
}

/* These are protocol rules; decoding the bytes is server's responsibility. */
static inline bool littlebear_operation_signed(unsigned op) {
  return op == lb_op_apply_records_at_revision || op == lb_op_stream_record_changes || op == lb_op_presence;
}
static inline bool littlebear_operation_connection_scope(unsigned op) {
  return op == lb_op_heartbeat;
}
static inline bool littlebear_operation_empty_payload(unsigned op) {
  return op == lb_op_close_channel || op == lb_op_heartbeat;
}

/* Parsed envelope views expire when the receive buffer is returned. Operations
 * copy any payload they retain; signed_bytes is the exact original signed prefix. */
typedef struct LittlebearRequest {
  uint32_t id, channel;
  uint8_t op;
  LittlebearBytes public_key, payload;
  uint64_t epoch, revision;
  LittlebearBytes challenge, signature, signed_bytes;
  uint64_t sequence;
  bool session; /* Set only by the transport-bound proof parser. */
} LittlebearRequest;

/* Response statuses. A challenge flag may accompany an opening response. */
typedef enum LittlebearReplyStatus {
  lb_status_ok = 0, lb_status_retry = 1, lb_status_rejected = 2,
  lb_status_absent = 3, lb_status_namespace_changed = 4,
  lb_status_record_changes = 5, lb_status_reconcile_required = 6, lb_status_presence = 7
} LittlebearReplyStatus;
typedef enum LittlebearReplyKind { lb_reply_response, lb_reply_event, lb_reply_silent } LittlebearReplyKind;
static inline bool littlebear_reply_valid(const LittlebearBuffer *reply) {
  return !reply->failed && reply->size >= LB_REPLY_HEADER_BYTES;
}

/* Records borrow the request payload until the server consumes this effect. */
typedef struct LittlebearPublication {
  uint64_t before, after, epoch, fingerprint;
  LittlebearBytes records;
} LittlebearPublication;

/* Application peer state is independent of sockets, io_uring and WebSockets. */
typedef struct LittlebearSubscription LittlebearSubscription;
typedef struct LittlebearSharedUpdate LittlebearSharedUpdate;
typedef struct LittlebearAuth {
  uint8_t challenge[LB_CHALLENGE_BYTES];
  uint64_t sequence;
  bool issued, pushing, authenticated;
} LittlebearAuth;
typedef struct LittlebearChannel {
  uint32_t id;
  uint8_t name[LB_NAMESPACE_BYTES];
  LittlebearAuth auth;
  uint64_t announced;
  bool subscribed, known, optimistic, needs_reconcile;
  struct LittlebearSubscription *subscription;
} LittlebearChannel;
typedef struct LittlebearPeer {
  LittlebearChannel *channels;
  size_t channel_count, channel_capacity, active;
  ContainersMap channel_index;
  bool closing;
  LittlebearSubscription *dirty_head, *dirty_tail;
  LittlebearSharedUpdate *output_update;
  uint8_t output_header[12];
  size_t delivery_bytes;
  void *context; /* opaque scheduler-owned identity */
} LittlebearPeer;
#endif
