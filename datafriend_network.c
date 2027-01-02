#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_network.h"
#ifndef DATAFRIEND_CLOCK_GETTIME
#define DATAFRIEND_CLOCK_GETTIME clock_gettime
#endif
#include "datafriend_namespace.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
enum { FRAME_LIMIT = 8 * 1024 * 1024, QUEUE_LIMIT = 2 * FRAME_LIMIT };
typedef enum { IDLE, START, RECONCILE, APPLY, SUBSCRIBE, FETCH } DatafriendPhase;
typedef struct DatafriendResponse {
  uint32_t request, channel;
  uint8_t status;
  uint64_t epoch, revision;
  DatafriendBytes challenge, payload;
} DatafriendResponse;
typedef struct DatafriendIncoming {
  struct DatafriendIncoming *next;
  size_t size;
  uint64_t queued_at;
  uint8_t data[];
} DatafriendIncoming;
typedef struct DatafriendChannel {
  DatafriendDatabase *ns;
  uint32_t id;
  void *signer;
  uint8_t key[32];
  DatafriendPublication publish;
  void *context;
  DatafriendPhase state;
  uint32_t request;
  uint64_t sent, started, presence_sent, presence_at;
  uint64_t epoch, revision, sequence, pushed, snapshot;
  uint8_t challenge[32];
  bool challenged, absent, subscribed, final_page, superseded, optimistic;
  unsigned rounds;
  DatafriendIncoming *opening_head, *opening_tail;
  size_t opening_bytes;
} DatafriendChannel;
typedef struct DatafriendOutgoing {
  struct DatafriendOutgoing *next;
  DatafriendWriter data;
  uint32_t request;
} DatafriendOutgoing;
struct DatafriendNetwork {
  struct sockaddr_storage address;
  socklen_t address_size;
  DatafriendChannel *channels;
  size_t count, capacity, next_channel;
  ContainersMap channel_index;
  uint32_t next_channel_id;
  bool pumping, presence;
  uint64_t pump_started_us;
  int fd;
  bool connecting, enabled, measuring;
  uint32_t next_request, heartbeat;
  DatafriendWriter input;
  DatafriendOutgoing *head, *tail;
  size_t offset, queued;
  ContainersMap timings;
  DatafriendRequestTiming *samples;
  size_t sample_count;
  uint64_t retry, connected_at, last_ping, heartbeat_sent, heartbeat_interval;
  unsigned failures;
  char error[256];
  DatafriendNetworkStats stats;
};
typedef DatafriendNetwork DatafriendInternalNetwork;
static uint64_t datafriend_now_us(void) {
  struct timespec t;
  DATAFRIEND_CLOCK_GETTIME(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
static bool datafriend_network_set_error(DatafriendInternalNetwork *n, const char *message) {
  snprintf(n->error, sizeof(n->error), "%s", message ? message : "Datafriend network failure");
  return false;
}
static bool datafriend_network_memory(DatafriendInternalNetwork *n, bool ok) { return ok || datafriend_network_set_error(n, "out of memory"); }
static bool datafriend_native(DatafriendInternalNetwork *n, DatafriendChannel *c, unsigned op, DatafriendBytes packet, DatafriendWriter *out) {
  uint64_t start = datafriend_now_us();
  bool ok = datafriend_sync(c->ns, op, packet, out);
  n->stats.reconcile_us += datafriend_now_us() - start;
  return ok || datafriend_network_set_error(n, c->ns->error);
}
static DatafriendIncoming *datafriend_pop_opening(DatafriendChannel *c) {
  DatafriendIncoming *b = c->opening_head;
  if (b) {
    c->opening_head = b->next;
    if (!c->opening_head)
      c->opening_tail = NULL;
    c->opening_bytes -= sizeof(*b) + b->size;
  }
  return b;
}
static void datafriend_clear_openings(DatafriendChannel *c) {
  DatafriendIncoming *b;
  while ((b = datafriend_pop_opening(c)) != NULL)
    free(b);
}
static void datafriend_reset(DatafriendInternalNetwork *n) {
  if (n->fd >= 0)
    close(n->fd);
  n->fd = -1;
  n->connecting = false;
  n->heartbeat = 0;
  n->input.size = 0;
  n->input.failed = false;
  while (n->head) {
    DatafriendOutgoing *b = n->head;
    n->head = b->next;
    datafriend_writer_free(&b->data);
    free(b);
  }
  n->tail = NULL;
  for (size_t i = 0; i < n->timings.size; ++i)
    free((void *)n->timings.items[i].value);
  containers_map_clear(&n->timings);
  n->offset = n->queued = 0;
  for (size_t i = 0; i < n->count; ++i) {
    DatafriendChannel *c = n->channels + i;
    datafriend_sync_cancel(c->ns);
    c->state = IDLE;
    c->request = 0;
    c->pushed = UINT64_MAX;
    c->subscribed = false;
    if (c->signer) {
      c->presence_sent = 0;
      c->presence_at = 0;
    }
    datafriend_clear_openings(c);
    c->superseded = false; /* Challenges are reset at the ordered start barrier. */
  }
}
static void datafriend_network_fail(DatafriendInternalNetwork *n) {
  datafriend_reset(n);
  unsigned shift = n->failures < 7 ? n->failures : 7;
  if (n->failures < UINT_MAX)
    ++n->failures;
  n->retry = datafriend_now_us() + (UINT64_C(250000) << shift);
}
static bool datafriend_connect_socket(DatafriendInternalNetwork *n) {
  n->fd = socket(n->address.ss_family, SOCK_STREAM, 0);
  if (n->fd < 0)
    return datafriend_network_set_error(n, "socket failed");
  if (fcntl(n->fd, F_SETFL, O_NONBLOCK) < 0)
    return datafriend_network_set_error(n, "nonblocking socket failed");
  int yes = 1;
  setsockopt(n->fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
#ifdef SO_NOSIGPIPE
  setsockopt(n->fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
  n->connected_at = datafriend_now_us();
  int rc = connect(n->fd, (struct sockaddr *)&n->address, n->address_size);
  if (rc < 0 && errno != EINPROGRESS)
    return datafriend_network_set_error(n, strerror(errno));
  n->connecting = true;
  return true;
}
static bool datafriend_send_request(DatafriendInternalNetwork *n, uint32_t id, DatafriendChannel *c, uint8_t op, DatafriendBytes payload,
                         uint32_t *request_out) {
  if (!n->next_request)
    return datafriend_network_set_error(n, "request counter exhausted");
  uint32_t request = n->next_request++;
  DatafriendWriter w = {0};
  DatafriendOutgoing *frame = NULL;
  bool ok = false;
#ifdef LB_MEMBER_IDS
  datafriend_append(&w, "LBS\10", 4);
#else
  datafriend_append(&w, "LBS\6", 4);
#endif
  datafriend_u32(&w, request);
  datafriend_u32(&w, id);
  datafriend_u8(&w, op);
  datafriend_blob(&w, c ? datafriend_span(c->key, 32) : datafriend_span(NULL, 0));
  datafriend_u64(&w, c ? c->epoch : 0);
  // An opening has no prior version. Request a challenge even when
  // durable records already match so transient-only edits can follow.
  datafriend_u64(&w, op == 0 && n->presence ? UINT64_MAX : (c ? c->revision : 0));
  datafriend_blob(&w, payload);
  if (op == 3 || op == 6 || op == 9) {
    if (!c || !c->signer || !c->challenged) {
      datafriend_network_set_error(n, "missing owner challenge");
      goto done;
    }
    datafriend_append(&w, c->challenge, 32);
    datafriend_u64(&w, c->sequence++);
    if (!datafriend_network_memory(n, !w.failed))
      goto done;
    uint64_t start = datafriend_now_us();
    DatafriendBuffer signature = {0};
    int rc = datafriend_identity_sign(c->signer, w.data, w.size, &signature);
    n->stats.sign_us += datafriend_now_us() - start;
    if (rc) {
      free(signature.data);
      datafriend_network_set_error(n, "owner signing failed");
      goto done;
    }
    datafriend_append(&w, signature.data, signature.size);
    free(signature.data);
    ++n->stats.signed_batches;
  }
  if (!datafriend_network_memory(n, !w.failed))
    goto done;
  if (w.size > FRAME_LIMIT || n->queued > QUEUE_LIMIT - 4 - w.size) {
    datafriend_network_set_error(n, "network frame or queue limit");
    goto done;
  }
  frame = DATAFRIEND_CALLOC(1, sizeof(*frame));
  if (!datafriend_network_memory(n, frame != NULL))
    goto done;
  frame->request = request;
  datafriend_blob(&frame->data, datafriend_written(&w));
  if (!datafriend_network_memory(n, !frame->data.failed))
    goto done;
  if (op != 9 && n->measuring && n->sample_count + n->timings.size < 4096) {
    DatafriendRequestTiming *sample = DATAFRIEND_CALLOC(1, sizeof(*sample));
    if (!datafriend_network_memory(n, sample != NULL))
      goto done;
    sample->request = request;
    sample->channel = id;
    sample->operation = op;
    sample->snapshot_revision = c && c->signer ? c->snapshot : 0;
    sample->enqueued_us = datafriend_now_us();
    if (!containers_map_put(&n->timings, request, (uintptr_t)sample)) {
      free(sample);
      datafriend_network_set_error(n, "out of memory");
      goto done;
    }
  }
  n->queued += frame->data.size;
  if (n->tail)
    n->tail->next = frame;
  else
    n->head = frame;
  n->tail = frame;
  frame = NULL;
  ++n->stats.requests;
  if (c && op != 6 && op != 9) {
    c->request = request;
    c->sent = datafriend_now_us();
  }
  if (request_out)
    *request_out = request;
  ok = true;
done:
  if (frame) {
    datafriend_writer_free(&frame->data);
    free(frame);
  }
  datafriend_writer_free(&w);
  return ok;
}
static bool datafriend_parse(DatafriendInternalNetwork *n, DatafriendBytes b, DatafriendResponse *out) {
  DatafriendReader r = {b, false};
  out->request = datafriend_read32(&r);
  out->channel = datafriend_read32(&r);
  unsigned flags = datafriend_read8(&r);
  out->status = flags & 127;
  out->epoch = datafriend_read64(&r);
  out->revision = datafriend_read64(&r);
  out->challenge = flags & 128 ? datafriend_take(&r, 32) : datafriend_span(NULL, 0);
  out->payload = r.data;
  return !r.failed || datafriend_network_set_error(n, "invalid response");
}
static void datafriend_finish(DatafriendInternalNetwork *n, DatafriendChannel *c) {
  datafriend_sync_cancel(c->ns);
  c->state = IDLE;
  if (c->signer)
    c->pushed = c->snapshot;
  ++n->stats.exchanges;
  n->failures = 0;
  n->error[0] = 0;
}
static bool datafriend_transfer(DatafriendInternalNetwork *n, uint32_t id, DatafriendChannel *c) {
  DatafriendWriter w = {0};
  bool ok = false;
  if (c->signer) {
    if (!datafriend_native(n, c, 2, datafriend_span(NULL, 0), &w))
      goto done;
    DatafriendReader r = {datafriend_written(&w), false};
    if (!datafriend_read32(&r) && !c->absent) {
      datafriend_finish(n, c);
      ok = true;
      goto done;
    }
    c->state = APPLY;
    ok = datafriend_send_request(n, id, c, 3, datafriend_written(&w), NULL);
  } else {
    if (!datafriend_native(n, c, 3, datafriend_span(NULL, 0), &w))
      goto done;
    c->final_page = w.data[0] == 1;
    c->state = FETCH;
    ok = datafriend_send_request(n, id, c, 2, datafriend_span(w.data + 1, w.size - 1), NULL);
  }
done:
  datafriend_writer_free(&w);
  return ok;
}
static bool datafriend_reconcile(DatafriendInternalNetwork *n, uint32_t id, DatafriendChannel *c, DatafriendBytes packet) {
  if (packet.size == 4)
    return datafriend_transfer(n, id, c);
  if (++c->rounds > 128)
    return datafriend_network_set_error(n, "reconciliation round limit");
  c->state = RECONCILE;
  return datafriend_send_request(n, id, c, 1, packet, NULL);
}
static bool datafriend_native_round(DatafriendInternalNetwork *n, uint32_t id, DatafriendChannel *c, unsigned op, DatafriendBytes packet) {
  DatafriendWriter w = {0};
  bool ok = datafriend_native(n, c, op, packet, &w) && datafriend_reconcile(n, id, c, datafriend_written(&w));
  datafriend_writer_free(&w);
  return ok;
}
static bool datafriend_publish(DatafriendInternalNetwork *n, DatafriendChannel *c, DatafriendBytes bytes) {
  /* Watch callbacks can append channels and relocate c. Capture everything
   * needed before dispatch; publication is the final action of an apply. */
  DatafriendDatabase *ns = c->ns;
  DatafriendPublication callback = c->publish;
  void *context = c->context;
  datafriend_notify(ns, bytes);
  if (!callback)
    return true;
  DatafriendReader r = {bytes, false};
  uint32_t count = datafriend_count(&r, 8);
  uint64_t local[64], *ids = count <= 64 ? local : DATAFRIEND_MALLOC((size_t)count * sizeof(*ids));
  if (!datafriend_network_memory(n, ids != NULL))
    return false;
  for (uint32_t i = 0; i < count; ++i)
    ids[i] = datafriend_read64(&r);
  bool ok = datafriend_end(&r);
  if (ok)
    callback(context, ids, count);
  else
    datafriend_network_set_error(n, "invalid publication");
  if (ids != local)
    free(ids);
  return ok;
}
#include "datafriend_presence.h"
static bool datafriend_open_response(DatafriendInternalNetwork *n, uint32_t id, DatafriendChannel *c, DatafriendResponse r) {
  if (r.challenge.size)
    return datafriend_network_set_error(n, "challenge on replica");
  datafriend_sync_cancel(c->ns);
  c->state = IDLE;
  c->superseded = false;
  if (r.status == 3 || (r.status == 1 && !r.payload.size))
    return true;
  c->epoch = r.epoch;
  c->revision = r.revision;
  c->started = datafriend_now_us();
  c->rounds = 0;
  if (r.status == 5) {
    DatafriendWriter changes = {0};
    bool mismatch = false;
    uint64_t start = datafriend_now_us();
    bool ok = datafriend_sync_apply_delta(c->ns, r.payload, &changes, &mismatch);
    n->stats.apply_us += datafriend_now_us() - start;
    if (!ok) {
      datafriend_writer_free(&changes);
      datafriend_network_set_error(n, c->ns->error);
      datafriend_notify_reset(c->ns);
      return false;
    }
    if (!mismatch) {
      ++n->stats.optimistic_publications;
      datafriend_finish(n, c);
      ok = datafriend_publish(n, c, datafriend_written(&changes));
      datafriend_writer_free(&changes);
      return ok;
    }
    datafriend_writer_free(&changes);
    ++n->stats.optimistic_fallbacks;
    return datafriend_native_round(n, id, c, 0, datafriend_span(NULL, 0));
  }
  if (r.status != 0 && r.status != 1 && r.status != 4)
    return datafriend_network_set_error(n, "invalid subscription opening");
  return datafriend_native_round(n, id, c, 5, r.payload);
}
static bool datafriend_save_opening(DatafriendInternalNetwork *n, DatafriendChannel *c, DatafriendBytes packet) {
  DatafriendResponse r;
  if (!datafriend_parse(n, packet, &r))
    return false;
  if (packet.size > FRAME_LIMIT)
    return datafriend_network_set_error(n, "subscription frame limit");
  bool replace = r.status != 5;
  if (c->opening_tail) {
    DatafriendResponse old;
    if (!datafriend_parse(n, datafriend_span(c->opening_tail->data, c->opening_tail->size), &old))
      return false;
    if (old.epoch == r.epoch && old.revision > r.revision)
      return true;
    replace = replace || old.epoch != r.epoch;
  }
  size_t bytes = sizeof(DatafriendIncoming) + packet.size;
  /* Preserve dependent deltas in wire order. A fresh reconciliation opening
   * replaces the old chain. Bound each channel's queue including node storage;
   * on overflow retain only the newest update and let fingerprint verification
   * select reconciliation if the missing predecessors were necessary. */
  if (replace || c->opening_bytes > QUEUE_LIMIT - bytes)
    datafriend_clear_openings(c);
  DatafriendIncoming *b = DATAFRIEND_MALLOC(bytes);
  if (!datafriend_network_memory(n, b != NULL))
    return false;
  b->next = NULL;
  b->size = packet.size;
  b->queued_at = n->pumping ? n->pump_started_us : datafriend_now_us();
  memcpy(b->data, packet.data, packet.size);
  if (c->opening_tail)
    c->opening_tail->next = b;
  else
    c->opening_head = b;
  c->opening_tail = b;
  c->opening_bytes += bytes;
  if (c->request)
    c->superseded = true;
  return true;
}
static bool datafriend_receive(DatafriendInternalNetwork *n, DatafriendBytes packet) {
  DatafriendResponse r;
  if (!datafriend_parse(n, packet, &r))
    return false;
  ContainersPair *timing = containers_map_get(&n->timings, r.request);
  if (timing) {
    DatafriendRequestTiming *sample = (DatafriendRequestTiming *)timing->value;
    sample->elapsed_us = datafriend_now_us() - sample->enqueued_us;
    n->samples[n->sample_count++] = *sample;
    free(sample);
    containers_map_erase(&n->timings, r.request);
  }
  if (!r.channel) {
    if (r.request != n->heartbeat || r.status)
      return datafriend_network_set_error(n, "invalid heartbeat");
    n->heartbeat = 0;
    return true;
  }
  ContainersPair *entry = containers_map_get(&n->channel_index, r.channel);
  if (!entry) {
    /* IDs are never reused. Ignore already queued replies for detached namespaces. */
    if (!n->next_channel_id || r.channel < n->next_channel_id)
      return true;
    return datafriend_network_set_error(n, "unknown channel");
  }
  DatafriendChannel *c = n->channels + entry->value;
  if (!r.request) {
    if (r.status == 7 && !r.challenge.size && !r.epoch && !r.revision)
      return datafriend_receive_presence(n, c, r.payload);
    if (c->signer) {
      if (r.status != 6)
        return datafriend_network_set_error(n, "Littlebear rejected streamed update");
      ++n->stats.optimistic_fallbacks;
      if (!c->request) {
        datafriend_sync_cancel(c->ns);
        c->state = IDLE;
        c->pushed = UINT64_MAX;
      }
      return true;
    }
    if (r.status != 3 && r.status != 4 && r.status != 5)
      return datafriend_network_set_error(n, "invalid unsolicited opening");
    if (!datafriend_save_opening(n, c, packet))
      return false;
    return true;
  }
  if (r.request != c->request)
    return datafriend_network_set_error(n, "reply request mismatch");
  c->request = 0;
  n->stats.request_us += datafriend_now_us() - c->sent;
  ++n->stats.request_count;
  if (c->superseded) {
    datafriend_sync_cancel(c->ns);
    c->state = IDLE;
    c->superseded = false;
    ++n->stats.restarts;
    return true;
  }
  if (!c->signer && c->state == SUBSCRIBE) {
    c->subscribed = true;
    return datafriend_open_response(n, r.channel, c, r);
  }
  if (!c->signer &&
      (r.status == 1 || r.status == 3 || r.epoch != c->epoch || r.revision != c->revision)) {
    ++n->stats.restarts;
    datafriend_sync_cancel(c->ns);
    c->state = IDLE;
    if (r.status == 3 || r.payload.size)
      return datafriend_save_opening(n, c, packet);
    return true;
  }
  if (c->signer && r.status == 1) {
    ++n->stats.restarts;
    datafriend_sync_cancel(c->ns);
    c->state = IDLE;
    return true;
  }
  if (r.status && !(c->state == START && r.status == 3))
    return datafriend_network_set_error(n, "Littlebear rejected request");
  if (r.challenge.size) {
    if (!c->signer || c->challenged ||
        !(c->state == START || c->state == RECONCILE))
      return datafriend_network_set_error(n, "unexpected write challenge");
    memcpy(c->challenge, r.challenge.data, 32);
    c->challenged = true;
  }
  c->epoch = r.epoch;
  c->revision = r.revision;
  switch (c->state) {
  case START:
    c->absent = r.status == 3;
    return datafriend_native_round(n, r.channel, c, 1, r.payload);
  case RECONCILE:
    return datafriend_native_round(n, r.channel, c, 1, r.payload);
  case APPLY:
    c->absent = false;
    return datafriend_transfer(n, r.channel, c);
  case FETCH: {
    DatafriendWriter changes = {0};
    uint64_t start = datafriend_now_us();
    bool ok = datafriend_sync_apply(c->ns, r.payload, &changes);
    n->stats.apply_us += datafriend_now_us() - start;
    if (!ok) {
      datafriend_writer_free(&changes);
      datafriend_network_set_error(n, c->ns->error);
      datafriend_notify_reset(c->ns);
      return false;
    }
    if (c->final_page) {
      datafriend_finish(n, c);
      ok = datafriend_publish(n, c, datafriend_written(&changes));
    } else
      ok = datafriend_transfer(n, r.channel, c);
    datafriend_writer_free(&changes);
    return ok;
  }
  default:
    return datafriend_network_set_error(n, "unexpected response phase");
  }
}
static bool datafriend_io(DatafriendInternalNetwork *n, uint64_t deadline) {
  while (n->head && datafriend_now_us() < deadline) {
    DatafriendOutgoing *b = n->head;
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    ssize_t count = send(n->fd, b->data.data + n->offset, b->data.size - n->offset, flags);
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
      break;
    if (count < 0 && errno == EINTR)
      continue;
    if (count <= 0)
      return datafriend_network_set_error(n, "network send failed");
    n->stats.sent += (uint64_t)count;
    n->queued -= (size_t)count;
    n->offset += (size_t)count;
    if (n->offset == b->data.size) {
      ContainersPair *p = containers_map_get(&n->timings, b->request);
      if (p) {
        DatafriendRequestTiming *sample = (DatafriendRequestTiming *)p->value;
        sample->sent_us = datafriend_now_us();
        sample->queue_us = sample->sent_us - sample->enqueued_us;
        if (sample->operation == 6) {
          n->samples[n->sample_count++] = *sample;
          free(sample);
          containers_map_erase(&n->timings, b->request);
        }
      }
      n->head = b->next;
      if (!n->head)
        n->tail = NULL;
      datafriend_writer_free(&b->data);
      free(b);
      n->offset = 0;
    }
  }
  while (datafriend_now_us() < deadline) {
    if (n->input.size >= 4) {
      DatafriendReader r = {datafriend_written(&n->input), false};
      uint32_t size = datafriend_read32(&r);
      if (size < 25 || size > FRAME_LIMIT)
        return datafriend_network_set_error(n, "invalid frame length");
      if (n->input.size >= size + 4) {
        if (!datafriend_receive(n, datafriend_span(n->input.data + 4, size)))
          return false;
        n->input.size -= size + 4;
        if (n->input.size)
          memmove(n->input.data, n->input.data + size + 4, n->input.size);
        continue;
      }
    }
    uint8_t bytes[16384];
    ssize_t count = recv(n->fd, bytes, sizeof(bytes), 0);
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
      break;
    if (count < 0 && errno == EINTR)
      continue;
    if (count <= 0)
      return datafriend_network_set_error(n, "network disconnected");
    n->stats.received += (uint64_t)count;
    datafriend_append(&n->input, bytes, (size_t)count);
    if (!datafriend_network_memory(n, !n->input.failed))
      return false;
    if (n->input.size > FRAME_LIMIT + 16384)
      return datafriend_network_set_error(n, "receive buffer limit");
  }
  return true;
}
/* Called after ruling out an in-flight request. */
static bool datafriend_channel_ready(const DatafriendInternalNetwork *n, const DatafriendChannel *c) {
  if (!c->signer)
    return c->opening_head || (c->state == IDLE && !c->subscribed);
  return c->state == IDLE && c->ns->revision != c->pushed &&
         n->queued <= QUEUE_LIMIT - 512 * 1024;
}
static bool datafriend_pump(DatafriendInternalNetwork *n, uint64_t budget) {
  if (!n->enabled || !n->count)
    return true;
  uint64_t now = datafriend_now_us(), deadline = budget > UINT64_MAX - now ? UINT64_MAX : now + budget;
  if (n->fd < 0) {
    if (now < n->retry)
      return true;
    if (!datafriend_connect_socket(n))
      return false;
  }
  if (n->connecting) {
    struct pollfd p = {n->fd, POLLOUT, 0};
    int rc = poll(&p, 1, 0);
    if (rc < 0)
      return datafriend_network_set_error(n, "connect poll failed");
    if (!rc)
      return now >= n->connected_at && now - n->connected_at > 10000000
                 ? datafriend_network_set_error(n, "connect timeout")
                 : true;
    int e = 0;
    socklen_t size = sizeof(e);
    if (getsockopt(n->fd, SOL_SOCKET, SO_ERROR, &e, &size) || e)
      return datafriend_network_set_error(n, "connection refused/unavailable");
    n->connecting = false;
    ++n->stats.connections;
    n->last_ping = now;
    n->error[0] = 0;
  }
  if (!datafriend_io(n, deadline))
    return false;
  /* Visit channels round-robin, repeating while queued updates make progress.
   * A quiet pass stops immediately; a busy one shares the remaining budget
   * fairly. Callbacks may append channels, so only visit those present at entry. */
  size_t count = n->count;
  bool progressed = false;
  for (size_t visited = 0; visited < count || progressed; ++visited) {
    if (visited == count) {
      visited = 0;
      progressed = false;
    }
    size_t i = n->next_channel;
    n->next_channel = i + 1 == count ? 0 : i + 1;
    DatafriendChannel *c = n->channels + i;
    if (c->request) {
      if ((now >= c->sent && now - c->sent > 10000000) ||
          (now >= c->started && now - c->started > 30000000))
        return datafriend_network_set_error(n, "sync timeout");
      continue;
    }
    if (n->presence && c->signer && c->challenged && c->state == IDLE &&
        c->pushed == c->ns->revision && !n->head &&
        (c->presence_sent != c->ns->presence_revision || (c->presence_at && now >= c->presence_at)) &&
        datafriend_now_us() < deadline && !datafriend_send_presence(n, c, now))
      return false;
    if (!datafriend_channel_ready(n, c))
      continue;
    if (datafriend_now_us() >= deadline) {
      n->next_channel = i; /* Resume with the first unserved channel. */
      break;
    }
    uint32_t id = c->id;
    if (!c->signer && c->opening_head) {
      DatafriendResponse r;
      /* Detach before publishing: a callback may grow and relocate channels. */
      DatafriendIncoming *opening = datafriend_pop_opening(c);
      bool ok = datafriend_parse(n, datafriend_span(opening->data, opening->size), &r) &&
                datafriend_open_response(n, id, c, r);
      free(opening);
      if (!ok)
        return false;
      progressed = true;
      continue;
    }
    if (c->signer) {
      if (c->challenged) {
        DatafriendWriter delta = {0};
        bool available = false, ok = datafriend_sync_delta(c->ns, c->pushed, &delta, &available);
        if (!ok) {
          datafriend_writer_free(&delta);
          return datafriend_network_set_error(n, c->ns->error);
        }
        if (available) {
          c->snapshot = c->ns->revision;
          ok = datafriend_send_request(n, id, c, 6, datafriend_written(&delta), NULL);
          datafriend_writer_free(&delta);
          if (!ok)
            return false;
          c->optimistic = true;
          ++n->stats.optimistic_uploads;
          datafriend_finish(n, c);
          continue;
        }
        datafriend_writer_free(&delta);
      }
      c->epoch = c->revision = c->sequence = 0;
      c->challenged = false;
      c->rounds = 0;
      c->started = now;
      c->optimistic = false;
      c->state = START;
      c->snapshot = c->ns->revision;
      DatafriendWriter offer = {0};
      bool ok = datafriend_native(n, c, 0, datafriend_span(NULL, 0), &offer) &&
                datafriend_send_request(n, id, c, 0, datafriend_written(&offer), NULL);
      datafriend_writer_free(&offer);
      if (!ok)
        return false;
    } else {
      c->epoch = c->revision = 0;
      c->started = now;
      c->state = SUBSCRIBE;
      uint8_t delivery_mode = n->presence ? 2 : 1; /* Record batches with reconciliation fallback. */
      if (!datafriend_send_request(n, id, c, 8, datafriend_span(&delivery_mode, 1), NULL))
        return false;
    }
  }
  if (n->heartbeat && now >= n->heartbeat_sent && now - n->heartbeat_sent > 10000000)
    return datafriend_network_set_error(n, "heartbeat timeout");
  if (!n->heartbeat && now >= n->last_ping && now - n->last_ping > n->heartbeat_interval) {
    if (!datafriend_send_request(n, 0, NULL, 7, datafriend_span(NULL, 0), &n->heartbeat))
      return false;
    n->heartbeat_sent = n->last_ping = now;
  }
  return datafriend_io(n, deadline);
}
DatafriendNetwork *datafriend_network_open(const char *host, uint16_t port, DatafriendBuffer *out) {
  *out = (DatafriendBuffer){0};
  if (!host || !port) {
    datafriend_error(out, "invalid address or port");
    return NULL;
  }
  DatafriendInternalNetwork *n = DATAFRIEND_CALLOC(1, sizeof(*n));
  if (!n) {
    datafriend_error(out, "out of memory");
    return NULL;
  }
  n->fd = -1;
  n->enabled = true;
  n->next_request = 1;
  n->next_channel_id = 1;
  n->heartbeat_interval = 10000000;
  struct sockaddr_in *a = (struct sockaddr_in *)&n->address;
  a->sin_family = AF_INET;
  a->sin_port = htons(port);
  if (inet_pton(AF_INET, host, &a->sin_addr) == 1)
    n->address_size = sizeof(*a);
  else {
    struct sockaddr_in6 *a6 = (struct sockaddr_in6 *)&n->address;
    memset(a6, 0, sizeof(*a6));
    a6->sin6_family = AF_INET6;
    a6->sin6_port = htons(port);
    if (inet_pton(AF_INET6, host, &a6->sin6_addr) != 1) {
      free(n);
      datafriend_error(out, "network endpoint must be a numeric IP address");
      return NULL;
    }
    n->address_size = sizeof(*a6);
  }
  return n;
}
void datafriend_network_close(void *p) {
  DatafriendInternalNetwork *n = p;
  if (!n)
    return;
  n->pumping = true;
  for (size_t i = 0; i < n->count; ++i)
    datafriend_clear_presence(n, n->channels + i);
  datafriend_reset(n);
  datafriend_writer_free(&n->input);
  containers_map_free(&n->timings);
  for (size_t i = 0; i < n->count; ++i) {
    n->channels[i].ns->network_owner = NULL;
  }
  containers_map_free(&n->channel_index);
  free(n->channels);
  free(n->samples);
  free(n);
}
static uint32_t datafriend_attach(DatafriendInternalNetwork *n, DatafriendDatabase *s, void *signer, const char *hex,
                       DatafriendPublication callback, void *context, DatafriendBuffer *out) {
  *out = (DatafriendBuffer){0};
  const char *message = "invalid channel";
  if (!n || !s || s->client || !hex || (n->presence && !s->namespace_id))
    goto fail;
  if (!n->next_channel_id) {
    message = "channel IDs exhausted";
    goto fail;
  }
  if (s->network_owner) {
    message = "namespace already attached";
    goto fail;
  }
  if (strlen(hex) != 64 || s->scope->name_size != 64 || memcmp(s->scope->name, hex, 64)) {
    message = "namespace name must match public key";
    goto fail;
  }
  uint8_t key[32];
  for (unsigned i = 0; i < 64; i += 2) {
    unsigned v = 0;
    for (unsigned j = i; j < i + 2; ++j) {
      char c = hex[j];
      if (c >= '0' && c <= '9')
        v = v * 16 + (unsigned)(c - '0');
      else if (c >= 'a' && c <= 'f')
        v = v * 16 + (unsigned)(c - 'a' + 10);
      else {
        message = "invalid public key";
        goto fail;
      }
    }
    key[i / 2] = (uint8_t)v;
  }
  if (!containers_array_reserve_limit(&n->channels, &n->capacity, n->count + 1, sizeof(*n->channels),
                              UINT32_MAX)) {
    message = "out of memory";
    goto fail;
  }
  if (!containers_map_put(&n->channel_index, n->next_channel_id, n->count)) {
    message = "out of memory";
    goto fail;
  }
  DatafriendChannel *c = n->channels + n->count;
  memset(c, 0, sizeof(*c));
  c->ns = s;
  s->network_owner = n;
  c->id = n->next_channel_id++;
  c->signer = signer;
  c->publish = callback;
  c->context = context;
  c->pushed = UINT64_MAX;
  memcpy(c->key, key, 32);
  if (signer)
    datafriend_track(s);
  ++n->count;
  return c->id;
fail:
  datafriend_error(out, message);
  return 0;
}
uint32_t datafriend_network_push(void *n, void *ns, void *identity, DatafriendBuffer *out) {
  const uint8_t *key = datafriend_identity_public(identity);
  if (!key) {
    *out = (DatafriendBuffer){0};
    datafriend_error(out, "closed identity");
    return 0;
  }
  static const char digits[] = "0123456789abcdef";
  char hex[65];
  for (unsigned i = 0; i < 32; ++i) {
    hex[2 * i] = digits[key[i] >> 4];
    hex[2 * i + 1] = digits[key[i] & 15];
  }
  hex[64] = 0;
  return datafriend_attach(n, ns, identity, hex, NULL, NULL, out);
}
uint32_t datafriend_network_subscribe(void *n, void *ns, const char *key, DatafriendPublication cb, void *ctx,
                              DatafriendBuffer *out) {
  return datafriend_attach(n, ns, NULL, key, cb, ctx, out);
}
uint32_t datafriend_network_follow(DatafriendNetwork *n, DatafriendDatabase *s, DatafriendBuffer *out) {
  return datafriend_attach(n, s, NULL, s ? s->scope->name : NULL, NULL, NULL, out);
}
DatafriendStatus datafriend_network_detach(DatafriendNetwork *n, uint32_t id, DatafriendBuffer *out) {
  *out = (DatafriendBuffer){0};
  if (!n || n->pumping) {
    datafriend_error(out, "detach must run outside pump and callbacks");
    return DF_ERROR;
  }
  ContainersPair *entry = containers_map_get(&n->channel_index, id);
  if (!entry)
    return DF_ABSENT;
  size_t at = entry->value;
  DatafriendChannel *c = n->channels + at;
  n->pumping = true;
  bool cleared = datafriend_clear_presence(n, c);
  n->pumping = false;
  if (!cleared) {
    datafriend_error(out, n->error);
    return DF_ERROR;
  }
  c = n->channels + at; /* a watch can add a channel */
  if (n->fd >= 0 && !datafriend_send_request(n, id, c, 5, datafriend_span(NULL, 0), NULL)) {
    datafriend_error(out, n->error);
    return DF_ERROR;
  }
  datafriend_sync_cancel(c->ns);
  c->ns->network_owner = NULL;
  datafriend_clear_openings(c);
  containers_map_erase(&n->channel_index, id);
  --n->count;
  if (at != n->count) {
    *c = n->channels[n->count];
    containers_map_get(&n->channel_index, c->id)->value = at;
  }
  if (n->next_channel >= n->count)
    n->next_channel = 0;
  if (!n->count)
    datafriend_reset(n);
  return DF_OK;
}
void datafriend_network_pump(void *p, uint64_t budget) {
  DatafriendInternalNetwork *n = p;
  if (!n || n->pumping)
    return;
  n->pumping = true;
  n->pump_started_us = datafriend_now_us();
  if (n->presence)
    for (size_t i = 0; i < n->count; ++i) {
      DatafriendChannel *c = n->channels + i;
      if (!c->signer && c->presence_at && (!n->enabled || n->pump_started_us >= c->presence_at))
        datafriend_clear_presence(n, c);
    }
  if (!datafriend_pump(n, budget))
    datafriend_network_fail(n);
  uint64_t elapsed = datafriend_now_us() - n->pump_started_us;
  ++n->stats.pump_calls;
  n->stats.pump_us += elapsed;
  n->stats.pump_last_us = elapsed;
  if (elapsed > n->stats.pump_max_us)
    n->stats.pump_max_us = elapsed;
  if (elapsed > budget)
    ++n->stats.pump_over_budget;
  n->pumping = false;
}
static void datafriend_watch_deadline(DatafriendNetworkWatch *w, uint64_t now, uint64_t base, uint64_t span) {
  uint64_t end = span > UINT64_MAX - base ? UINT64_MAX : base + span;
  uint64_t delay = end > now ? end - now : 0;
  if (delay < w->timeout_us)
    w->timeout_us = delay;
}
DatafriendNetworkWatch datafriend_network_prepare(DatafriendNetwork *n) {
  DatafriendNetworkWatch w = {-1, 0, UINT64_MAX};
  if (!n || !n->enabled || !n->count)
    return w;
  uint64_t now = datafriend_now_us();
  if (n->presence)
    for (size_t i = 0; i < n->count; ++i) {
      DatafriendChannel *c = n->channels + i;
      bool can_send = c->signer && c->challenged && c->state == IDLE &&
                      c->pushed == c->ns->revision && !n->head && !c->request;
      if (c->presence_at && (!c->signer || can_send))
        datafriend_watch_deadline(&w, now, c->presence_at, 0);
      if (can_send && c->presence_sent != c->ns->presence_revision)
        w.timeout_us = 0;
    }
  if (n->fd < 0) {
    datafriend_watch_deadline(&w, now, n->retry, 0);
    return w;
  }
  w.fd = n->fd;
  w.events = DF_NETWORK_READ;
  if (n->connecting || n->head)
    w.events |= DF_NETWORK_WRITE;
  if (n->connecting) {
    datafriend_watch_deadline(&w, now, n->connected_at, 10000001);
    return w;
  }
  /* A budget-limited pump can leave complete messages in the user buffer even
   * after the kernel socket has drained. Do not wait for another read event. */
  if (n->input.size >= 4) {
    DatafriendReader r = {datafriend_written(&n->input), false};
    uint32_t size = datafriend_read32(&r);
    if (size < 25 || size > FRAME_LIMIT || n->input.size - 4 >= size)
      w.timeout_us = 0;
  }
  for (size_t i = 0; i < n->count; ++i) {
    DatafriendChannel *c = n->channels + i;
    if (c->request) {
      datafriend_watch_deadline(&w, now, c->sent, 10000001);
      datafriend_watch_deadline(&w, now, c->started, 30000001);
    } else if (datafriend_channel_ready(n, c)) {
      w.timeout_us = 0;
    }
  }
  if (n->heartbeat)
    datafriend_watch_deadline(&w, now, n->heartbeat_sent, 10000001);
  else
    datafriend_watch_deadline(&w, now, n->last_ping,
                   n->heartbeat_interval == UINT64_MAX ? UINT64_MAX : n->heartbeat_interval + 1);
  return w;
}
int datafriend_network_measure(void *p, uint64_t interval, DatafriendBuffer *out) {
  DatafriendInternalNetwork *n = p;
  *out = (DatafriendBuffer){0};
  if (!n || interval > UINT64_MAX / 1000) {
    datafriend_error(out, "invalid heartbeat interval");
    return 1;
  }
  if (!n->samples) {
    n->samples = DATAFRIEND_CALLOC(4096, sizeof(*n->samples));
    if (!n->samples) {
      datafriend_error(out, "out of memory");
      return 1;
    }
  }
  n->measuring = true;
  n->heartbeat_interval = interval ? interval * 1000 : 10000000;
  return 0;
}
void datafriend_network_online(void *p, int enabled) {
  DatafriendInternalNetwork *n = p;
  if (n->enabled == (enabled != 0))
    return;
  n->enabled = enabled != 0;
  datafriend_reset(n);
  n->retry = 0;
  // An offline transport no longer has a prepare deadline. Retire remote
  // images now, even if the application stops pumping until reconnect.
  if (!n->enabled && n->presence && !n->pumping) {
    n->pumping = true;
    for (size_t i = 0; i < n->count; ++i)
      datafriend_clear_presence(n, n->channels + i);
    n->pumping = false;
  }
}
int datafriend_network_connected(void *p) {
  DatafriendInternalNetwork *n = p;
  return n->fd >= 0 && !n->connecting;
}
bool datafriend_network_confirm_push(DatafriendNetwork *n, uint32_t id) {
  if (!n || !id || !datafriend_network_connected(n))
    return false;
  ContainersPair *entry = containers_map_get(&n->channel_index, id);
  if (!entry)
    return false;
  DatafriendChannel *c = n->channels + entry->value;
  if (!c->signer || c->request || c->state != IDLE)
    return false;
  // Streamed writes have no success response. Ask for an ordered comparison
  // after them so the caller can safely retire this channel, even if it is
  // the last one on the socket. A fresh comparison cannot use a journal delta.
  if (c->optimistic) {
    c->pushed = UINT64_MAX;
    return false;
  }
  return c->pushed == c->ns->revision;
}
int datafriend_network_settled(void *p) {
  DatafriendInternalNetwork *n = p;
  if (!datafriend_network_connected(n) || n->queued)
    return 0;
  for (size_t i = 0; i < n->count; ++i) {
    DatafriendChannel *c = n->channels + i;
    if ((n->presence && c->signer && c->presence_sent != c->ns->presence_revision) ||
        c->request || c->opening_head || c->state != IDLE ||
        (c->signer ? c->pushed != c->ns->revision : !c->subscribed))
      return 0;
  }
  return 1;
}
const char *datafriend_network_error(void *p) { return ((DatafriendInternalNetwork *)p)->error; }
const DatafriendNetworkStats *datafriend_network_statistics(void *p) {
  DatafriendInternalNetwork *n = p;
  n->stats.queued_updates = n->stats.queued_bytes = n->stats.oldest_update_us = 0;
  uint64_t now = datafriend_now_us();
  for (size_t i = 0; i < n->count; ++i) {
    DatafriendChannel *c = n->channels + i;
    n->stats.queued_bytes += c->opening_bytes;
    for (DatafriendIncoming *b = c->opening_head; b; b = b->next)
      ++n->stats.queued_updates;
    if (c->opening_head) {
      uint64_t age = now - c->opening_head->queued_at;
      if (age > n->stats.oldest_update_us)
        n->stats.oldest_update_us = age;
    }
  }
  return &n->stats;
}
const DatafriendRequestTiming *datafriend_network_samples(void *p, size_t *size) {
  DatafriendInternalNetwork *n = p;
  *size = n->sample_count;
  return n->samples;
}
