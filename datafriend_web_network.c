#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_web_network.h"
#include "datafriend_web_namespace.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
enum { FRAME_LIMIT = 8 * 1024 * 1024, QUEUE_LIMIT = 2 * FRAME_LIMIT };
typedef enum { IDLE, START, RECONCILE, APPLY, SUBSCRIBE, FETCH } DatafriendWebPhase;
typedef struct DatafriendWebResponse {
  uint32_t request, channel;
  uint8_t status;
  uint64_t epoch, revision;
  DatafriendWebBytes challenge, payload;
} DatafriendWebResponse;
typedef struct DatafriendWebChannel {
  DatafriendWebDatabase *ns;
  uint32_t id;
  void *signer;
  uint8_t key[32];
  DatafriendWebPublication publish;
  void *context;
  DatafriendWebPhase state;
  uint32_t request;
  uint64_t sent, started;
  uint64_t epoch, revision, sequence, pushed, snapshot;
  uint8_t challenge[32];
  bool challenged, absent, subscribed, final_page, superseded;
  unsigned rounds;
  DatafriendWebWriter opening;
} DatafriendWebChannel;
typedef struct DatafriendWebOutgoing {
  struct DatafriendWebOutgoing *next;
  DatafriendWebWriter data;
  uint32_t request;
} DatafriendWebOutgoing;
struct DatafriendWebNetwork {
  struct sockaddr_storage address;
  socklen_t address_size;
  DatafriendWebChannel *channels;
  size_t count, capacity, next_channel;
  ContainersMap channel_index;
  uint32_t next_channel_id;
  bool pumping;
  int fd;
  bool connecting, enabled, measuring;
  uint32_t next_request, heartbeat;
  DatafriendWebWriter input;
  DatafriendWebOutgoing *head, *tail;
  size_t offset, queued;
  ContainersMap timings;
  DatafriendWebRequestTiming *samples;
  size_t sample_count;
  uint64_t retry, connected_at, last_ping, heartbeat_sent, heartbeat_interval;
  unsigned failures;
  char error[256];
  DatafriendWebNetworkStats stats;
};
typedef DatafriendWebNetwork DatafriendWebInternalNetwork;
static uint64_t datafriend_web_now_us(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
static bool datafriend_web_network_set_error(DatafriendWebInternalNetwork *n, const char *message) {
  snprintf(n->error, sizeof(n->error), "%s", message ? message : "Datafriend network failure");
  return false;
}
static bool datafriend_web_network_memory(DatafriendWebInternalNetwork *n, bool ok) { return ok || datafriend_web_network_set_error(n, "out of memory"); }
static bool datafriend_web_native(DatafriendWebInternalNetwork *n, DatafriendWebChannel *c, unsigned op, DatafriendWebBytes packet, DatafriendWebWriter *out) {
  uint64_t start = datafriend_web_now_us();
  bool ok = datafriend_web_sync(c->ns, op, packet, out);
  n->stats.reconcile_us += datafriend_web_now_us() - start;
  return ok || datafriend_web_network_set_error(n, c->ns->error);
}
static void datafriend_web_reset(DatafriendWebInternalNetwork *n) {
  if (n->fd >= 0)
    close(n->fd);
  n->fd = -1;
  n->connecting = false;
  n->heartbeat = 0;
  n->input.size = 0;
  n->input.failed = false;
  while (n->head) {
    DatafriendWebOutgoing *b = n->head;
    n->head = b->next;
    datafriend_web_writer_free(&b->data);
    free(b);
  }
  n->tail = NULL;
  for (size_t i = 0; i < n->timings.size; ++i)
    free((void *)n->timings.items[i].value);
  containers_map_clear(&n->timings);
  n->offset = n->queued = 0;
  for (size_t i = 0; i < n->count; ++i) {
    DatafriendWebChannel *c = n->channels + i;
    datafriend_web_sync_cancel(c->ns);
    c->state = IDLE;
    c->request = 0;
    c->pushed = UINT64_MAX;
    c->subscribed = false;
    c->opening.size = 0;
    c->opening.failed = false;
    c->superseded = false; /* Challenges are reset at the ordered start barrier. */
  }
}
static void datafriend_web_network_fail(DatafriendWebInternalNetwork *n) {
  datafriend_web_reset(n);
  unsigned shift = n->failures < 7 ? n->failures : 7;
  if (n->failures < UINT_MAX)
    ++n->failures;
  n->retry = datafriend_web_now_us() + (UINT64_C(250000) << shift);
}
static bool datafriend_web_connect_socket(DatafriendWebInternalNetwork *n) {
  n->fd = socket(n->address.ss_family, SOCK_STREAM, 0);
  if (n->fd < 0)
    return datafriend_web_network_set_error(n, "socket failed");
  if (fcntl(n->fd, F_SETFL, O_NONBLOCK) < 0)
    return datafriend_web_network_set_error(n, "nonblocking socket failed");
  int yes = 1;
  setsockopt(n->fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
#ifdef SO_NOSIGPIPE
  setsockopt(n->fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
  n->connected_at = datafriend_web_now_us();
  int rc = connect(n->fd, (struct sockaddr *)&n->address, n->address_size);
  if (rc < 0 && errno != EINPROGRESS)
    return datafriend_web_network_set_error(n, strerror(errno));
  n->connecting = true;
  return true;
}
static bool datafriend_web_send_request(DatafriendWebInternalNetwork *n, uint32_t id, DatafriendWebChannel *c, uint8_t op, DatafriendWebBytes payload,
                         uint32_t *request_out) {
  if (!n->next_request)
    return datafriend_web_network_set_error(n, "request counter exhausted");
  uint32_t request = n->next_request++;
  DatafriendWebWriter w = {0};
  DatafriendWebOutgoing *frame = NULL;
  bool ok = false;
  datafriend_web_append(&w, "LBS\5", 4);
  datafriend_web_u32(&w, request);
  datafriend_web_u32(&w, id);
  datafriend_web_u8(&w, op);
  datafriend_web_blob(&w, c ? datafriend_web_span(c->key, 32) : datafriend_web_span(NULL, 0));
  datafriend_web_blob(&w, datafriend_web_text(DATAFRIEND_SCHEMA));
  datafriend_web_u64(&w, c ? c->epoch : 0);
  datafriend_web_u64(&w, c ? c->revision : 0);
  datafriend_web_blob(&w, payload);
  if (op == 3 || op == 6) {
    if (!c || !c->signer || !c->challenged) {
      datafriend_web_network_set_error(n, "missing owner challenge");
      goto done;
    }
    datafriend_web_append(&w, c->challenge, 32);
    datafriend_web_u64(&w, c->sequence++);
    if (!datafriend_web_network_memory(n, !w.failed))
      goto done;
    uint64_t start = datafriend_web_now_us();
    DatafriendWebBuffer signature = {0};
    int rc = datafriend_web_identity_sign(c->signer, w.data, w.size, &signature);
    n->stats.sign_us += datafriend_web_now_us() - start;
    if (rc) {
      free(signature.data);
      datafriend_web_network_set_error(n, "owner signing failed");
      goto done;
    }
    datafriend_web_append(&w, signature.data, signature.size);
    free(signature.data);
    ++n->stats.signed_batches;
  }
  if (!datafriend_web_network_memory(n, !w.failed))
    goto done;
  if (w.size > FRAME_LIMIT || n->queued > QUEUE_LIMIT - 4 - w.size) {
    datafriend_web_network_set_error(n, "network frame or queue limit");
    goto done;
  }
  frame = DATAFRIEND_WEB_CALLOC(1, sizeof(*frame));
  if (!datafriend_web_network_memory(n, frame != NULL))
    goto done;
  frame->request = request;
  datafriend_web_blob(&frame->data, datafriend_web_written(&w));
  if (!datafriend_web_network_memory(n, !frame->data.failed))
    goto done;
  if (n->measuring && n->sample_count + n->timings.size < 4096) {
    DatafriendWebRequestTiming *sample = DATAFRIEND_WEB_CALLOC(1, sizeof(*sample));
    if (!datafriend_web_network_memory(n, sample != NULL))
      goto done;
    sample->request = request;
    sample->channel = id;
    sample->operation = op;
    sample->snapshot_revision = c && c->signer ? c->snapshot : 0;
    sample->enqueued_us = datafriend_web_now_us();
    if (!containers_map_put(&n->timings, request, (uintptr_t)sample)) {
      free(sample);
      datafriend_web_network_set_error(n, "out of memory");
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
  if (c && op != 6) {
    c->request = request;
    c->sent = datafriend_web_now_us();
  }
  if (request_out)
    *request_out = request;
  ok = true;
done:
  if (frame) {
    datafriend_web_writer_free(&frame->data);
    free(frame);
  }
  datafriend_web_writer_free(&w);
  return ok;
}
static bool datafriend_web_parse(DatafriendWebInternalNetwork *n, DatafriendWebBytes b, DatafriendWebResponse *out) {
  DatafriendWebReader r = {b, false};
  out->request = datafriend_web_read32(&r);
  out->channel = datafriend_web_read32(&r);
  unsigned flags = datafriend_web_read8(&r);
  out->status = flags & 127;
  out->epoch = datafriend_web_read64(&r);
  out->revision = datafriend_web_read64(&r);
  out->challenge = flags & 128 ? datafriend_web_take(&r, 32) : datafriend_web_span(NULL, 0);
  out->payload = r.data;
  return !r.failed || datafriend_web_network_set_error(n, "invalid response");
}
static void datafriend_web_finish(DatafriendWebInternalNetwork *n, DatafriendWebChannel *c) {
  datafriend_web_sync_cancel(c->ns);
  c->state = IDLE;
  if (c->signer)
    c->pushed = c->snapshot;
  ++n->stats.exchanges;
  n->failures = 0;
  n->error[0] = 0;
}
static bool datafriend_web_transfer(DatafriendWebInternalNetwork *n, uint32_t id, DatafriendWebChannel *c) {
  DatafriendWebWriter w = {0};
  bool ok = false;
  if (c->signer) {
    if (!datafriend_web_native(n, c, 2, datafriend_web_span(NULL, 0), &w))
      goto done;
    DatafriendWebReader r = {datafriend_web_written(&w), false};
    if (!datafriend_web_read32(&r) && !c->absent) {
      datafriend_web_finish(n, c);
      ok = true;
      goto done;
    }
    c->state = APPLY;
    ok = datafriend_web_send_request(n, id, c, 3, datafriend_web_written(&w), NULL);
  } else {
    if (!datafriend_web_native(n, c, 3, datafriend_web_span(NULL, 0), &w))
      goto done;
    c->final_page = w.data[0] == 1;
    c->state = FETCH;
    ok = datafriend_web_send_request(n, id, c, 2, datafriend_web_span(w.data + 1, w.size - 1), NULL);
  }
done:
  datafriend_web_writer_free(&w);
  return ok;
}
static bool datafriend_web_reconcile(DatafriendWebInternalNetwork *n, uint32_t id, DatafriendWebChannel *c, DatafriendWebBytes packet) {
  if (packet.size == 4)
    return datafriend_web_transfer(n, id, c);
  if (++c->rounds > 128)
    return datafriend_web_network_set_error(n, "reconciliation round limit");
  c->state = RECONCILE;
  return datafriend_web_send_request(n, id, c, 1, packet, NULL);
}
static bool datafriend_web_native_round(DatafriendWebInternalNetwork *n, uint32_t id, DatafriendWebChannel *c, unsigned op, DatafriendWebBytes packet) {
  DatafriendWebWriter w = {0};
  bool ok = datafriend_web_native(n, c, op, packet, &w) && datafriend_web_reconcile(n, id, c, datafriend_web_written(&w));
  datafriend_web_writer_free(&w);
  return ok;
}
static bool datafriend_web_publish(DatafriendWebInternalNetwork *n, DatafriendWebChannel *c, DatafriendWebBytes bytes) {
  /* Watch callbacks can append channels and relocate c. Capture everything
   * needed before dispatch; publication is the final action of an apply. */
  DatafriendWebDatabase *ns = c->ns;
  DatafriendWebPublication callback = c->publish;
  void *context = c->context;
  datafriend_web_notify(ns, bytes);
  if (!callback)
    return true;
  DatafriendWebReader r = {bytes, false};
  uint32_t count = datafriend_web_count(&r, 8);
  uint64_t local[64], *ids = count <= 64 ? local : DATAFRIEND_WEB_MALLOC((size_t)count * sizeof(*ids));
  if (!datafriend_web_network_memory(n, ids != NULL))
    return false;
  for (uint32_t i = 0; i < count; ++i)
    ids[i] = datafriend_web_read64(&r);
  bool ok = datafriend_web_end(&r);
  if (ok)
    callback(context, ids, count);
  else
    datafriend_web_network_set_error(n, "invalid publication");
  if (ids != local)
    free(ids);
  return ok;
}
static bool datafriend_web_open_response(DatafriendWebInternalNetwork *n, uint32_t id, DatafriendWebChannel *c, DatafriendWebResponse r) {
  if (r.challenge.size)
    return datafriend_web_network_set_error(n, "challenge on replica");
  datafriend_web_sync_cancel(c->ns);
  c->state = IDLE;
  c->superseded = false;
  if (r.status == 3 || (r.status == 1 && !r.payload.size))
    return true;
  c->epoch = r.epoch;
  c->revision = r.revision;
  c->started = datafriend_web_now_us();
  c->rounds = 0;
  if (r.status == 5) {
    DatafriendWebWriter changes = {0};
    bool mismatch = false;
    uint64_t start = datafriend_web_now_us();
    bool ok = datafriend_web_sync_apply_delta(c->ns, r.payload, &changes, &mismatch);
    n->stats.apply_us += datafriend_web_now_us() - start;
    if (!ok) {
      datafriend_web_writer_free(&changes);
      datafriend_web_network_set_error(n, c->ns->error);
      datafriend_web_notify_reset(c->ns);
      return false;
    }
    if (!mismatch) {
      ++n->stats.optimistic_publications;
      datafriend_web_finish(n, c);
      ok = datafriend_web_publish(n, c, datafriend_web_written(&changes));
      datafriend_web_writer_free(&changes);
      return ok;
    }
    datafriend_web_writer_free(&changes);
    ++n->stats.optimistic_fallbacks;
    return datafriend_web_native_round(n, id, c, 0, datafriend_web_span(NULL, 0));
  }
  if (r.status != 0 && r.status != 1 && r.status != 4)
    return datafriend_web_network_set_error(n, "invalid subscription opening");
  return datafriend_web_native_round(n, id, c, 5, r.payload);
}
static bool datafriend_web_save_opening(DatafriendWebInternalNetwork *n, DatafriendWebChannel *c, DatafriendWebBytes packet) {
  c->opening.size = 0;
  datafriend_web_append(&c->opening, packet.data, packet.size);
  return datafriend_web_network_memory(n, !c->opening.failed);
}
static bool datafriend_web_receive(DatafriendWebInternalNetwork *n, DatafriendWebBytes packet) {
  DatafriendWebResponse r;
  if (!datafriend_web_parse(n, packet, &r))
    return false;
  ContainersPair *timing = containers_map_get(&n->timings, r.request);
  if (timing) {
    DatafriendWebRequestTiming *sample = (DatafriendWebRequestTiming *)timing->value;
    sample->elapsed_us = datafriend_web_now_us() - sample->enqueued_us;
    n->samples[n->sample_count++] = *sample;
    free(sample);
    containers_map_erase(&n->timings, r.request);
  }
  if (!r.channel) {
    if (r.request != n->heartbeat || r.status)
      return datafriend_web_network_set_error(n, "invalid heartbeat");
    n->heartbeat = 0;
    return true;
  }
  ContainersPair *entry = containers_map_get(&n->channel_index, r.channel);
  if (!entry) {
    /* IDs are never reused. Ignore already queued replies for detached namespaces. */
    if (!n->next_channel_id || r.channel < n->next_channel_id)
      return true;
    return datafriend_web_network_set_error(n, "unknown channel");
  }
  DatafriendWebChannel *c = n->channels + entry->value;
  if (!r.request) {
    if (c->signer) {
      if (r.status != 6)
        return datafriend_web_network_set_error(n, "Littlebear rejected streamed update");
      ++n->stats.optimistic_fallbacks;
      if (!c->request) {
        datafriend_web_sync_cancel(c->ns);
        c->state = IDLE;
        c->pushed = UINT64_MAX;
      }
      return true;
    }
    if (r.status != 3 && r.status != 4 && r.status != 5)
      return datafriend_web_network_set_error(n, "invalid unsolicited opening");
    if (c->opening.size) {
      DatafriendWebResponse old;
      if (!datafriend_web_parse(n, datafriend_web_written(&c->opening), &old))
        return false;
      if (old.epoch == r.epoch && old.revision > r.revision)
        return true;
    }
    if (!datafriend_web_save_opening(n, c, packet))
      return false;
    if (c->request)
      c->superseded = true;
    return true;
  }
  if (r.request != c->request)
    return datafriend_web_network_set_error(n, "reply request mismatch");
  c->request = 0;
  n->stats.request_us += datafriend_web_now_us() - c->sent;
  ++n->stats.request_count;
  if (c->superseded) {
    datafriend_web_sync_cancel(c->ns);
    c->state = IDLE;
    c->superseded = false;
    ++n->stats.restarts;
    return true;
  }
  if (!c->signer && c->state == SUBSCRIBE) {
    c->subscribed = true;
    return datafriend_web_open_response(n, r.channel, c, r);
  }
  if (!c->signer &&
      (r.status == 1 || r.status == 3 || r.epoch != c->epoch || r.revision != c->revision)) {
    ++n->stats.restarts;
    datafriend_web_sync_cancel(c->ns);
    c->state = IDLE;
    if (r.status == 3 || r.payload.size)
      return datafriend_web_save_opening(n, c, packet);
    return true;
  }
  if (c->signer && r.status == 1) {
    ++n->stats.restarts;
    datafriend_web_sync_cancel(c->ns);
    c->state = IDLE;
    return true;
  }
  if (r.status && !(c->state == START && r.status == 3))
    return datafriend_web_network_set_error(n, "Littlebear rejected request");
  if (r.challenge.size) {
    if (!c->signer || c->challenged ||
        !(c->state == START || c->state == RECONCILE))
      return datafriend_web_network_set_error(n, "unexpected write challenge");
    memcpy(c->challenge, r.challenge.data, 32);
    c->challenged = true;
  }
  c->epoch = r.epoch;
  c->revision = r.revision;
  switch (c->state) {
  case START:
    c->absent = r.status == 3;
    return datafriend_web_native_round(n, r.channel, c, 1, r.payload);
  case RECONCILE:
    return datafriend_web_native_round(n, r.channel, c, 1, r.payload);
  case APPLY:
    c->absent = false;
    return datafriend_web_transfer(n, r.channel, c);
  case FETCH: {
    DatafriendWebWriter changes = {0};
    uint64_t start = datafriend_web_now_us();
    bool ok = datafriend_web_sync_apply(c->ns, r.payload, &changes);
    n->stats.apply_us += datafriend_web_now_us() - start;
    if (!ok) {
      datafriend_web_writer_free(&changes);
      datafriend_web_network_set_error(n, c->ns->error);
      datafriend_web_notify_reset(c->ns);
      return false;
    }
    if (c->final_page) {
      datafriend_web_finish(n, c);
      ok = datafriend_web_publish(n, c, datafriend_web_written(&changes));
    } else
      ok = datafriend_web_transfer(n, r.channel, c);
    datafriend_web_writer_free(&changes);
    return ok;
  }
  default:
    return datafriend_web_network_set_error(n, "unexpected response phase");
  }
}
static bool datafriend_web_io(DatafriendWebInternalNetwork *n, uint64_t deadline) {
  while (n->head && datafriend_web_now_us() < deadline) {
    DatafriendWebOutgoing *b = n->head;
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
      return datafriend_web_network_set_error(n, "network send failed");
    n->stats.sent += (uint64_t)count;
    n->queued -= (size_t)count;
    n->offset += (size_t)count;
    if (n->offset == b->data.size) {
      ContainersPair *p = containers_map_get(&n->timings, b->request);
      if (p) {
        DatafriendWebRequestTiming *sample = (DatafriendWebRequestTiming *)p->value;
        sample->sent_us = datafriend_web_now_us();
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
      datafriend_web_writer_free(&b->data);
      free(b);
      n->offset = 0;
    }
  }
  while (datafriend_web_now_us() < deadline) {
    if (n->input.size >= 4) {
      DatafriendWebReader r = {datafriend_web_written(&n->input), false};
      uint32_t size = datafriend_web_read32(&r);
      if (size < 25 || size > FRAME_LIMIT)
        return datafriend_web_network_set_error(n, "invalid frame length");
      if (n->input.size >= size + 4) {
        if (!datafriend_web_receive(n, datafriend_web_span(n->input.data + 4, size)))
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
      return datafriend_web_network_set_error(n, "network disconnected");
    n->stats.received += (uint64_t)count;
    datafriend_web_append(&n->input, bytes, (size_t)count);
    if (!datafriend_web_network_memory(n, !n->input.failed))
      return false;
    if (n->input.size > FRAME_LIMIT + 16384)
      return datafriend_web_network_set_error(n, "receive buffer limit");
  }
  return true;
}
static bool datafriend_web_pump(DatafriendWebInternalNetwork *n, uint64_t budget) {
  if (!n->enabled || !n->count)
    return true;
  uint64_t now = datafriend_web_now_us(), deadline = budget > UINT64_MAX - now ? UINT64_MAX : now + budget;
  if (n->fd < 0) {
    if (now < n->retry)
      return true;
    if (!datafriend_web_connect_socket(n))
      return false;
  }
  if (n->connecting) {
    struct pollfd p = {n->fd, POLLOUT, 0};
    int rc = poll(&p, 1, 0);
    if (rc < 0)
      return datafriend_web_network_set_error(n, "connect poll failed");
    if (!rc)
      return now >= n->connected_at && now - n->connected_at > 10000000
                 ? datafriend_web_network_set_error(n, "connect timeout")
                 : true;
    int e = 0;
    socklen_t size = sizeof(e);
    if (getsockopt(n->fd, SOL_SOCKET, SO_ERROR, &e, &size) || e)
      return datafriend_web_network_set_error(n, "connection refused/unavailable");
    n->connecting = false;
    ++n->stats.connections;
    n->last_ping = now;
    n->error[0] = 0;
  }
  if (!datafriend_web_io(n, deadline))
    return false;
  /* Visit the channels present at entry once, resuming after the last visited
   * channel next pump. Publication callbacks may append channels. */
  size_t count = n->count;
  for (size_t visited = 0; visited < count; ++visited) {
    if (datafriend_web_now_us() >= deadline)
      break;
    size_t i = n->next_channel;
    n->next_channel = (i + 1) % count;
    DatafriendWebChannel *c = n->channels + i;
    uint32_t id = c->id;
    if (c->request) {
      if ((now >= c->sent && now - c->sent > 10000000) ||
          (now >= c->started && now - c->started > 30000000))
        return datafriend_web_network_set_error(n, "sync timeout");
      continue;
    }
    if (!c->signer && c->opening.size) {
      DatafriendWebResponse r;
      /* Detach before publishing: a callback may grow and relocate channels. */
      DatafriendWebWriter opening = c->opening;
      c->opening = (DatafriendWebWriter){0};
      bool ok = datafriend_web_parse(n, datafriend_web_written(&opening), &r) && datafriend_web_open_response(n, id, c, r);
      containers_buffer_clear(&opening);
      n->channels[i].opening = opening;
      if (!ok)
        return false;
      continue;
    }
    if (c->state != IDLE)
      continue;
    if (c->signer && c->ns->revision != c->pushed) {
      if (n->queued > QUEUE_LIMIT - 512 * 1024)
        continue;
      if (c->challenged) {
        DatafriendWebWriter delta = {0};
        bool available = false, ok = datafriend_web_sync_delta(c->ns, c->pushed, &delta, &available);
        if (!ok) {
          datafriend_web_writer_free(&delta);
          return datafriend_web_network_set_error(n, c->ns->error);
        }
        if (available) {
          c->snapshot = c->ns->revision;
          ok = datafriend_web_send_request(n, id, c, 6, datafriend_web_written(&delta), NULL);
          datafriend_web_writer_free(&delta);
          if (!ok)
            return false;
          ++n->stats.optimistic_uploads;
          datafriend_web_finish(n, c);
          continue;
        }
        datafriend_web_writer_free(&delta);
      }
      c->epoch = c->revision = c->sequence = 0;
      c->challenged = false;
      c->rounds = 0;
      c->started = now;
      c->state = START;
      c->snapshot = c->ns->revision;
      DatafriendWebWriter offer = {0};
      bool ok = datafriend_web_native(n, c, 0, datafriend_web_span(NULL, 0), &offer) &&
                datafriend_web_send_request(n, id, c, 0, datafriend_web_written(&offer), NULL);
      datafriend_web_writer_free(&offer);
      if (!ok)
        return false;
    } else if (!c->signer && !c->subscribed) {
      c->epoch = c->revision = 0;
      c->started = now;
      c->state = SUBSCRIBE;
      uint8_t delivery_mode = 1; /* Record batches with reconciliation fallback. */
      if (!datafriend_web_send_request(n, id, c, 8, datafriend_web_span(&delivery_mode, 1), NULL))
        return false;
    }
  }
  if (n->heartbeat && now >= n->heartbeat_sent && now - n->heartbeat_sent > 10000000)
    return datafriend_web_network_set_error(n, "heartbeat timeout");
  if (!n->heartbeat && now >= n->last_ping && now - n->last_ping > n->heartbeat_interval) {
    if (!datafriend_web_send_request(n, 0, NULL, 7, datafriend_web_span(NULL, 0), &n->heartbeat))
      return false;
    n->heartbeat_sent = n->last_ping = now;
  }
  return datafriend_web_io(n, deadline);
}
DatafriendWebNetwork *datafriend_web_network_open(const char *host, uint16_t port, DatafriendWebBuffer *out) {
  *out = (DatafriendWebBuffer){0};
  if (!host || !port) {
    datafriend_web_error(out, "invalid address or port");
    return NULL;
  }
  DatafriendWebInternalNetwork *n = DATAFRIEND_WEB_CALLOC(1, sizeof(*n));
  if (!n) {
    datafriend_web_error(out, "out of memory");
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
      datafriend_web_error(out, "network endpoint must be a numeric IP address");
      return NULL;
    }
    n->address_size = sizeof(*a6);
  }
  return n;
}
void datafriend_web_network_close(void *p) {
  DatafriendWebInternalNetwork *n = p;
  if (!n)
    return;
  datafriend_web_reset(n);
  datafriend_web_writer_free(&n->input);
  containers_map_free(&n->timings);
  for (size_t i = 0; i < n->count; ++i) {
    n->channels[i].ns->network_owner = NULL;
    datafriend_web_writer_free(&n->channels[i].opening);
  }
  containers_map_free(&n->channel_index);
  free(n->channels);
  free(n->samples);
  free(n);
}
static uint32_t datafriend_web_attach(DatafriendWebInternalNetwork *n, DatafriendWebDatabase *s, void *signer, const char *hex,
                       DatafriendWebPublication callback, void *context, DatafriendWebBuffer *out) {
  *out = (DatafriendWebBuffer){0};
  const char *message = "invalid channel";
  if (!n || !s || !hex)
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
  DatafriendWebChannel *c = n->channels + n->count;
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
    datafriend_web_track(s);
  ++n->count;
  return c->id;
fail:
  datafriend_web_error(out, message);
  return 0;
}
uint32_t datafriend_web_network_push(void *n, void *ns, void *identity, DatafriendWebBuffer *out) {
  const uint8_t *key = datafriend_web_identity_public(identity);
  if (!key) {
    *out = (DatafriendWebBuffer){0};
    datafriend_web_error(out, "closed identity");
    return 0;
  }
  static const char digits[] = "0123456789abcdef";
  char hex[65];
  for (unsigned i = 0; i < 32; ++i) {
    hex[2 * i] = digits[key[i] >> 4];
    hex[2 * i + 1] = digits[key[i] & 15];
  }
  hex[64] = 0;
  return datafriend_web_attach(n, ns, identity, hex, NULL, NULL, out);
}
uint32_t datafriend_web_network_subscribe(void *n, void *ns, const char *key, DatafriendWebPublication cb, void *ctx,
                              DatafriendWebBuffer *out) {
  return datafriend_web_attach(n, ns, NULL, key, cb, ctx, out);
}
uint32_t datafriend_web_network_follow(DatafriendWebNetwork *n, DatafriendWebDatabase *s, DatafriendWebBuffer *out) {
  return datafriend_web_attach(n, s, NULL, s ? s->scope->name : NULL, NULL, NULL, out);
}
DatafriendWebStatus datafriend_web_network_detach(DatafriendWebNetwork *n, uint32_t id, DatafriendWebBuffer *out) {
  *out = (DatafriendWebBuffer){0};
  if (!n || n->pumping) {
    datafriend_web_error(out, "detach must run outside pump and callbacks");
    return DF_ERROR;
  }
  ContainersPair *entry = containers_map_get(&n->channel_index, id);
  if (!entry)
    return DF_ABSENT;
  size_t at = entry->value;
  DatafriendWebChannel *c = n->channels + at;
  if (n->fd >= 0 && !datafriend_web_send_request(n, id, c, 5, datafriend_web_span(NULL, 0), NULL)) {
    datafriend_web_error(out, n->error);
    return DF_ERROR;
  }
  datafriend_web_sync_cancel(c->ns);
  c->ns->network_owner = NULL;
  datafriend_web_writer_free(&c->opening);
  containers_map_erase(&n->channel_index, id);
  --n->count;
  if (at != n->count) {
    *c = n->channels[n->count];
    containers_map_get(&n->channel_index, c->id)->value = at;
  }
  if (n->next_channel >= n->count)
    n->next_channel = 0;
  if (!n->count)
    datafriend_web_reset(n);
  return DF_OK;
}
void datafriend_web_network_pump(void *p, uint64_t budget) {
  DatafriendWebInternalNetwork *n = p;
  if (!n || n->pumping)
    return;
  n->pumping = true;
  if (!datafriend_web_pump(n, budget))
    datafriend_web_network_fail(n);
  n->pumping = false;
}
static void datafriend_web_watch_deadline(DatafriendWebNetworkWatch *w, uint64_t now, uint64_t base, uint64_t span) {
  uint64_t end = span > UINT64_MAX - base ? UINT64_MAX : base + span;
  uint64_t delay = end > now ? end - now : 0;
  if (delay < w->timeout_us)
    w->timeout_us = delay;
}
DatafriendWebNetworkWatch datafriend_web_network_prepare(DatafriendWebNetwork *n) {
  DatafriendWebNetworkWatch w = {-1, 0, UINT64_MAX};
  if (!n || !n->enabled || !n->count)
    return w;
  uint64_t now = datafriend_web_now_us();
  if (n->fd < 0) {
    datafriend_web_watch_deadline(&w, now, n->retry, 0);
    return w;
  }
  w.fd = n->fd;
  w.events = DF_NETWORK_READ;
  if (n->connecting || n->head)
    w.events |= DF_NETWORK_WRITE;
  if (n->connecting) {
    datafriend_web_watch_deadline(&w, now, n->connected_at, 10000001);
    return w;
  }
  /* A budget-limited pump can leave complete messages in the user buffer even
   * after the kernel socket has drained. Do not wait for another read event. */
  if (n->input.size >= 4) {
    DatafriendWebReader r = {datafriend_web_written(&n->input), false};
    uint32_t size = datafriend_web_read32(&r);
    if (size < 25 || size > FRAME_LIMIT || n->input.size - 4 >= size)
      w.timeout_us = 0;
  }
  for (size_t i = 0; i < n->count; ++i) {
    DatafriendWebChannel *c = n->channels + i;
    if (c->request) {
      datafriend_web_watch_deadline(&w, now, c->sent, 10000001);
      datafriend_web_watch_deadline(&w, now, c->started, 30000001);
    } else if (!c->signer && c->opening.size) {
      w.timeout_us = 0;
    } else if (c->state == IDLE) {
      bool pending = c->signer
                         ? c->ns->revision != c->pushed && n->queued <= QUEUE_LIMIT - 512 * 1024
                         : !c->subscribed;
      if (pending)
        w.timeout_us = 0;
    }
  }
  if (n->heartbeat)
    datafriend_web_watch_deadline(&w, now, n->heartbeat_sent, 10000001);
  else
    datafriend_web_watch_deadline(&w, now, n->last_ping,
                   n->heartbeat_interval == UINT64_MAX ? UINT64_MAX : n->heartbeat_interval + 1);
  return w;
}
int datafriend_web_network_measure(void *p, uint64_t interval, DatafriendWebBuffer *out) {
  DatafriendWebInternalNetwork *n = p;
  *out = (DatafriendWebBuffer){0};
  if (!n || interval > UINT64_MAX / 1000) {
    datafriend_web_error(out, "invalid heartbeat interval");
    return 1;
  }
  if (!n->samples) {
    n->samples = DATAFRIEND_WEB_CALLOC(4096, sizeof(*n->samples));
    if (!n->samples) {
      datafriend_web_error(out, "out of memory");
      return 1;
    }
  }
  n->measuring = true;
  n->heartbeat_interval = interval ? interval * 1000 : 10000000;
  return 0;
}
void datafriend_web_network_online(void *p, int enabled) {
  DatafriendWebInternalNetwork *n = p;
  if (n->enabled == (enabled != 0))
    return;
  n->enabled = enabled != 0;
  datafriend_web_reset(n);
  n->retry = 0;
}
int datafriend_web_network_connected(void *p) {
  DatafriendWebInternalNetwork *n = p;
  return n->fd >= 0 && !n->connecting;
}
int datafriend_web_network_settled(void *p) {
  DatafriendWebInternalNetwork *n = p;
  if (!datafriend_web_network_connected(n) || n->queued)
    return 0;
  for (size_t i = 0; i < n->count; ++i) {
    DatafriendWebChannel *c = n->channels + i;
    if (c->request || c->opening.size || c->state != IDLE ||
        (c->signer ? c->pushed != c->ns->revision : !c->subscribed))
      return 0;
  }
  return 1;
}
const char *datafriend_web_network_error(void *p) { return ((DatafriendWebInternalNetwork *)p)->error; }
const DatafriendWebNetworkStats *datafriend_web_network_statistics(void *p) { return &((DatafriendWebInternalNetwork *)p)->stats; }
const DatafriendWebRequestTiming *datafriend_web_network_samples(void *p, size_t *size) {
  DatafriendWebInternalNetwork *n = p;
  *size = n->sample_count;
  return n->samples;
}
