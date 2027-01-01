#ifndef LITTLEBEAR_CLIENT_CONNECTIONS_H
#define LITTLEBEAR_CLIENT_CONNECTIONS_H
#include "containers_map.h"
#include "littlebear_models.h"
#include "littlebear_request_lifetime.h"
#include "littlebear_subscriber_delivery.h"
#include <sys/socket.h>
#include <sys/uio.h>
typedef struct LittlebearClient LittlebearClient;
typedef enum {
  op_accept, op_receive, op_send, op_file, op_cancel_receive, op_cancel_send,
  op_cancel_accept
} LittlebearOperation;
typedef struct LittlebearCompletion {
  LittlebearOperation kind;
  LittlebearClient *owner;
  LittlebearStoreRequest *io;
} LittlebearCompletion;
typedef struct LittlebearClientQueue {
  LittlebearClient *head, *tail;
} LittlebearClientQueue;
struct LittlebearClient {
  int fd;
  bool closing, receiving, sending, cancelling_receive, cancelling_send,
      cancelled_receive, cancelled_send;
  bool body, task_active, tls_bound, awaiting_binding;
  uint8_t binding[LB_BINDING_BYTES];
  uint8_t header[4];
  size_t received, sent;
  LittlebearBuffer input, output;
  struct LittlebearWebsocket *websocket;
  size_t websocket_bytes;
  uint8_t websocket_prefix[10];
  size_t websocket_prefix_size;
  struct iovec output_vectors[3];
  struct msghdr output_message;
  LittlebearTask task;
  LittlebearPeer peer;
  uint32_t request_id, channel_id;
  LittlebearCompletion receive, send, file, cancel_receive, cancel_send;
  LittlebearCompletion *extra_files;
  size_t file_capacity, file_pending;
  uint64_t deadline;
  size_t timer_index, accounted;
  LittlebearClient *free_next, *live_prev, *live_next, *queue_prev, *queue_next;
  LittlebearClientQueue *queue;
  /* Separate links: notifications and timeout/close wakeups must not reorder
   * the capacity FIFO or let a queued writer bypass older waiters. */
  LittlebearClient *storage_prev, *storage_next;
  bool storage_queued;
};
enum { LB_CLIENT_SLAB = 128, LB_BUFFER_CLASSES = 19 };
typedef struct LittlebearClientSlab {
  struct LittlebearClientSlab *next;
  LittlebearClient slots[LB_CLIENT_SLAB];
} LittlebearClientSlab;
typedef struct LittlebearBufferLink { struct LittlebearBufferLink *next; } LittlebearBufferLink;
typedef struct LittlebearBufferPool {
  LittlebearBufferLink *bins[LB_BUFFER_CLASSES];
  size_t allocated, cached;
} LittlebearBufferPool;
typedef struct LittlebearConnections {
  LittlebearClientSlab *slabs;
  LittlebearClient *free, *live;
  size_t count, slab_count, client_bytes;
  LittlebearClientQueue ready, submission_wait;
  LittlebearClient *storage_head, *storage_tail;
  size_t storage_wait_count;
  LittlebearClient **timers;
  size_t timer_count, timer_capacity;
  LittlebearBufferPool *buffers; /* borrowed from server lifetime */
  size_t memory_budget;
  LittlebearSubscribers *subscribers; /* borrowed from server lifetime */
} LittlebearConnections;

static inline bool littlebear_connection_delivery_reserve(void *context, size_t bytes);
static inline void littlebear_connection_delivery_wake(void *context, LittlebearPeer *peer);
static inline size_t littlebear_client_output_size(const LittlebearClient *c) {
  return c->websocket_prefix_size +
      (c->peer.output_update ? sizeof(c->peer.output_header) + c->peer.output_update->size : c->output.size);
}

