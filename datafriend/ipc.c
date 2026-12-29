#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "store.h"
#ifdef DATAFRIEND_IPC
#include "ipc.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

/* One outstanding request per Unix stream. Replies never contain value bytes.
 * Poll and edit are publication boundaries. Changes between them coalesce. */
enum { OPEN = 1, WATCH, DROP, GET, NEXT, POLL, EDIT, FLUSH, NAMES };
enum { LIMIT = 64 * 1024 * 1024, CLASSES = 25 };
typedef struct df_subscription {
  struct df_subscription *next;
  df_query *query;
  uint64_t id;
  ct_map dirty;
  bool reset, membership;
} subscription;
typedef struct peer {
  struct peer *next;
  int fd;
  df_store *writable;
  df_authorize_fn authorize;
  void *context;
  ct_map subscriptions, loans;
  uint64_t serial;
  df_writer in, out;
  size_t sent;
} peer;
typedef struct df_host {
  uint8_t *base;
  size_t size, used, refs;
  uint32_t free[CLASSES]; /* one-based byte offsets */
  int reader;
  peer *peers;
  bool pumping, closing;
} host;
typedef struct df_client {
  int fd;
  size_t refs, size;
  uint8_t *base;
  ct_map stores, queries;
  df_writer releases;
  bool failed;
} client;
typedef struct shared_box {
  df_box box;
  host *owner;
  client *reader;
  uint64_t ticket;
} shared_box;

static void host_drop(host *h) {
  if (--h->refs)
    return;
  munmap(h->base, h->size);
  close(h->reader);
  free(h);
}
static void client_drop(client *c) {
  if (--c->refs)
    return;
  close(c->fd);
  munmap(c->base, c->size);
  ct_map_free(&c->queries);
  ct_map_free(&c->stores);
  df_writer_free(&c->releases);
  free(c);
}
static unsigned size_class(size_t n) {
  unsigned i = 4;
  while (((size_t)1 << i) < n + 1)
    ++i;
  return i;
}
/* Mutable reference counts and all pointers stay in private memory. The
 * allocator only writes into a slot after its last local and remote owner
 * has released it. Even opaque values have one trailing byte for text. */
df_box *df_host_box(df_store *s, df_bytes value) {
  host *h = s->host;
  if (value.size > DF_LOCAL_VALUE_MAX)
    return NULL;
  unsigned i = size_class(value.size);
  size_t n = (size_t)1 << i;
  if (i >= CLASSES || (!h->free[i] && h->size - h->used < n))
    return NULL;
  shared_box *b = calloc(1, sizeof(*b));
  if (!b)
    return NULL;
  uint8_t *data;
  if (h->free[i]) {
    data = h->base + (h->free[i] - 1);
    memcpy(&h->free[i], data, sizeof(uint32_t));
  } else {
    data = h->base + h->used;
    h->used += n;
  }
  if (value.size)
    memcpy(data, value.data, value.size);
  data[value.size] = 0;
  b->box = (df_box){1, (uint32_t)value.size, df_hash(value), data};
  b->owner = h;
  ++h->refs;
  return &b->box;
}
void df_shared_release(df_box *box) {
  shared_box *b = (shared_box *)box;
  if (b->owner) {
    host *h = b->owner;
    unsigned i = size_class(box->size);
    if (!h->closing)
      memcpy(box->data, &h->free[i], sizeof(uint32_t));
    h->free[i] = (uint32_t)(box->data - h->base) + 1;
    host_drop(h);
  } else {
    client *c = b->reader;
    df_u64(&c->releases, b->ticket);
    client_drop(c);
  }
  free(b);
}

df_status df_host_enable(df_database *db, size_t size, df_buffer *error) {
  *error = (df_buffer){0};
  if (!db || db->host || db->stores.size || size > UINT32_MAX) {
    df_error(error, "enable sharing once before opening namespaces, with a size below 4 GiB");
    return DF_ERROR;
  }
  if (!size)
    size = LIMIT;
  host *h = calloc(1, sizeof(*h));
  if (!h) {
    df_error(error, "out of memory");
    return DF_ERROR;
  }
  char name[32];
  static unsigned serial;
  int fd;
  do {
    snprintf(name, sizeof name, "/df-%x-%x", (unsigned)getpid(), ++serial);
    fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
  } while (fd < 0 && errno == EEXIST);
  if (fd < 0)
    goto fail;
  h->reader = shm_open(name, O_RDONLY, 0);
  int rc = shm_unlink(name);
  if (rc || h->reader < 0 || ftruncate(fd, (off_t)size))
    goto fail;
  h->base = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (h->base == MAP_FAILED)
    goto fail;
  close(fd);
  h->size = size;
  h->refs = 1;
  db->host = h;
  return DF_OK;
fail:
  df_error(error, strerror(errno));
  if (fd >= 0) {
    close(fd);
    if (h->reader >= 0)
      close(h->reader);
  }
  free(h);
  return DF_ERROR;
}

#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif
static bool configure(int fd, bool nonblocking) {
  int flags = fcntl(fd, F_GETFL);
  if (flags < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) ||
      fcntl(fd, F_SETFL, nonblocking ? flags | O_NONBLOCK : flags & ~O_NONBLOCK))
    return false;
#ifdef SO_NOSIGPIPE
  int one = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one))
    return false;
#endif
  return true;
}
/* A client only receives an O_RDONLY descriptor, even if it requests writes. */
enum { INLINE_VALUES = -2 };
static int handshake(int fd, int send_fd) {
  unsigned char version = 1;
  if (send_fd == INLINE_VALUES) {
    version = 2;
    ssize_t n;
    do
      n = send(fd, &version, 1, SEND_FLAGS);
    while (n < 0 && errno == EINTR);
    return n == 1 ? 0 : -1;
  }
  struct iovec io = {&version, 1};
  union {
    struct cmsghdr align;
    unsigned char buf[CMSG_SPACE(sizeof(int))];
  } control;
  memset(&control, 0, sizeof control);
  struct msghdr msg = {0};
  msg.msg_iov = &io;
  msg.msg_iovlen = 1;
  msg.msg_control = control.buf;
  msg.msg_controllen = sizeof control.buf;
  struct cmsghdr *cm;
  ssize_t n;
  if (send_fd >= 0) {
    cm = CMSG_FIRSTHDR(&msg);
    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cm), &send_fd, sizeof(int));
    do
      n = sendmsg(fd, &msg, SEND_FLAGS);
    while (n < 0 && errno == EINTR);
    return n == 1 ? 0 : -1;
  }
  do
    n = recvmsg(fd, &msg, 0);
  while (n < 0 && errno == EINTR);
  cm = CMSG_FIRSTHDR(&msg);
  if (n == 1 && version == 2 && !cm && !(msg.msg_flags & MSG_CTRUNC))
    return INLINE_VALUES;
  if (n != 1 || !cm || cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS ||
      cm->cmsg_len != CMSG_LEN(sizeof(int)))
    return -1;
  int received;
  memcpy(&received, CMSG_DATA(cm), sizeof(int));
  if (version != 1 || (msg.msg_flags & MSG_CTRUNC)) {
    close(received);
    return -1;
  }
  return received;
}
static df_status attach(df_database *db, int fd, df_store *writable, df_authorize_fn authorize,
                        void *context, df_buffer *error) {
  *error = (df_buffer){0};
  peer *p = calloc(1, sizeof(*p));
  if (!db || !db->host || db->host->pumping || !p || (writable && writable->database != db) ||
      !configure(fd, true) || handshake(fd, authorize ? INLINE_VALUES : db->host->reader)) {
    df_error(error, "cannot attach Datafriend socket");
    free(p);
    if (fd >= 0)
      close(fd);
    return DF_ERROR;
  }
  p->fd = fd;
  p->writable = writable;
  p->authorize = authorize;
  p->context = context;
  p->next = db->host->peers;
  db->host->peers = p;
  return DF_OK;
}

df_status df_host_attach(df_database *db, int fd, df_store *writable, df_buffer *error) {
  return attach(db, fd, writable, NULL, NULL, error);
}
df_status df_host_attach_restricted(df_database *db, int fd, df_authorize_fn authorize,
                                    void *context, df_buffer *error) {
  if (!authorize) {
    if (fd >= 0)
      close(fd);
    *error = (df_buffer){0};
    df_error(error, "missing namespace authorization");
    return DF_ERROR;
  }
  return attach(db, fd, NULL, authorize, context, error);
}
static df_access permission(peer *p, const char *name, size_t n) {
  df_access access = p->authorize(p->context, name, n);
  return access == DF_ACCESS_READ || access == DF_ACCESS_WRITE ? access : DF_ACCESS_NONE;
}

void df_host_reset(df_query *q) {
  for (subscription *sub = q->subscribers; sub; sub = sub->next)
    sub->reset = true;
}
void df_host_membership(df_query *q) {
  for (subscription *sub = q->subscribers; sub; sub = sub->next)
    sub->membership = true;
}
void df_host_changed(df_query *q, uint64_t key) {
  for (subscription *sub = q->subscribers; sub; sub = sub->next)
    if (!sub->reset && !ct_map_put(&sub->dirty, key, 0))
      sub->reset = true;
}
static void remove_sub(subscription *sub) {
  df_query *q = sub->query;
  subscription **link = &q->subscribers;
  while (*link != sub)
    link = &(*link)->next;
  *link = sub->next;
  df_unsubscribe(q->store, sub->id);
  ct_map_free(&sub->dirty);
  free(sub);
}
static void peer_free(peer *p) {
  close(p->fd);
  for (size_t i = 0; i < p->subscriptions.size; ++i)
    remove_sub((subscription *)p->subscriptions.items[i].value);
  ct_map_free(&p->subscriptions);
  df_boxes_free(&p->loans);
  df_writer_free(&p->in);
  df_writer_free(&p->out);
  free(p);
}
void df_host_close(df_database *db) {
  host *h = db->host;
  if (!h)
    return;
  h->closing = true;
  while (h->peers) {
    peer *p = h->peers;
    h->peers = p->next;
    peer_free(p);
  }
  host_drop(h);
}

/* A delivery owns one ticket regardless of client-local references. Clients
 * can return only tickets their own connection currently holds. */