static inline void littlebear_client_init(LittlebearClient *c) {
  memset(c, 0, sizeof(*c));
  c->fd = -1;
  c->peer.context = c;
  c->peer.active = c->timer_index = SIZE_MAX;
  c->receive = (LittlebearCompletion){op_receive, c, NULL};
  c->send = (LittlebearCompletion){op_send, c, NULL};
  c->file = (LittlebearCompletion){op_file, c, NULL};
  c->cancel_receive = (LittlebearCompletion){op_cancel_receive, c, NULL};
  c->cancel_send = (LittlebearCompletion){op_cancel_send, c, NULL};
}
static inline void littlebear_queue_remove(LittlebearClient *c) {
  LittlebearClientQueue *q = c->queue;
  if (!q) return;
  if (c->queue_prev) c->queue_prev->queue_next = c->queue_next;
  else q->head = c->queue_next;
  if (c->queue_next) c->queue_next->queue_prev = c->queue_prev;
  else q->tail = c->queue_prev;
  c->queue = NULL;
  c->queue_prev = c->queue_next = NULL;
}
static inline void littlebear_queue_push(LittlebearClientQueue *q, LittlebearClient *c) {
  if (c->queue == q) return;
  littlebear_queue_remove(c);
  c->queue = q;
  c->queue_prev = q->tail;
  if (q->tail) q->tail->queue_next = c;
  else q->head = c;
  q->tail = c;
}
static inline LittlebearClient *littlebear_queue_pop(LittlebearClientQueue *q) {
  LittlebearClient *c = q->head;
  if (c) littlebear_queue_remove(c);
  return c;
}
static inline void littlebear_storage_wait_remove(LittlebearConnections *s, LittlebearClient *c) {
  if (!c->storage_queued) return;
  if (c->storage_prev) c->storage_prev->storage_next = c->storage_next;
  else s->storage_head = c->storage_next;
  if (c->storage_next) c->storage_next->storage_prev = c->storage_prev;
  else s->storage_tail = c->storage_prev;
  c->storage_prev = c->storage_next = NULL;
  c->storage_queued = false;
  --s->storage_wait_count;
}
static inline void littlebear_storage_wait_push(LittlebearConnections *s, LittlebearClient *c) {
  littlebear_queue_remove(c);
  if (c->storage_queued) return;
  c->storage_queued = true;
  c->storage_prev = s->storage_tail;
  if (s->storage_tail) s->storage_tail->storage_next = c;
  else s->storage_head = c;
  s->storage_tail = c;
  ++s->storage_wait_count;
}
static inline LittlebearClient *littlebear_storage_wait_pop(LittlebearConnections *s) {
  LittlebearClient *c = s->storage_head;
  if (c) {
    littlebear_storage_wait_remove(s, c);
    littlebear_queue_remove(c);
  }
  return c;
}
/* Run the oldest waiter immediately while capacity is free. No speculative
 * wake-all or reservations: it prepares its I/O before new work can take a slot. */
static inline LittlebearClient *littlebear_connection_next(LittlebearConnections *s, const LittlebearStore *store) {
  if (s->storage_head && store->pending_count < store->pending_limit)
    return littlebear_storage_wait_pop(s);
  return littlebear_queue_pop(&s->ready);
}
static inline void littlebear_timer_place(LittlebearConnections *s, size_t i, LittlebearClient *c) {
  s->timers[i] = c;
  c->timer_index = i;
}
static inline void littlebear_timer_fix(LittlebearConnections *s, size_t i) {
  LittlebearClient *c = s->timers[i];
  while (i && s->timers[(i - 1) / 2]->deadline > c->deadline) {
    littlebear_timer_place(s, i, s->timers[(i - 1) / 2]);
    i = (i - 1) / 2;
  }
  while (i < s->timer_count / 2) {
    size_t child = i * 2 + 1;
    if (child + 1 < s->timer_count &&
        s->timers[child + 1]->deadline < s->timers[child]->deadline) ++child;
    if (s->timers[child]->deadline >= c->deadline) break;
    littlebear_timer_place(s, i, s->timers[child]);
    i = child;
  }
  littlebear_timer_place(s, i, c);
}
static inline void littlebear_timer_remove(LittlebearConnections *s, LittlebearClient *c) {
  size_t i = c->timer_index;
  if (i == SIZE_MAX) return;
  --s->timer_count;
  if (i != s->timer_count) {
    littlebear_timer_place(s, i, s->timers[s->timer_count]);
    littlebear_timer_fix(s, i);
  }
  c->timer_index = SIZE_MAX;
}
static inline void littlebear_timer_touch(LittlebearConnections *s, LittlebearClient *c, uint64_t deadline) {
  c->deadline = deadline;
  if (c->timer_index == SIZE_MAX) {
    /* Capacity is reserved before admitting the connection. */
    assert(s->timer_count < s->timer_capacity);
    littlebear_timer_place(s, s->timer_count++, c);
  }
  littlebear_timer_fix(s, c->timer_index);
}
static inline size_t littlebear_connection_memory(const LittlebearConnections *s);
static inline void littlebear_buffers_trim(LittlebearBufferPool *p);
static inline LittlebearClient *littlebear_connection_take(LittlebearConnections *s) {
  LittlebearClient *c;
  size_t needed = s->free ? 0 : sizeof(LittlebearClientSlab);
  if (s->count == s->timer_capacity) {
    size_t capacity = s->timer_capacity ? s->timer_capacity : 8;
    if (s->timer_capacity && capacity > SIZE_MAX / 2) return NULL;
    if (s->timer_capacity) capacity *= 2;
    if (capacity > SIZE_MAX / sizeof(LittlebearClient *)) return NULL;
    needed += (capacity - s->timer_capacity) * sizeof(LittlebearClient *);
  }
  if (littlebear_connection_memory(s) > s->memory_budget ||
      needed > s->memory_budget - littlebear_connection_memory(s)) littlebear_buffers_trim(s->buffers);
  if (littlebear_connection_memory(s) > s->memory_budget ||
      needed > s->memory_budget - littlebear_connection_memory(s)) return NULL;
  if (!containers_array_reserve(&s->timers, &s->timer_capacity, s->count + 1,
                        sizeof(*s->timers))) return NULL;
  if (!s->free) {
    LittlebearClientSlab *slab = malloc(sizeof(*slab));
    if (!slab) return NULL;
    slab->next = s->slabs;
    s->slabs = slab;
    ++s->slab_count;
    for (size_t i = 0; i < LB_CLIENT_SLAB; ++i) {
      littlebear_client_init(&slab->slots[i]);
      slab->slots[i].free_next = s->free;
      s->free = &slab->slots[i];
    }
  }
  c = s->free;
  s->free = c->free_next;
  c->free_next = NULL;
  c->live_next = s->live;
  if (s->live) s->live->live_prev = c;
  s->live = c;
  ++s->count;
  return c;
}
static inline void littlebear_connection_release(LittlebearConnections *s, LittlebearClient *c) {
  assert(!c->receiving && !c->sending && !c->file_pending &&
         !c->cancelling_receive && !c->cancelling_send && !c->peer.dirty_head &&
         !c->peer.output_update && !c->peer.delivery_bytes);
  littlebear_queue_remove(c);
  littlebear_storage_wait_remove(s, c);
  littlebear_timer_remove(s, c);
  if (c->live_prev) c->live_prev->live_next = c->live_next;
  else s->live = c->live_next;
  if (c->live_next) c->live_next->live_prev = c->live_prev;
  s->client_bytes -= c->accounted;
  --s->count;
  littlebear_client_init(c);
  c->free_next = s->free;
  s->free = c;
}
static inline size_t littlebear_buffer_class_size(size_t i) {
  return i == LB_BUFFER_CLASSES - 1 ? LB_MAX_FRAME + 4 : (size_t)64 << i;
}
static inline size_t littlebear_buffer_class(size_t size) {
  size_t i = 0;
  while (i + 1 < LB_BUFFER_CLASSES && littlebear_buffer_class_size(i) < size) ++i;
  return i;
}
static inline void littlebear_buffer_return(LittlebearBufferPool *p, LittlebearBuffer *b) {
  if (b->data) {
    size_t i = littlebear_buffer_class(b->capacity);
    assert(b->capacity == littlebear_buffer_class_size(i));
    if (p->cached + b->capacity <= 8 * 1024 * 1024) {
      LittlebearBufferLink *node = (LittlebearBufferLink *)b->data;
      node->next = p->bins[i];
      p->bins[i] = node;
      p->cached += b->capacity;
    } else {
      p->allocated -= b->capacity;
      free(b->data);
    }
  }
  memset(b, 0, sizeof(*b));
}
static inline void littlebear_buffers_trim(LittlebearBufferPool *p) {
  for (size_t i = 0; i < LB_BUFFER_CLASSES; ++i) {
    LittlebearBufferLink *node;
    while ((node = p->bins[i])) {
      p->bins[i] = node->next;
      p->allocated -= littlebear_buffer_class_size(i);
      free(node);
    }
  }
  p->cached = 0;
}
static inline size_t littlebear_connection_memory(const LittlebearConnections *s) {
  return s->slab_count * sizeof(LittlebearClientSlab) + s->timer_capacity * sizeof(LittlebearClient *) +
      s->client_bytes + s->buffers->allocated + littlebear_subscriber_memory(s->subscribers);
}
static inline bool littlebear_connection_budget(LittlebearConnections *s) {
  if (littlebear_connection_memory(s) <= s->memory_budget) return true;
  littlebear_buffers_trim(s->buffers);
  return littlebear_connection_memory(s) <= s->memory_budget;
}
static inline bool littlebear_buffer_borrow(LittlebearConnections *s, LittlebearBuffer *b, size_t size) {
  size_t i = littlebear_buffer_class(size), capacity = littlebear_buffer_class_size(i);
  LittlebearBufferPool *p = s->buffers;
  assert(!b->data);
  if (size > LB_MAX_FRAME + 4) return false;
  if (!littlebear_connection_budget(s)) return false;
  if (p->bins[i]) {
    LittlebearBufferLink *node = p->bins[i];
    p->bins[i] = node->next;
    p->cached -= capacity;
    b->data = (uint8_t *)node;
  } else {
    if (littlebear_connection_memory(s) > s->memory_budget ||
        capacity > s->memory_budget - littlebear_connection_memory(s)) littlebear_buffers_trim(p);
    if (littlebear_connection_memory(s) > s->memory_budget ||
        capacity > s->memory_budget - littlebear_connection_memory(s)) return false;
    b->data = malloc(capacity);
    if (!b->data) return false;
    p->allocated += capacity;
  }
  b->capacity = capacity;
  return true;
}
static inline void littlebear_connection_account(LittlebearConnections *s, LittlebearClient *c) {
  size_t bytes = c->websocket_bytes + c->peer.channel_capacity * sizeof(LittlebearChannel) +
      c->peer.channel_index.capacity * sizeof(ContainersPair) + c->peer.channel_index.buckets * sizeof(uint32_t) +
      c->task.payload.capacity + c->task.reply.capacity + c->task.state_bytes +
      c->task.pending.extra_count * sizeof(LittlebearStoreRequest) + c->file_capacity * sizeof(LittlebearCompletion);
  s->client_bytes -= c->accounted;
  s->client_bytes += bytes;
  c->accounted = bytes;
}
static inline void littlebear_connections_destroy(LittlebearConnections *s) {
  assert(!s->count && !s->subscribers->watch_count && !s->subscribers->subscription_count);
  assert(!s->storage_wait_count && !s->storage_head && !s->storage_tail);
  assert(!s->subscribers->update_bytes && !s->subscribers->delivery_count);
  while (s->slabs) {
    LittlebearClientSlab *next = s->slabs->next;
    free(s->slabs);
    s->slabs = next;
  }
  free(s->timers);
  memset(s, 0, sizeof(*s));
}
static inline bool littlebear_connection_delivery_reserve(void *context, size_t bytes) {
  LittlebearConnections *s = context;
  if (littlebear_connection_memory(s) > s->memory_budget ||
      bytes > s->memory_budget - littlebear_connection_memory(s)) littlebear_buffers_trim(s->buffers);
  return littlebear_connection_memory(s) <= s->memory_budget && bytes <= s->memory_budget - littlebear_connection_memory(s);
}
static inline void littlebear_connection_delivery_wake(void *context, LittlebearPeer *peer) {
  LittlebearConnections *s = context;
  LittlebearClient *c = peer->context;
  if (!c->closing) littlebear_queue_push(&s->ready, c);
}
#endif