static bool lend(peer *p, df_box *b) {
  df_writer *w = &p->out;
  if (!b) {
    df_u64(w, 0);
    return !w->failed;
  }
  if (p->authorize) {
    if (w->size > LIMIT - 12 - b->size)
      return false;
    df_u64(w, 1);
    df_blob(w, df_box_bytes(b));
    return !w->failed;
  }
  if (w->size > LIMIT - 24 || !++p->serial || !ct_map_put(&p->loans, p->serial, (uintptr_t)b))
    return false;
  df_retain(b);
  df_u64(w, p->serial);
  df_u32(w, (uint32_t)(b->data - ((shared_box *)b)->owner->base));
  df_u32(w, b->size);
  df_u64(w, b->hash);
  return !w->failed;
}
static bool publish(peer *p, uint64_t number, subscription *sub) {
  df_view *v = sub->query->result;
  ct_map *keys = sub->reset ? &v->facts : &sub->dirty;
  df_u64(&p->out, number);
  df_u8(&p->out, sub->reset);
  df_u8(&p->out, sub->membership);
  df_u32(&p->out, (uint32_t)keys->size);
  for (size_t j = 0; j < keys->size; ++j) {
    uint64_t key = keys->items[j].key;
    df_u64(&p->out, key);
    if (!lend(p, df_view_box(v, key)))
      return false;
  }
  ct_map_clear(&sub->dirty);
  sub->reset = sub->membership = false;
  return !p->out.failed;
}
static bool pending(peer *p, df_store *s) {
  for (size_t i = 0; i < p->subscriptions.size; ++i) {
    ct_pair pair = p->subscriptions.items[i];
    subscription *sub = (subscription *)pair.value;
    if (sub->query->store == s && (sub->reset || sub->dirty.size) && !publish(p, pair.key, sub))
      return false;
  }
  df_u64(&p->out, 0);
  return !p->out.failed;
}
static bool reject(peer *p, const char *reason) {
  p->out.size = 4;
  df_u8(&p->out, 1);
  df_append(&p->out, reason, strlen(reason));
  return !p->out.failed;
}
/* Decode the normalized native query key produced by df_subscribe_direct.
 * Pass it through the same validation and planning path as local queries. */
static bool read_spec(df_reader *r, df_match *m, df_query_spec *spec) {
  unsigned version = df_read8(r);
  if (version != 2 && version != 3)
    return false;
  bool all = df_read8(r) != 0;
  uint32_t n = df_count(r, 7);
  if (n > 32)
    return false;
  for (uint32_t i = 0; i < n; ++i) {
    m[i].attribute = df_read32(r);
    m[i].project = df_read8(r);
    if (m[i].project > (version == 2 ? 1 : DF_PULL))
      return false;
    df_value *terms[] = {&m[i].entity, &m[i].value};
    for (int j = 0; j < 2; ++j) {
      unsigned var = df_read8(r);
      if (var)
        *terms[j] = df_var(var - 1);
      else {
        df_bytes value = df_read_blob(r);
        *terms[j] = df_encoded(value.data, value.size);
      }
    }
  }
  *spec = (df_query_spec){m, n, all};
  return df_end(r);
}
static bool subscribe(peer *p, df_store *s, df_reader *r) {
  df_match m[32];
  df_query_spec spec;
  if (!read_spec(r, m, &spec))
    return false;
  uint64_t id;
  if (!df_subscribe_direct(s, spec, &id))
    return reject(p, df_store_error(s));
  subscription *sub = calloc(1, sizeof(*sub));
  if (!sub || !++p->serial || !ct_map_put(&p->subscriptions, p->serial, (uintptr_t)sub)) {
    free(sub);
    df_unsubscribe(s, id);
    return false;
  }
  df_query *q = (df_query *)ct_map_get(&s->views, id)->value;
  sub->query = q;
  sub->id = id;
  sub->reset = true;
  sub->next = q->subscribers;
  q->subscribers = sub;
  return publish(p, p->serial, sub);
}
static bool edit_request(peer *p, df_store *s, df_reader *r) {
  df_edit e = {0};
  uint64_t first = df_read64(r);
  uint64_t next = df_read64(r);
  if (first || next) {
    if (!first || next <= first || next > UINT64_C(1) + UINT32_MAX)
      return false;
    e.store = s;
    e.first_entity = first;
    e.next_entity = next;
  }
  uint32_t count = df_count(r, 9);
  bool ok = false;
  for (uint32_t i = 0; i < count; ++i) {
    unsigned op = df_read8(r);
    uint32_t id = df_read32(r);
    uint32_t a = df_read32(r);
    if (op == EDIT_DELETE) {
      if (!df_edit_delete(&e, id))
        goto done;
    } else if (op == EDIT_UNSET) {
      if (!df_edit_unset(&e, id, a))
        goto done;
    } else if (op == EDIT_OUTPUTS) {
      df_bytes bytes = df_read_blob(r);
      df_value outputs = bytes.size ? df_encoded(bytes.data, bytes.size) : df_empty();
      if (r->failed || a != DF_OUTPUTS || !df_edit_outputs(&e, id, outputs)) goto done;
    } else if (op == EDIT_SET || op == EDIT_PRODUCED_SET || op == EDIT_RETRACT) {
      df_bytes value = df_read_blob(r);
      df_value v = df_encoded(value.data, value.size);
      if (r->failed ||
          !(op == EDIT_RETRACT ? df_edit_retract(&e, id, a, v) : df_edit_set(&e, id, a, v)))
        goto done;
      if (op == EDIT_PRODUCED_SET) ((edit_item *)e.items)[e.count - 1].produced = true;
    } else
      goto done;
  }
  if (!df_end(r))
    goto done;
  if (df_edit_apply(s, &e) != DF_OK)
    ok = reject(p, df_store_error(s));
  else
    ok = pending(p, s);
done:
  df_edit_free(&e);
  return ok;
}
static bool names(df_store *s, df_writer *w, peer *p) {
  MDB_txn *tx = NULL;
  MDB_cursor *cur = NULL;
  if (!df_check(s, mdb_txn_begin(s->env, NULL, MDB_RDONLY, &tx)))
    return false;
  int rc = mdb_cursor_open(tx, s->meta, &cur);
  if (!rc) {
    uint8_t prefix = 'N';
    MDB_val k = {1, &prefix}, v;
    for (MDB_cursor_op op = MDB_SET_RANGE;; op = MDB_NEXT) {
      rc = mdb_cursor_get(cur, &k, &v, op);
      if (rc || !k.mv_size || *(uint8_t *)k.mv_data != prefix)
        break;
      if (p && p->authorize && !permission(p, (const char *)k.mv_data + 1, k.mv_size - 1))
        continue;
      if (k.mv_size > LIMIT - w->size || !df_reserve(w, w->size + k.mv_size)) {
        rc = ENOMEM;
        break;
      }
      df_append(w, (uint8_t *)k.mv_data + 1, k.mv_size - 1);
      df_u8(w, 0);
    }
    mdb_cursor_close(cur);
  }
  mdb_txn_abort(tx);
  return df_check(s, rc == MDB_NOTFOUND ? 0 : rc);
}
static bool dispatch(df_database *db, peer *p) {
  df_reader r = {df_span(p->in.data + 4, p->in.size - 4), false};
  unsigned op = df_read8(&r);
  uint32_t ns = df_read32(&r);
  uint32_t n = df_count(&r, 8);
  for (uint32_t i = 0; i < n; ++i) {
    uint64_t ticket = df_read64(&r);
    ct_pair *ref = ct_map_get(&p->loans, ticket);
    if (!ref)
      return false;
    df_release((df_box *)ref->value);
    ct_map_erase(&p->loans, ticket);
  }
  if (r.failed)
    return false;
  df_u32(&p->out, 0);
  df_u8(&p->out, 0);
  if (!df_reserve(&p->out, 32))
    return false;
  df_store *s = NULL;
  bool revoked = false;
  if (op == OPEN) {
    char name[1025];
    if (!r.data.size || r.data.size >= sizeof name || memchr(r.data.data, 0, r.data.size))
      return false;
    memcpy(name, r.data.data, r.data.size);
    name[r.data.size] = 0;
    df_buffer error = {0};
    if (p->authorize && !permission(p, name, r.data.size))
      return reject(p, "cannot open namespace");
    s = df_namespace_find(db, name, &error);
    df_free(error.data);
    if (!s)
      return reject(p, "cannot open namespace");
    df_u32(&p->out, s->namespace_id);
    df_u8(&p->out, p->authorize || p->writable == s);
  } else {
    ct_pair *store = ct_map_get(&db->stores, ns);
    if (!store)
      return false;
    s = (df_store *)store->value;
    df_access access = p->authorize
                           ? permission(p, (const char *)s->scope->name, s->scope->name_size)
                       : p->writable == s ? DF_ACCESS_WRITE
                                          : DF_ACCESS_READ;
    revoked = access == DF_ACCESS_NONE;
    if (revoked && op != DROP)
      return reject(p, "namespace access denied");
    if ((op == EDIT || op == NEXT || op == FLUSH) && access != DF_ACCESS_WRITE)
      return reject(p, "read-only namespace");
  }
  if (!df_healthy(s))
    return reject(p, df_store_error(s));
  bool ok = false;
  switch (op) {
  case OPEN:
    ok = true;
    break;
  case NEXT:
    ok = df_end(&r);
    break;
  case NAMES:
    if (!df_end(&r))
      return false;
    if (!names(s, &p->out, p))
      return reject(p, df_store_error(s));
    ok = true;
    break;
  case POLL:
    ok = df_end(&r) && pending(p, s);
    break;
  case EDIT:
    ok = edit_request(p, s, &r);
    break;
  case WATCH:
    ok = subscribe(p, s, &r);
    break;
  case DROP: {
    uint64_t number = df_read64(&r);
    ct_pair *pair = ct_map_get(&p->subscriptions, number);
    if (!pair || ((subscription *)pair->value)->query->store != s || !df_end(&r))
      return false;
    remove_sub((subscription *)pair->value);
    ct_map_erase(&p->subscriptions, number);
    ok = true;
    break;
  }
  case GET: {
    uint64_t key = df_read64(&r);
    ok = df_end(&r) && lend(p, df_current(s, key));
    break;
  }
  case FLUSH:
    if (df_store_flush(s) != DF_OK)
      return reject(p, df_store_error(s));
    ok = df_end(&r);
    break;
  }
  if (ok && !p->out.failed && !p->out.data[4]) {
    df_u64(&p->out, revoked ? 0 : s->revision);
    df_u64(&p->out, revoked ? 0 : s->next_entity);
  }
  return ok && !p->out.failed && p->out.size <= LIMIT;
}

/* One request per peer per pass. A stalled worker cannot block the writer. */
static bool pump_one(df_database *db, peer *p) {
  if (!p->out.size) {
    for (;;) {
      size_t wanted =
          p->in.size < 4 ? 4 : 4 + (size_t)df_read32(&(df_reader){df_written(&p->in), false});
      if (wanted > LIMIT || !df_reserve(&p->in, wanted))
        return false;
      if (p->in.size == wanted)
        break;
      ssize_t rc = recv(p->fd, p->in.data + p->in.size, wanted - p->in.size, 0);
      if (rc < 0)
        return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
      if (!rc)
        return false;
      p->in.size += rc;
    }
    if (!dispatch(db, p))
      return false;
    df_store32(p->out.data, (uint32_t)p->out.size - 4);
    ct_buffer_clear(&p->in);
  }
  ssize_t rc = send(p->fd, p->out.data + p->sent, p->out.size - p->sent, SEND_FLAGS);
  if (rc < 0)
    return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
  if (!rc)
    return false;
  p->sent += rc;
  if (p->sent == p->out.size) {
    p->sent = 0;
    ct_buffer_clear(&p->out);
  }
  return true;
}
int df_host_descriptors(df_database *db, struct pollfd *fds, int space) {
  if (!db || !db->host || space < 0 || (space && !fds))
    return -1;
  int count = 0;
  for (peer *p = db->host->peers; p; p = p->next) {
    if (count == space)
      return -1;
    fds[count++] = (struct pollfd){p->fd, p->out.size ? POLLOUT : POLLIN, 0};
  }
  return count;
}

size_t df_host_pump(df_database *db) {
  host *h = db ? db->host : NULL;
  if (!h || h->pumping)
    return 0;
  h->pumping = true;
  size_t count = 0;
  peer **link = &h->peers;
  while (*link) {
    peer *p = *link;
    if (!pump_one(db, p)) {
      *link = p->next;
      peer_free(p);
    } else {
      ++count;
      link = &p->next;
    }
  }
  h->pumping = false;
  return count;
}

static bool transfer(int fd, uint8_t *data, size_t size, bool write) {
  while (size) {
    ssize_t n = write ? send(fd, data, size, SEND_FLAGS) : recv(fd, data, size, 0);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return false;
    size -= n;
    data += n;
  }
  return true;
}
static bool broken(df_store *s) {
  client *c = s->client;
  c->failed = true;
  for (size_t i = 0; i < c->stores.size; ++i)
    ((df_store *)c->stores.items[i].value)->scope->poisoned = true;
  return df_fail(s, "Datafriend connection lost or invalid reply");
}
/* Requests are serialized. Consume a complete response before dispatching
 * callbacks so nested requests can use the same socket. */
static bool call(df_store *s, unsigned op, df_bytes payload, df_writer *reply, df_reader *r) {
  client *c = s->client;
  if (c->failed || c->releases.failed)
    return broken(s);
  if (payload.size > LIMIT - 13 || c->releases.size > LIMIT - 13 - payload.size)
    return df_fail(s, "Datafriend request too large");
  df_writer w = {0};
  df_u32(&w, (uint32_t)(9 + c->releases.size + payload.size));
  df_u8(&w, op);
  df_u32(&w, s->namespace_id);
  df_u32(&w, (uint32_t)(c->releases.size / 8));
  df_append(&w, c->releases.data, c->releases.size);
  df_append(&w, payload.data, payload.size);
  bool sent = !w.failed && transfer(c->fd, w.data, w.size, true);
  df_writer_free(&w);
  ct_buffer_clear(&c->releases);
  uint8_t header[4];
  if (!sent || !transfer(c->fd, header, 4, false))
    return broken(s);
  uint32_t n = df_read32(&(df_reader){df_span(header, 4), false});
  if (!n || n > LIMIT - 4 || !df_reserve(reply, n) || !transfer(c->fd, reply->data, n, false))
    return broken(s);
  if (reply->data[0]) {
    size_t len = n - 1;
    if (len >= sizeof s->remote_error)
      len = sizeof s->remote_error - 1;
    memcpy(s->remote_error, reply->data + 1, len);
    s->remote_error[len] = 0;
    return df_fail(s, s->remote_error);
  }
  if (n < 17)
    return broken(s);
  df_reader meta = {df_span(reply->data + n - 16, 16), false};
  s->revision = df_read64(&meta);
  s->next_entity = df_read64(&meta);
  *r = (df_reader){df_span(reply->data + 1, n - 17), false};
  return true;
}
static df_store *open_client(client *c, const char *name, df_buffer *error) {
  *error = (df_buffer){0};
  size_t len = name ? strlen(name) : 0;
  if (!c || !len || len > 1024) {
    df_error(error, "invalid namespace");
    return NULL;
  }
  df_store *s = df_new_store((const uint8_t *)name, len, DF_BUFFERED, error);
  if (!s)
    return NULL;
  s->scoped = true;
  s->client = c;
  ++c->refs;
  df_writer reply = {0};
  df_reader r;
  bool ok = call(s, OPEN, df_text(name), &reply, &r);
  if (ok) {
    uint32_t id = df_read32(&r);
    s->remote_writable = df_read8(&r) != 0;
    if (!df_end(&r) || !id)
      ok = broken(s);
    else if (ct_map_get(&c->stores, id)) {
      /* A namespace watch may have opened this handle before the caller.
       * OPEN has already rechecked permission. Transfer close responsibility. */
      df_store *existing = (df_store *)ct_map_get(&c->stores, id)->value;
      if (existing->namespace_owned) {
        existing->namespace_owned = false;
        df_writer_free(&reply);
        df_close(s);
        return existing;
      }
      ok = df_fail(s, "namespace already open on this connection");
    } else if (!df_memory(s, ct_map_put(&c->stores, id, (uintptr_t)s)))
      ok = false;
    else
      s->namespace_id = id;
  }
  df_writer_free(&reply);
  if (!ok) {
    df_error(error, df_store_error(s));
    df_close(s);
    return NULL;
  }
  return s;
}
df_store *df_store_connect(int fd, const char *name, df_buffer *error) {
  *error = (df_buffer){0};
  client *c = calloc(1, sizeof(*c));
  int reader = -1;
  struct stat st;
  if (c && configure(fd, false))
    reader = handshake(fd, -1);
  if (reader != INLINE_VALUES &&
      (reader < 0 || fstat(reader, &st) || st.st_size <= 0 || (uint64_t)st.st_size > UINT32_MAX ||
       (c->base = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, reader, 0)) ==
           MAP_FAILED)) {
    df_error(error, "cannot map Datafriend shared memory");
    if (reader >= 0)
      close(reader);
    if (fd >= 0)
      close(fd);
    free(c);
    return NULL;
  }
  if (reader >= 0) {
    close(reader);
    c->size = st.st_size;
  }
  c->fd = fd;
  c->refs = 1;
  df_store *s = open_client(c, name, error);
  client_drop(c);
  return s;
}
df_store *df_store_sibling(df_store *s, const char *name, df_buffer *error) {
  return open_client(s ? s->client : NULL, name, error);
}
df_status df_store_namespaces(df_store *s, df_buffer *out) {
  *out = (df_buffer){0};
  if (!s || (!s->client && !s->database))
    return DF_ERROR;
  df_writer w = {0};
  if (s->client) {
    df_reader r;
    if (!call(s, NAMES, df_span(NULL, 0), &w, &r))
      goto fail;
    if (r.data.size && r.data.data[r.data.size - 1]) {
      broken(s);
      goto fail;
    }
    memmove(w.data, r.data.data, r.data.size);
    w.size = r.data.size;
  } else if (!names(s, &w, NULL))
    goto fail;
  out->data = w.data;
  out->size = w.size;
  return DF_OK;
fail:
  df_writer_free(&w);
  return DF_ERROR;
}
void df_client_close(df_store *s) {
  client *c = s->client;
  ct_map_erase(&c->stores, s->namespace_id);
  client_drop(c);
}
static bool simple(df_store *s, unsigned op, df_bytes payload) {
  df_writer reply = {0};
  df_reader r;
  bool ok = call(s, op, payload, &reply, &r) && (df_end(&r) || broken(s));
  df_writer_free(&reply);
  return ok;
}
bool df_client_counter(df_store *s) {
  return (s->remote_writable || df_fail(s, "read-only namespace")) &&
         simple(s, NEXT, df_span(NULL, 0));
}
bool df_client_flush(df_store *s) { return simple(s, FLUSH, df_span(NULL, 0)); }
static df_box *borrow(df_store *s, df_reader *r) {
  uint64_t ticket = df_read64(r);
  if (!ticket)
    return NULL;
  if (!s->client->base) {
    df_bytes data = df_read_blob(r);
    df_box *copy = !r->failed && data.size <= DF_LOCAL_VALUE_MAX ? df_box_new(data) : NULL;
    if (!copy)
      r->failed = true;
    return copy;
  }
  uint32_t offset = df_read32(r);
  uint32_t size = df_read32(r);
  uint64_t hash = df_read64(r);
  client *c = s->client;
  if (r->failed || size > DF_LOCAL_VALUE_MAX || offset >= c->size || size >= c->size - offset) {
    r->failed = true;
    return NULL;
  }
  shared_box *b = calloc(1, sizeof(*b));
  if (!b) {
    r->failed = true;
    return NULL;
  }
  b->box = (df_box){1, size, hash, c->base + offset};
  b->reader = c;
  b->ticket = ticket;
  ++c->refs;
  return &b->box;
}
df_status df_client_get(df_store *s, uint64_t key, df_value *out) {
  uint8_t k[8];
  df_store64(k, key);
  df_writer reply = {0};
  df_reader r;
  df_status status = DF_ERROR;
  if (call(s, GET, df_span(k, 8), &reply, &r)) {
    df_box *b = borrow(s, &r);
    ct_pair *p = ct_map_get(&s->transient, key);
    df_box *old = p ? (df_box *)p->value : NULL;
    if (!df_end(&r) || (b && !ct_map_put(&s->transient, key, (uintptr_t)b))) {
      df_release(b);
      broken(s);
    } else {
      if (b) {
        *out = df_box_ref(b);
        status = DF_OK;
      } else {
        ct_map_erase(&s->transient, key);
        status = DF_ABSENT;
      }
      df_release(old);
    }
  }
  df_writer_free(&reply);
  return status;
}

/* Remote results use normal df_view objects. Only the host runs the join.
 * Ordered indexes and range watches operate on the client's projection. */
static bool receive_view(df_query *q, df_reader *r, df_writer *ids) {
  df_store *s = q->store;
  df_view *v = q->result;
  df_changes_clear(v);
  v->reset = df_read8(r) != 0;
  v->membership = df_read8(r) != 0;
  uint32_t n = df_count(r, 16);
  if (v->reset) {
    df_boxes_clear(&v->facts);
    v->membership = true;
  }
  for (uint32_t i = 0; i < n; ++i) {
    uint64_t key = df_read64(r);
    df_box *next = borrow(s, r);
    df_box *old = df_view_box(v, key);
    /* Reuse an identical published box across overlapping subscriptions.
     * Its ticket survives until the last owner drops the reference. */
    if (s->view && v->source && next) {
      df_box *shared = df_view_box(s->view, key);
      if (df_box_equal(shared, next)) {
        df_release(next);
        next = df_retain(shared);
      }
    }
    if (r->failed)
      return false;
    if (df_box_equal(next, old)) {
      df_release(next);
      continue;
    }
    if ((!v->reset && q->indexes && !df_ranges_record(q, key, old)) ||
        !ct_map_put(&v->entities, key >> 32, 0) || !ct_map_put(&v->attributes, (uint32_t)key, 0) ||
        (next && !ct_map_put(&v->facts, key, (uintptr_t)next))) {
      df_release(next);
      return false;
    }
    if (!next)
      ct_map_erase(&v->facts, key);
    if (!v->reset)
      df_union_changed(s, v, key);
    df_release(old);
    /* Wildcard range projection enumerates the known column names. */
    if (q->all && !df_column_ensure(s, (uint32_t)key))
      return false;
  }
  if (r->failed)
    return false;
  if (v->reset && s->view && v->watching)
    df_union_rebuild(s);
  if (!ids || (!v->reset && !v->entities.size))
    return true;
  if (q->view_id)
    df_u64(ids, q->view_id);
  for (size_t i = 0; i < q->extra_views.size; ++i)
    df_u64(ids, q->extra_views.items[i].key);
  if (q->indexes && !df_ranges_update(q, v->reset ? NULL : ids))
    return false;
  return !ids->failed;
}
bool df_client_subscribe(df_query *q) {
  df_store *s = q->store;
  df_writer reply = {0};
  df_reader r;
  bool ok = call(s, WATCH, df_written(&q->key), &reply, &r);
  if (ok) {
    uint64_t id = df_read64(&r);
    if (!id || !receive_view(q, &r, NULL) || !df_end(&r) ||
        !ct_map_put(&s->client->queries, id, (uintptr_t)q))
      ok = broken(s);
    else
      q->remote_id = id;
  }
  df_writer_free(&reply);
  return ok;
}
void df_client_unsubscribe(df_query *q) {
  df_store *s = q->store;
  ct_map_erase(&s->client->queries, q->remote_id);
  uint8_t id[8];
  df_store64(id, q->remote_id);
  if (!s->client->failed && !simple(s, DROP, df_span(id, 8)))
    broken(s);
}
static int by_id(const void *a, const void *b) { return memcmp(a, b, 8); }
static df_status update(df_store *s, unsigned op, df_bytes payload, const uint64_t *handled,
                        size_t count) {
  df_writer reply = {0}, ids = {0};
  df_reader r;
  df_status status = DF_ERROR;
  if (!call(s, op, payload, &reply, &r))
    goto done;
  df_boxes_clear(&s->transient);
  df_u32(&ids, 0);
  bool reset = false;
  for (;;) {
    uint64_t id = df_read64(&r);
    if (!id)
      break;
    ct_pair *p = ct_map_get(&s->client->queries, id);
    df_query *q = p ? (df_query *)p->value : NULL;
    if (!q || q->store != s || !receive_view(q, &r, &ids)) {
      broken(s);
      goto done;
    }
    reset |= q->result->reset;
  }
  if (!df_end(&r) || ids.failed) {
    broken(s);
    goto done;
  }
  size_t kept = 0;
  for (size_t i = 4; i < ids.size; i += 8) {
    uint64_t id = df_integer(df_span(ids.data + i, 8));
    size_t j = 0;
    while (j < count && handled[j] != id)
      ++j;
    if (j == count)
      memmove(ids.data + 4 + 8 * kept++, ids.data + i, 8);
  }
  df_store32(ids.data, (uint32_t)kept);
  if (kept > 1)
    qsort(ids.data + 4, kept, 8, by_id);
  if (reset)
    df_notify_reset(s);
  else
    df_notify(s, df_span(ids.data, 4 + 8 * kept));
  status = DF_OK;
done:
  df_writer_free(&ids);
  df_writer_free(&reply);
  return status;
}
df_status df_store_poll(df_store *s) {
  if (!s || !s->client || !df_healthy(s))
    return DF_ERROR;
  return update(s, POLL, df_span(NULL, 0), NULL, 0);
}
df_status df_client_edit(df_store *s, df_edit *e, const uint64_t *handled, size_t count) {
  df_writer w = {0};
  df_status status = DF_ERROR;
  if (!s->remote_writable || (e->store && e->store != s) || e->count > UINT32_MAX) {
    df_fail(s, "read-only namespace or mismatched edit");
    df_edit_clear(e);
    return DF_ERROR;
  }
  df_u64(&w, e->first_entity);
  df_u64(&w, e->next_entity);
  df_u32(&w, (uint32_t)e->count);
  for (size_t i = 0; i < e->count; ++i) {
    edit_item item = ((edit_item *)e->items)[i];
    df_u8(&w, item.produced ? EDIT_PRODUCED_SET : item.op);
    df_u32(&w, item.entity);
    df_u32(&w, item.attribute);
    if (item.op == EDIT_SET || item.op == EDIT_RETRACT || item.op == EDIT_OUTPUTS)
      df_blob(&w, df_span(e->data ? e->data + item.offset : NULL, item.size));
  }
  df_edit_clear(e);
  if (df_memory(s, !w.failed))
    status = update(s, EDIT, df_written(&w), handled, count);
  df_writer_free(&w);
  return status;
}
/* One ordinary watch per namespace. Reconcile in catalog order so an idle
 * poll needs no new subscriptions. Keep the results separate: two namespaces
 * can have exactly the same (entity, attribute) keys. */
typedef struct {
  df_store *store;
  df_watch *watch;
} namespace_entry;
struct df_namespace_watch {
  df_store *anchor;
  df_query_spec query;
  df_writer key;
  df_namespace_options options;
  namespace_entry *entries;
  size_t count, capacity;
  bool dirty, polling;
  df_match clauses[];
};

static void namespace_changed(void *context, df_view *result) {
  (void)result;
  ((df_namespace_watch *)context)->dirty = true;
}
static df_store *namespace_store(df_store *anchor, const char *name) {
  df_buffer error = {0};
  df_store *s;
  if (anchor->client) {
    ct_map *stores = &anchor->client->stores;
    for (size_t i = 0; i < stores->size; ++i) {
      s = (df_store *)stores->items[i].value;
      if (!strcmp(s->scope->name, name))
        return s;
    }
    s = df_store_sibling(anchor, name, &error);
    if (s)
      s->namespace_owned = true;
  } else
    s = df_namespace_find(anchor->database, name, &error);
  df_free(error.data);
  return s;
}
static void release_entry(namespace_entry entry) {
  df_store *s = entry.store;
  df_watch_remove(s, &entry.watch);
  if (!--s->namespace_users && s->namespace_owned)
    df_close(s);
}
static void clear_entries(df_namespace_watch *w) {
  while (w->count)
    release_entry(w->entries[--w->count]);
  w->dirty = true;
}
void df_namespaces_remove(df_namespace_watch **ptr) {
  df_namespace_watch *w = ptr ? *ptr : NULL;
  if (!w || w->polling)
    return;
  *ptr = NULL;
  clear_entries(w);
  --w->anchor->namespace_users;
  df_writer_free(&w->key);
  free(w->entries);
  free(w);
}
df_view *df_namespaces_next(df_namespace_watch *w, size_t *cursor) {
  while (w && cursor && *cursor < w->count) {
    df_view *v = w->entries[(*cursor)++].watch->result;
    if (df_view_size(v))
      return v;
  }
  return NULL;
}
static bool insert_entry(df_namespace_watch *w, size_t i, const char *name) {
  if (w->count == w->capacity) {
    size_t capacity = w->capacity ? w->capacity * 2 : 8;
    namespace_entry *entries = realloc(w->entries, capacity * sizeof(*entries));
    if (!entries)
      return false;
    w->entries = entries;
    w->capacity = capacity;
  }
  df_store *s = namespace_store(w->anchor, name);
  if (!s)
    return false;
  ++s->namespace_users;
  df_watch *watch = df_watch_query(s, w->query, (df_closure){namespace_changed, w});
  if (!watch) {
    release_entry((namespace_entry){s, NULL});
    return false;
  }
  memmove(w->entries + i + 1, w->entries + i, (w->count - i) * sizeof(*w->entries));
  w->entries[i] = (namespace_entry){s, watch};
  ++w->count;
  return true;
}
static void remove_entry(df_namespace_watch *w, size_t i) {
  release_entry(w->entries[i]);
  --w->count;
  memmove(w->entries + i, w->entries + i + 1, (w->count - i) * sizeof(*w->entries));
  w->dirty = true;
}
df_status df_namespaces_poll(df_namespace_watch *w) {
  if (!w || w->polling)
    return DF_ERROR;
  w->polling = true;
  df_buffer names = {0};
  if (df_store_namespaces(w->anchor, &names) != DF_OK)
    goto fail;
  size_t i = 0;
  for (size_t off = 0; off < names.size;) {
    const char *name = (const char *)names.data + off;
    off += strlen(name) + 1;
    if (w->options.include && !w->options.include(w->options.context, name))
      continue;
    while (i < w->count && strcmp(w->entries[i].store->scope->name, name) < 0)
      remove_entry(w, i);
    if (i == w->count || strcmp(w->entries[i].store->scope->name, name)) {
      if (!insert_entry(w, i, name))
        goto fail;
    }
    ++i;
  }
  while (w->count > i)
    remove_entry(w, w->count - 1);
  /* A cached subscription may have changes pending even on the first poll.
   * Check permissions again at delivery, including after a concurrent revoke. */
  if (w->anchor->client)
    for (i = 0; i < w->count; ++i)
      if (df_store_poll(w->entries[i].store) != DF_OK)
        goto fail;
  df_free(names.data);
  if (w->dirty) {
    w->dirty = false;
    if (w->options.changed)
      w->options.changed(w->options.context, w);
  }
  w->polling = false;
  return DF_OK;
fail:
  df_free(names.data);
  clear_entries(w);
  w->polling = false;
  return DF_ERROR;
}
df_namespace_watch *df_watch_namespaces(df_store *anchor, df_query_spec spec,
                                         df_namespace_options options) {
  if (!anchor || (!anchor->database && !anchor->client))
    return NULL;
  /* Save the normalized query once. Constants for future subscriptions
   * borrow bytes from this key, independent of the caller's buffers. */
  df_writer key = {0};
  if (!df_query_template(anchor, spec, &key))
    return NULL;
  df_namespace_watch *w = calloc(1, sizeof(*w) + spec.count * sizeof(df_match));
  df_reader r = {df_written(&key), false};
  if (!w || !read_spec(&r, w->clauses, &w->query)) {
    df_writer_free(&key);
    free(w);
    return NULL;
  }
  ++anchor->namespace_users;
  w->anchor = anchor;
  w->key = key;
  w->options = options;
  w->dirty = true;
  if (df_namespaces_poll(w) != DF_OK)
    df_namespaces_remove(&w);
  return w;
}
#endif /* DATAFRIEND_IPC */
