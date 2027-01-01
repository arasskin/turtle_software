#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_namespace.h"
#ifdef DATAFRIEND_IPC
#include "datafriend_ipc.h"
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
typedef struct DatafriendSubscription {
  struct DatafriendSubscription *next;
  DatafriendQuery *query;
  uint64_t id;
  ContainersMap dirty;
  bool reset, membership;
} DatafriendInternalSubscription;
typedef struct DatafriendPeer {
  struct DatafriendPeer *next;
  int fd;
  DatafriendDatabase *writable;
  DatafriendAuthorizeFn authorize;
  void *context;
  ContainersMap subscriptions, loans;
  uint64_t serial;
  DatafriendWriter in, out;
  size_t sent;
} DatafriendPeer;
typedef struct DatafriendHost {
  uint8_t *base;
  size_t size, used, refs;
  uint32_t free[CLASSES]; /* one-based byte offsets */
  int reader;
  DatafriendPeer *peers;
  bool pumping, closing;
} DatafriendInternalHost;
typedef struct DatafriendClient {
  int fd;
  size_t refs, size;
  uint8_t *base;
  ContainersMap namespaces, queries;
  DatafriendWriter releases;
  bool failed;
} DatafriendInternalClient;
typedef struct DatafriendSharedBox {
  DatafriendBox box;
  DatafriendInternalHost *owner;
  DatafriendInternalClient *reader;
  uint64_t ticket;
} DatafriendSharedBox;

static void datafriend_host_drop(DatafriendInternalHost *h) {
  if (--h->refs)
    return;
  munmap(h->base, h->size);
  close(h->reader);
  free(h);
}
static void datafriend_client_drop(DatafriendInternalClient *c) {
  if (--c->refs)
    return;
  close(c->fd);
  munmap(c->base, c->size);
  containers_map_free(&c->queries);
  containers_map_free(&c->namespaces);
  datafriend_writer_free(&c->releases);
  free(c);
}
static unsigned datafriend_size_class(size_t n) {
  unsigned i = 4;
  while (((size_t)1 << i) < n + 1)
    ++i;
  return i;
}
/* Mutable reference counts and all pointers stay in private memory. The
 * allocator only writes into a slot after its last local and remote owner
 * has released it. Even opaque values have one trailing byte for text. */
DatafriendBox *datafriend_host_box(DatafriendDatabase *s, DatafriendBytes value) {
  DatafriendInternalHost *h = s->host;
  if (value.size > DF_LOCAL_VALUE_MAX)
    return NULL;
  unsigned i = datafriend_size_class(value.size);
  size_t n = (size_t)1 << i;
  if (i >= CLASSES || (!h->free[i] && h->size - h->used < n))
    return NULL;
  DatafriendSharedBox *b = DATAFRIEND_CALLOC(1, sizeof(*b));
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
  b->box = (DatafriendBox){1, (uint32_t)value.size, datafriend_hash(value), data};
  b->owner = h;
  ++h->refs;
  return &b->box;
}
void datafriend_shared_release(DatafriendBox *box) {
  DatafriendSharedBox *b = (DatafriendSharedBox *)box;
  if (b->owner) {
    DatafriendInternalHost *h = b->owner;
    unsigned i = datafriend_size_class(box->size);
    if (!h->closing)
      memcpy(box->data, &h->free[i], sizeof(uint32_t));
    h->free[i] = (uint32_t)(box->data - h->base) + 1;
    datafriend_host_drop(h);
  } else {
    DatafriendInternalClient *c = b->reader;
    datafriend_u64(&c->releases, b->ticket);
    datafriend_client_drop(c);
  }
  free(b);
}

DatafriendStatus datafriend_host_enable(DatafriendStorage *db, size_t size, DatafriendBuffer *error) {
  *error = (DatafriendBuffer){0};
  if (!db || db->host || db->namespaces.size || size > UINT32_MAX) {
    datafriend_error(error, "enable sharing once before opening namespaces, with a size below 4 GiB");
    return DF_ERROR;
  }
  if (!size)
    size = LIMIT;
  DatafriendInternalHost *h = DATAFRIEND_CALLOC(1, sizeof(*h));
  if (!h) {
    datafriend_error(error, "out of memory");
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
  datafriend_error(error, strerror(errno));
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
static bool datafriend_configure(int fd, bool nonblocking) {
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
static int datafriend_handshake(int fd, int send_fd) {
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
static DatafriendStatus datafriend_attach(DatafriendStorage *db, int fd, DatafriendDatabase *writable, DatafriendAuthorizeFn authorize,
                        void *context, DatafriendBuffer *error) {
  *error = (DatafriendBuffer){0};
  DatafriendPeer *p = DATAFRIEND_CALLOC(1, sizeof(*p));
  if (!db || !db->host || db->host->pumping || !p || (writable && writable->storage != db) ||
      !datafriend_configure(fd, true) || datafriend_handshake(fd, authorize ? INLINE_VALUES : db->host->reader)) {
    datafriend_error(error, "cannot attach Datafriend socket");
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

DatafriendStatus datafriend_host_attach(DatafriendStorage *db, int fd, DatafriendDatabase *writable, DatafriendBuffer *error) {
  return datafriend_attach(db, fd, writable, NULL, NULL, error);
}
DatafriendStatus datafriend_host_attach_restricted(DatafriendStorage *db, int fd, DatafriendAuthorizeFn authorize,
                                    void *context, DatafriendBuffer *error) {
  if (!authorize) {
    if (fd >= 0)
      close(fd);
    *error = (DatafriendBuffer){0};
    datafriend_error(error, "missing namespace authorization");
    return DF_ERROR;
  }
  return datafriend_attach(db, fd, NULL, authorize, context, error);
}
static DatafriendAccess datafriend_permission(DatafriendPeer *p, const char *name, size_t n) {
  DatafriendAccess access = p->authorize(p->context, name, n);
  return access == DF_ACCESS_READ || access == DF_ACCESS_WRITE ? access : DF_ACCESS_NONE;
}

void datafriend_host_reset(DatafriendQuery *q) {
  for (DatafriendInternalSubscription *sub = q->subscribers; sub; sub = sub->next)
    sub->reset = true;
}
void datafriend_host_membership(DatafriendQuery *q) {
  for (DatafriendInternalSubscription *sub = q->subscribers; sub; sub = sub->next)
    sub->membership = true;
}
void datafriend_host_changed(DatafriendQuery *q, uint64_t key) {
  for (DatafriendInternalSubscription *sub = q->subscribers; sub; sub = sub->next)
    if (!sub->reset && !containers_map_put(&sub->dirty, key, 0))
      sub->reset = true;
}
static void datafriend_remove_sub(DatafriendInternalSubscription *sub) {
  DatafriendQuery *q = sub->query;
  DatafriendInternalSubscription **link = &q->subscribers;
  while (*link != sub)
    link = &(*link)->next;
  *link = sub->next;
  datafriend_wire_unsubscribe(q->ns, sub->id);
  containers_map_free(&sub->dirty);
  free(sub);
}
static void datafriend_peer_free(DatafriendPeer *p) {
  close(p->fd);
  for (size_t i = 0; i < p->subscriptions.size; ++i)
    datafriend_remove_sub((DatafriendInternalSubscription *)p->subscriptions.items[i].value);
  containers_map_free(&p->subscriptions);
  datafriend_boxes_free(&p->loans);
  datafriend_writer_free(&p->in);
  datafriend_writer_free(&p->out);
  free(p);
}
void datafriend_host_close(DatafriendStorage *db) {
  DatafriendInternalHost *h = db->host;
  if (!h)
    return;
  h->closing = true;
  while (h->peers) {
    DatafriendPeer *p = h->peers;
    h->peers = p->next;
    datafriend_peer_free(p);
  }
  datafriend_host_drop(h);
}

/* A delivery owns one ticket regardless of client-local references. Clients
 * can return only tickets their own connection currently holds. */
static bool datafriend_lend(DatafriendPeer *p, DatafriendBox *b) {
  DatafriendWriter *w = &p->out;
  if (!b) {
    datafriend_u64(w, 0);
    return !w->failed;
  }
  if (p->authorize) {
    if (w->size > LIMIT - 12 - b->size)
      return false;
    datafriend_u64(w, 1);
    datafriend_blob(w, datafriend_box_bytes(b));
    return !w->failed;
  }
  if (w->size > LIMIT - 24 || !++p->serial || !containers_map_put(&p->loans, p->serial, (uintptr_t)b))
    return false;
  datafriend_retain(b);
  datafriend_u64(w, p->serial);
  datafriend_u32(w, (uint32_t)(b->data - ((DatafriendSharedBox *)b)->owner->base));
  datafriend_u32(w, b->size);
  datafriend_u64(w, b->hash);
  return !w->failed;
}
static bool datafriend_publish(DatafriendPeer *p, uint64_t number, DatafriendInternalSubscription *sub) {
  DatafriendView *v = sub->query->result;
  ContainersMap *keys = sub->reset ? &v->facts : &sub->dirty;
  datafriend_u64(&p->out, number);
  datafriend_u8(&p->out, sub->reset);
  datafriend_u8(&p->out, sub->membership);
  datafriend_u32(&p->out, (uint32_t)keys->size);
  for (size_t j = 0; j < keys->size; ++j) {
    uint64_t key = keys->items[j].key;
    datafriend_u64(&p->out, key);
    if (!datafriend_lend(p, datafriend_view_box(v, key)))
      return false;
  }
  containers_map_clear(&sub->dirty);
  sub->reset = sub->membership = false;
  return !p->out.failed;
}
static bool datafriend_pending(DatafriendPeer *p, DatafriendDatabase *s) {
  for (size_t i = 0; i < p->subscriptions.size; ++i) {
    ContainersPair pair = p->subscriptions.items[i];
    DatafriendInternalSubscription *sub = (DatafriendInternalSubscription *)pair.value;
    if (sub->query->ns == s && (sub->reset || sub->dirty.size) && !datafriend_publish(p, pair.key, sub))
      return false;
  }
  datafriend_u64(&p->out, 0);
  return !p->out.failed;
}
static bool datafriend_reject(DatafriendPeer *p, const char *reason) {
  p->out.size = 4;
  datafriend_u8(&p->out, 1);
  datafriend_append(&p->out, reason, strlen(reason));
  return !p->out.failed;
}
/* Decode the normalized native query key produced by datafriend_subscribe_direct.
 * Pass it through the same validation and planning path as local queries. */
static bool datafriend_read_spec(DatafriendReader *r, DatafriendMatch *m, DatafriendQuerySpec *spec) {
  unsigned version = datafriend_read8(r);
  if (version != 2 && version != 3)
    return false;
  bool all = datafriend_read8(r) != 0;
  uint32_t n = datafriend_count(r, 7);
  if (n > 32)
    return false;
  for (uint32_t i = 0; i < n; ++i) {
    m[i].attribute = datafriend_read32(r);
    m[i].project = datafriend_read8(r);
    if (m[i].project > (version == 2 ? 1 : DF_PULL))
      return false;
    DatafriendValue *terms[] = {&m[i].entity, &m[i].value};
    for (int j = 0; j < 2; ++j) {
      unsigned var = datafriend_read8(r);
      if (var)
        *terms[j] = datafriend_var(var - 1);
      else {
        DatafriendBytes value = datafriend_read_blob(r);
        *terms[j] = datafriend_encoded(value.data, value.size);
      }
    }
  }
  *spec = (DatafriendQuerySpec){m, n, all};
  return datafriend_end(r);
}
static bool datafriend_ipc_subscribe(DatafriendPeer *p, DatafriendDatabase *s, DatafriendReader *r) {
  DatafriendMatch m[32];
  DatafriendQuerySpec spec;
  if (!datafriend_read_spec(r, m, &spec))
    return false;
  uint64_t id;
  if (!datafriend_subscribe_direct(s, spec, &id))
    return datafriend_reject(p, datafriend_database_error(s));
  DatafriendInternalSubscription *sub = DATAFRIEND_CALLOC(1, sizeof(*sub));
  if (!sub || !++p->serial || !containers_map_put(&p->subscriptions, p->serial, (uintptr_t)sub)) {
    free(sub);
    datafriend_wire_unsubscribe(s, id);
    return false;
  }
  DatafriendQuery *q = (DatafriendQuery *)containers_map_get(&s->views, id)->value;
  sub->query = q;
  sub->id = id;
  sub->reset = true;
  sub->next = q->subscribers;
  q->subscribers = sub;
  return datafriend_publish(p, p->serial, sub);
}
static bool datafriend_edit_request(DatafriendPeer *p, DatafriendDatabase *s, DatafriendReader *r) {
  DatafriendEdit e = {0};
  uint64_t first = datafriend_read64(r);
  uint64_t next = datafriend_read64(r);
  if (first || next) {
    if (!first || next <= first || next > UINT64_C(1) + UINT32_MAX)
      return false;
    e.ns = s;
    e.first_entity = first;
    e.next_entity = next;
  }
  uint32_t count = datafriend_count(r, 9);
  bool ok = false;
  for (uint32_t i = 0; i < count; ++i) {
    unsigned op = datafriend_read8(r);
    uint32_t id = datafriend_read32(r);
    uint32_t a = datafriend_read32(r);
    if (op == EDIT_DELETE) {
      if (!datafriend_edit_delete(&e, id))
        goto done;
    } else if (op == EDIT_UNSET) {
      if (!datafriend_unset(&e, id, a))
        goto done;
    } else if (op == EDIT_OUTPUTS) {
      DatafriendBytes bytes = datafriend_read_blob(r);
      DatafriendValue outputs = bytes.size ? datafriend_encoded(bytes.data, bytes.size) : datafriend_empty();
      if (r->failed || !datafriend_edit_outputs(&e, id, a, outputs)) goto done;
    } else if (op == EDIT_SET || op == EDIT_PRODUCED_SET || op == EDIT_RETRACT) {
      DatafriendBytes value = datafriend_read_blob(r);
      DatafriendValue v = datafriend_encoded(value.data, value.size);
      if (r->failed ||
          !(op == EDIT_RETRACT ? datafriend_edit_retract(&e, id, a, v) : datafriend_set(&e, id, a, v)))
        goto done;
      if (op == EDIT_PRODUCED_SET) ((DatafriendEditItem *)e.items)[e.count - 1].produced = true;
    } else
      goto done;
  }
  if (!datafriend_end(r))
    goto done;
  if (datafriend_edit_apply(s, &e) != DF_OK)
    ok = datafriend_reject(p, datafriend_database_error(s));
  else
    ok = datafriend_pending(p, s);
done:
  datafriend_edit_free(&e);
  return ok;
}
static bool datafriend_names(DatafriendDatabase *s, DatafriendWriter *w, DatafriendPeer *p) {
  MDB_txn *tx = NULL;
  MDB_cursor *cur = NULL;
  if (!datafriend_check(s, mdb_txn_begin(s->env, NULL, MDB_RDONLY, &tx)))
    return false;
  int rc = mdb_cursor_open(tx, s->meta, &cur);
  if (!rc) {
    uint8_t prefix = 'N';
    MDB_val k = {1, &prefix}, v;
    for (MDB_cursor_op op = MDB_SET_RANGE;; op = MDB_NEXT) {
      rc = mdb_cursor_get(cur, &k, &v, op);
      if (rc || !k.mv_size || *(uint8_t *)k.mv_data != prefix)
        break;
      if (p && p->authorize && !datafriend_permission(p, (const char *)k.mv_data + 1, k.mv_size - 1))
        continue;
      if (k.mv_size > LIMIT - w->size || !datafriend_reserve(w, w->size + k.mv_size)) {
        rc = ENOMEM;
        break;
      }
      datafriend_append(w, (uint8_t *)k.mv_data + 1, k.mv_size - 1);
      datafriend_u8(w, 0);
    }
    mdb_cursor_close(cur);
  }
  mdb_txn_abort(tx);
  return datafriend_check(s, rc == MDB_NOTFOUND ? 0 : rc);
}
static bool datafriend_dispatch(DatafriendStorage *db, DatafriendPeer *p) {
  DatafriendReader r = {datafriend_span(p->in.data + 4, p->in.size - 4), false};
  unsigned op = datafriend_read8(&r);
  uint32_t ns = datafriend_read32(&r);
  uint32_t n = datafriend_count(&r, 8);
  for (uint32_t i = 0; i < n; ++i) {
    uint64_t ticket = datafriend_read64(&r);
    ContainersPair *ref = containers_map_get(&p->loans, ticket);
    if (!ref)
      return false;
    datafriend_release((DatafriendBox *)ref->value);
    containers_map_erase(&p->loans, ticket);
  }
  if (r.failed)
    return false;
  datafriend_u32(&p->out, 0);
  datafriend_u8(&p->out, 0);
  if (!datafriend_reserve(&p->out, 32))
    return false;
  DatafriendDatabase *s = NULL;
  bool revoked = false;
  if (op == OPEN) {
    char name[1025];
    if (!r.data.size || r.data.size >= sizeof name || memchr(r.data.data, 0, r.data.size))
      return false;
    memcpy(name, r.data.data, r.data.size);
    name[r.data.size] = 0;
    DatafriendBuffer error = {0};
    if (p->authorize && !datafriend_permission(p, name, r.data.size))
      return datafriend_reject(p, "cannot open namespace");
    s = datafriend_database_find(db, name, &error);
    datafriend_free(error.data);
    if (!s)
      return datafriend_reject(p, "cannot open namespace");
    datafriend_u32(&p->out, s->namespace_id);
    datafriend_u8(&p->out, p->authorize || p->writable == s);
  } else {
    ContainersPair *entry = containers_map_get(&db->namespaces, ns);
    if (!entry)
      return false;
    s = (DatafriendDatabase *)entry->value;
    DatafriendAccess access = p->authorize
                           ? datafriend_permission(p, (const char *)s->scope->name, s->scope->name_size)
                       : p->writable == s ? DF_ACCESS_WRITE
                                          : DF_ACCESS_READ;
    revoked = access == DF_ACCESS_NONE;
    if (revoked && op != DROP)
      return datafriend_reject(p, "namespace access denied");
    if ((op == EDIT || op == NEXT || op == FLUSH) && access != DF_ACCESS_WRITE)
      return datafriend_reject(p, "read-only namespace");
  }
  if (!datafriend_healthy(s))
    return datafriend_reject(p, datafriend_database_error(s));
  bool ok = false;
  switch (op) {
  case OPEN:
    ok = true;
    break;
  case NEXT:
    ok = datafriend_end(&r);
    break;
  case NAMES:
    if (!datafriend_end(&r))
      return false;
    if (!datafriend_names(s, &p->out, p))
      return datafriend_reject(p, datafriend_database_error(s));
    ok = true;
    break;
  case POLL:
    ok = datafriend_end(&r) && datafriend_pending(p, s);
    break;
  case EDIT:
    ok = datafriend_edit_request(p, s, &r);
    break;
  case WATCH:
    ok = datafriend_ipc_subscribe(p, s, &r);
    break;
  case DROP: {
    uint64_t number = datafriend_read64(&r);
    ContainersPair *pair = containers_map_get(&p->subscriptions, number);
    if (!pair || ((DatafriendInternalSubscription *)pair->value)->query->ns != s || !datafriend_end(&r))
      return false;
    datafriend_remove_sub((DatafriendInternalSubscription *)pair->value);
    containers_map_erase(&p->subscriptions, number);
    ok = true;
    break;
  }
  case GET: {
    uint64_t key = datafriend_read64(&r);
    ok = datafriend_end(&r) && datafriend_lend(p, datafriend_current(s, key));
    break;
  }
  case FLUSH:
    if (datafriend_database_flush(s) != DF_OK)
      return datafriend_reject(p, datafriend_database_error(s));
    ok = datafriend_end(&r);
    break;
  }
  if (ok && !p->out.failed && !p->out.data[4]) {
    datafriend_u64(&p->out, revoked ? 0 : s->revision);
    datafriend_u64(&p->out, revoked ? 0 : s->next_entity);
  }
  return ok && !p->out.failed && p->out.size <= LIMIT;
}

/* One request per peer per pass. A stalled worker cannot block the writer. */
static bool datafriend_pump_one(DatafriendStorage *db, DatafriendPeer *p) {
  if (!p->out.size) {
    for (;;) {
      size_t wanted =
          p->in.size < 4 ? 4 : 4 + (size_t)datafriend_read32(&(DatafriendReader){datafriend_written(&p->in), false});
      if (wanted > LIMIT || !datafriend_reserve(&p->in, wanted))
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
    if (!datafriend_dispatch(db, p))
      return false;
    datafriend_store32(p->out.data, (uint32_t)p->out.size - 4);
    containers_buffer_clear(&p->in);
  }
  ssize_t rc = send(p->fd, p->out.data + p->sent, p->out.size - p->sent, SEND_FLAGS);
  if (rc < 0)
    return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
  if (!rc)
    return false;
  p->sent += rc;
  if (p->sent == p->out.size) {
    p->sent = 0;
    containers_buffer_clear(&p->out);
  }
  return true;
}
int datafriend_host_descriptors(DatafriendStorage *db, struct pollfd *fds, int space) {
  if (!db || !db->host || space < 0 || (space && !fds))
    return -1;
  int count = 0;
  for (DatafriendPeer *p = db->host->peers; p; p = p->next) {
    if (count == space)
      return -1;
    fds[count++] = (struct pollfd){p->fd, p->out.size ? POLLOUT : POLLIN, 0};
  }
  return count;
}

size_t datafriend_host_pump(DatafriendStorage *db) {
  DatafriendInternalHost *h = db ? db->host : NULL;
  if (!h || h->pumping)
    return 0;
  h->pumping = true;
  size_t count = 0;
  DatafriendPeer **link = &h->peers;
  while (*link) {
    DatafriendPeer *p = *link;
    if (!datafriend_pump_one(db, p)) {
      *link = p->next;
      datafriend_peer_free(p);
    } else {
      ++count;
      link = &p->next;
    }
  }
  h->pumping = false;
  return count;
}

static bool datafriend_transfer(int fd, uint8_t *data, size_t size, bool write) {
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
static bool datafriend_broken(DatafriendDatabase *s) {
  DatafriendInternalClient *c = s->client;
  c->failed = true;
  for (size_t i = 0; i < c->namespaces.size; ++i)
    ((DatafriendDatabase *)c->namespaces.items[i].value)->scope->poisoned = true;
  return datafriend_fail(s, "Datafriend connection lost or invalid reply");
}
/* Requests are serialized. Consume a complete response before dispatching
 * callbacks so nested requests can use the same socket. */
static bool datafriend_ipc_call(DatafriendDatabase *s, unsigned op, DatafriendBytes payload, DatafriendWriter *reply, DatafriendReader *r) {
  DatafriendInternalClient *c = s->client;
  if (c->failed || c->releases.failed)
    return datafriend_broken(s);
  if (payload.size > LIMIT - 13 || c->releases.size > LIMIT - 13 - payload.size)
    return datafriend_fail(s, "Datafriend request too large");
  DatafriendWriter w = {0};
  datafriend_u32(&w, (uint32_t)(9 + c->releases.size + payload.size));
  datafriend_u8(&w, op);
  datafriend_u32(&w, s->namespace_id);
  datafriend_u32(&w, (uint32_t)(c->releases.size / 8));
  datafriend_append(&w, c->releases.data, c->releases.size);
  datafriend_append(&w, payload.data, payload.size);
  bool sent = !w.failed && datafriend_transfer(c->fd, w.data, w.size, true);
  datafriend_writer_free(&w);
  containers_buffer_clear(&c->releases);
  uint8_t header[4];
  if (!sent || !datafriend_transfer(c->fd, header, 4, false))
    return datafriend_broken(s);
  uint32_t n = datafriend_read32(&(DatafriendReader){datafriend_span(header, 4), false});
  if (!n || n > LIMIT - 4 || !datafriend_reserve(reply, n) || !datafriend_transfer(c->fd, reply->data, n, false))
    return datafriend_broken(s);
  if (reply->data[0]) {
    size_t len = n - 1;
    if (len >= sizeof s->remote_error)
      len = sizeof s->remote_error - 1;
    memcpy(s->remote_error, reply->data + 1, len);
    s->remote_error[len] = 0;
    return datafriend_fail(s, s->remote_error);
  }
  if (n < 17)
    return datafriend_broken(s);
  DatafriendReader meta = {datafriend_span(reply->data + n - 16, 16), false};
  s->revision = datafriend_read64(&meta);
  s->next_entity = datafriend_read64(&meta);
  *r = (DatafriendReader){datafriend_span(reply->data + 1, n - 17), false};
  return true;
}
static DatafriendDatabase *datafriend_open_client(DatafriendInternalClient *c, const char *name, DatafriendBuffer *error) {
  *error = (DatafriendBuffer){0};
  size_t len = name ? strlen(name) : 0;
  if (!c || !len || len > 1024) {
    datafriend_error(error, "invalid namespace");
    return NULL;
  }
  DatafriendDatabase *s = datafriend_new_database((const uint8_t *)name, len, DF_BUFFERED, error);
  if (!s)
    return NULL;
  s->scoped = true;
  s->client = c;
  ++c->refs;
  DatafriendWriter reply = {0};
  DatafriendReader r;
  bool ok = datafriend_ipc_call(s, OPEN, datafriend_text(name), &reply, &r);
  if (ok) {
    uint32_t id = datafriend_read32(&r);
    s->remote_writable = datafriend_read8(&r) != 0;
    if (!datafriend_end(&r) || !id)
      ok = datafriend_broken(s);
    else if (containers_map_get(&c->namespaces, id)) {
      /* A namespace watch may have opened this handle before the caller.
       * OPEN has already rechecked permission. Transfer close responsibility. */
      DatafriendDatabase *existing = (DatafriendDatabase *)containers_map_get(&c->namespaces, id)->value;
      if (existing->namespace_owned) {
        existing->namespace_owned = false;
        datafriend_writer_free(&reply);
        datafriend_close(s);
        return existing;
      }
      ok = datafriend_fail(s, "namespace already open on this connection");
    } else if (!datafriend_memory(s, containers_map_put(&c->namespaces, id, (uintptr_t)s)))
      ok = false;
    else
      s->namespace_id = id;
  }
  datafriend_writer_free(&reply);
  if (!ok) {
    datafriend_error(error, datafriend_database_error(s));
    datafriend_close(s);
    return NULL;
  }
  return s;
}
DatafriendDatabase *datafriend_database_connect(int fd, const char *name, DatafriendBuffer *error) {
  *error = (DatafriendBuffer){0};
  DatafriendInternalClient *c = DATAFRIEND_CALLOC(1, sizeof(*c));
  int reader = -1;
  struct stat st;
  if (c && datafriend_configure(fd, false))
    reader = datafriend_handshake(fd, -1);
  if (reader != INLINE_VALUES &&
      (reader < 0 || fstat(reader, &st) || st.st_size <= 0 || (uint64_t)st.st_size > UINT32_MAX ||
       (c->base = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, reader, 0)) ==
           MAP_FAILED)) {
    datafriend_error(error, "cannot map Datafriend shared memory");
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
  DatafriendDatabase *s = datafriend_open_client(c, name, error);
  datafriend_client_drop(c);
  return s;
}
DatafriendDatabase *datafriend_database_sibling(DatafriendDatabase *s, const char *name, DatafriendBuffer *error) {
  return datafriend_open_client(s ? s->client : NULL, name, error);
}
DatafriendStatus datafriend_databases_list(DatafriendDatabase *s, DatafriendBuffer *out) {
  *out = (DatafriendBuffer){0};
  if (!s || (!s->client && !s->storage))
    return DF_ERROR;
  DatafriendWriter w = {0};
  if (s->client) {
    DatafriendReader r;
    if (!datafriend_ipc_call(s, NAMES, datafriend_span(NULL, 0), &w, &r))
      goto fail;
    if (r.data.size && r.data.data[r.data.size - 1]) {
      datafriend_broken(s);
      goto fail;
    }
    memmove(w.data, r.data.data, r.data.size);
    w.size = r.data.size;
  } else if (!datafriend_names(s, &w, NULL))
    goto fail;
  out->data = w.data;
  out->size = w.size;
  return DF_OK;
fail:
  datafriend_writer_free(&w);
  return DF_ERROR;
}
void datafriend_client_close(DatafriendDatabase *s) {
  DatafriendInternalClient *c = s->client;
  containers_map_erase(&c->namespaces, s->namespace_id);
  datafriend_client_drop(c);
}
static bool datafriend_simple(DatafriendDatabase *s, unsigned op, DatafriendBytes payload) {
  DatafriendWriter reply = {0};
  DatafriendReader r;
  bool ok = datafriend_ipc_call(s, op, payload, &reply, &r) && (datafriend_end(&r) || datafriend_broken(s));
  datafriend_writer_free(&reply);
  return ok;
}
bool datafriend_client_counter(DatafriendDatabase *s) {
  return (s->remote_writable || datafriend_fail(s, "read-only namespace")) &&
         datafriend_simple(s, NEXT, datafriend_span(NULL, 0));
}
bool datafriend_client_flush(DatafriendDatabase *s) { return datafriend_simple(s, FLUSH, datafriend_span(NULL, 0)); }
static DatafriendBox *datafriend_ipc_borrow(DatafriendDatabase *s, DatafriendReader *r) {
  uint64_t ticket = datafriend_read64(r);
  if (!ticket)
    return NULL;
  if (!s->client->base) {
    DatafriendBytes data = datafriend_read_blob(r);
    DatafriendBox *copy = !r->failed && data.size <= DF_LOCAL_VALUE_MAX ? datafriend_box_new(data) : NULL;
    if (!copy)
      r->failed = true;
    return copy;
  }
  uint32_t offset = datafriend_read32(r);
  uint32_t size = datafriend_read32(r);
  uint64_t hash = datafriend_read64(r);
  DatafriendInternalClient *c = s->client;
  if (r->failed || size > DF_LOCAL_VALUE_MAX || offset >= c->size || size >= c->size - offset) {
    r->failed = true;
    return NULL;
  }
  DatafriendSharedBox *b = DATAFRIEND_CALLOC(1, sizeof(*b));
  if (!b) {
    r->failed = true;
    return NULL;
  }
  b->box = (DatafriendBox){1, size, hash, c->base + offset};
  b->reader = c;
  b->ticket = ticket;
  ++c->refs;
  return &b->box;
}
DatafriendStatus datafriend_client_get(DatafriendDatabase *s, uint64_t key, DatafriendValue *out) {
  uint8_t k[8];
  datafriend_store64(k, key);
  DatafriendWriter reply = {0};
  DatafriendReader r;
  DatafriendStatus status = DF_ERROR;
  if (datafriend_ipc_call(s, GET, datafriend_span(k, 8), &reply, &r)) {
    DatafriendBox *b = datafriend_ipc_borrow(s, &r);
    ContainersPair *p = containers_map_get(&s->transient, key);
    DatafriendBox *old = p ? (DatafriendBox *)p->value : NULL;
    if (!datafriend_end(&r) || (b && !containers_map_put(&s->transient, key, (uintptr_t)b))) {
      datafriend_release(b);
      datafriend_broken(s);
    } else {
      if (b) {
        *out = datafriend_box_ref(b);
        status = DF_OK;
      } else {
        containers_map_erase(&s->transient, key);
        status = DF_ABSENT;
      }
      datafriend_release(old);
    }
  }
  datafriend_writer_free(&reply);
  return status;
}

/* Remote results use normal DatafriendView objects. Only the host runs the join.
 * Ordered indexes and range watches operate on the client's projection. */
static bool datafriend_receive_view(DatafriendQuery *q, DatafriendReader *r, DatafriendWriter *ids) {
  DatafriendDatabase *s = q->ns;
  DatafriendView *v = q->result;
  datafriend_changes_clear(v);
  v->reset = datafriend_read8(r) != 0;
  v->membership = datafriend_read8(r) != 0;
  uint32_t n = datafriend_count(r, 16);
  if (v->reset) {
    datafriend_boxes_clear(&v->facts);
    v->membership = true;
  }
  for (uint32_t i = 0; i < n; ++i) {
    uint64_t key = datafriend_read64(r);
    DatafriendBox *next = datafriend_ipc_borrow(s, r);
    DatafriendBox *old = datafriend_view_box(v, key);
    /* Reuse an identical published box across overlapping subscriptions.
     * Its ticket survives until the last owner drops the reference. */
    if (s->view && v->source && next) {
      DatafriendBox *shared = datafriend_view_box(s->view, key);
      if (datafriend_box_equal(shared, next)) {
        datafriend_release(next);
        next = datafriend_retain(shared);
      }
    }
    if (r->failed)
      return false;
    if (datafriend_box_equal(next, old)) {
      datafriend_release(next);
      continue;
    }
    if ((!v->reset && q->indexes && !datafriend_ranges_record(q, key, old)) ||
        !containers_map_put(&v->entities, key >> 32, 0) || !containers_map_put(&v->attributes, (uint32_t)key, 0) ||
        (next && !containers_map_put(&v->facts, key, (uintptr_t)next))) {
      datafriend_release(next);
      return false;
    }
    if (!next)
      containers_map_erase(&v->facts, key);
    if (!v->reset)
      datafriend_union_changed(s, v, key);
    datafriend_release(old);
    /* Wildcard range projection enumerates the known column names. */
    if (q->all && !datafriend_column_ensure(s, (uint32_t)key))
      return false;
  }
  if (r->failed)
    return false;
  if (v->reset && s->view && v->watching)
    datafriend_union_rebuild(s);
  if (!ids || (!v->reset && !v->entities.size))
    return true;
  if (q->view_id)
    datafriend_u64(ids, q->view_id);
  for (size_t i = 0; i < q->extra_views.size; ++i)
    datafriend_u64(ids, q->extra_views.items[i].key);
  if (q->indexes && !datafriend_ranges_update(q, v->reset ? NULL : ids))
    return false;
  return !ids->failed;
}
bool datafriend_client_subscribe(DatafriendQuery *q) {
  DatafriendDatabase *s = q->ns;
  DatafriendWriter reply = {0};
  DatafriendReader r;
  bool ok = datafriend_ipc_call(s, WATCH, datafriend_written(&q->key), &reply, &r);
  if (ok) {
    uint64_t id = datafriend_read64(&r);
    if (!id || !datafriend_receive_view(q, &r, NULL) || !datafriend_end(&r) ||
        !containers_map_put(&s->client->queries, id, (uintptr_t)q))
      ok = datafriend_broken(s);
    else
      q->remote_id = id;
  }
  datafriend_writer_free(&reply);
  return ok;
}
void datafriend_client_unsubscribe(DatafriendQuery *q) {
  DatafriendDatabase *s = q->ns;
  containers_map_erase(&s->client->queries, q->remote_id);
  uint8_t id[8];
  datafriend_store64(id, q->remote_id);
  if (!s->client->failed && !datafriend_simple(s, DROP, datafriend_span(id, 8)))
    datafriend_broken(s);
}
static int datafriend_by_id(const void *a, const void *b) { return memcmp(a, b, 8); }
static DatafriendStatus datafriend_update(DatafriendDatabase *s, unsigned op, DatafriendBytes payload, const uint64_t *handled,
                        size_t count) {
  DatafriendWriter reply = {0}, ids = {0};
  DatafriendReader r;
  DatafriendStatus status = DF_ERROR;
  if (!datafriend_ipc_call(s, op, payload, &reply, &r))
    goto done;
  datafriend_boxes_clear(&s->transient);
  datafriend_u32(&ids, 0);
  bool reset = false;
  for (;;) {
    uint64_t id = datafriend_read64(&r);
    if (!id)
      break;
    ContainersPair *p = containers_map_get(&s->client->queries, id);
    DatafriendQuery *q = p ? (DatafriendQuery *)p->value : NULL;
    if (!q || q->ns != s || !datafriend_receive_view(q, &r, &ids)) {
      datafriend_broken(s);
      goto done;
    }
    reset |= q->result->reset;
  }
  if (!datafriend_end(&r) || ids.failed) {
    datafriend_broken(s);
    goto done;
  }
  size_t kept = 0;
  for (size_t i = 4; i < ids.size; i += 8) {
    uint64_t id = datafriend_integer(datafriend_span(ids.data + i, 8));
    size_t j = 0;
    while (j < count && handled[j] != id)
      ++j;
    if (j == count)
      memmove(ids.data + 4 + 8 * kept++, ids.data + i, 8);
  }
  datafriend_store32(ids.data, (uint32_t)kept);
  if (kept > 1)
    qsort(ids.data + 4, kept, 8, datafriend_by_id);
  if (reset)
    datafriend_notify_reset(s);
  else
    datafriend_notify(s, datafriend_span(ids.data, 4 + 8 * kept));
  status = DF_OK;
done:
  datafriend_writer_free(&ids);
  datafriend_writer_free(&reply);
  return status;
}
DatafriendStatus datafriend_database_poll(DatafriendDatabase *s) {
  if (!s || !s->client || !datafriend_healthy(s))
    return DF_ERROR;
  return datafriend_update(s, POLL, datafriend_span(NULL, 0), NULL, 0);
}
DatafriendStatus datafriend_client_edit(DatafriendDatabase *s, DatafriendEdit *e, const uint64_t *handled, size_t count) {
  DatafriendWriter w = {0};
  DatafriendStatus status = DF_ERROR;
  if (!s->remote_writable || (e->ns && e->ns != s) || e->count > UINT32_MAX) {
    datafriend_fail(s, "read-only namespace or mismatched edit");
    datafriend_edit_clear(e);
    return DF_ERROR;
  }
  datafriend_u64(&w, e->first_entity);
  datafriend_u64(&w, e->next_entity);
  datafriend_u32(&w, (uint32_t)e->count);
  for (size_t i = 0; i < e->count; ++i) {
    DatafriendEditItem item = ((DatafriendEditItem *)e->items)[i];
    datafriend_u8(&w, item.produced ? EDIT_PRODUCED_SET : item.op);
    datafriend_u32(&w, item.entity);
    datafriend_u32(&w, item.attribute);
    if (item.op == EDIT_SET || item.op == EDIT_RETRACT || item.op == EDIT_OUTPUTS)
      datafriend_blob(&w, datafriend_span(e->data ? e->data + item.offset : NULL, item.size));
  }
  datafriend_edit_clear(e);
  if (datafriend_memory(s, !w.failed))
    status = datafriend_update(s, EDIT, datafriend_written(&w), handled, count);
  datafriend_writer_free(&w);
  return status;
}
/* One ordinary watch per namespace. Reconcile in catalog order so an idle
 * poll needs no new subscriptions. Keep the results separate: two namespaces
 * can have exactly the same (entity, attribute) keys. */
typedef struct {
  DatafriendDatabase *ns;
  DatafriendWatch *watch;
} DatafriendNamespaceEntry;
struct DatafriendDatabaseWatch {
  DatafriendDatabase *anchor;
  DatafriendQuerySpec query;
  DatafriendWriter key;
  DatafriendDatabaseOptions options;
  DatafriendNamespaceEntry *entries;
  size_t count, capacity;
  bool dirty, polling;
  DatafriendMatch clauses[];
};

static void datafriend_namespace_changed(void *context, DatafriendView *result) {
  (void)result;
  ((DatafriendDatabaseWatch *)context)->dirty = true;
}
static DatafriendDatabase *datafriend_resolve_namespace(DatafriendDatabase *anchor, const char *name) {
  DatafriendBuffer error = {0};
  DatafriendDatabase *s;
  if (anchor->client) {
    ContainersMap *namespaces = &anchor->client->namespaces;
    for (size_t i = 0; i < namespaces->size; ++i) {
      s = (DatafriendDatabase *)namespaces->items[i].value;
      if (!strcmp(s->scope->name, name))
        return s;
    }
    s = datafriend_database_sibling(anchor, name, &error);
    if (s)
      s->namespace_owned = true;
  } else
    s = datafriend_database_find(anchor->storage, name, &error);
  datafriend_free(error.data);
  return s;
}
static void datafriend_release_entry(DatafriendNamespaceEntry entry) {
  DatafriendDatabase *s = entry.ns;
  datafriend_watch_remove(s, &entry.watch);
  if (!--s->namespace_users && s->namespace_owned)
    datafriend_close(s);
}
static void datafriend_clear_entries(DatafriendDatabaseWatch *w) {
  while (w->count)
    datafriend_release_entry(w->entries[--w->count]);
  w->dirty = true;
}
void datafriend_databases_remove(DatafriendDatabaseWatch **ptr) {
  DatafriendDatabaseWatch *w = ptr ? *ptr : NULL;
  if (!w || w->polling)
    return;
  *ptr = NULL;
  datafriend_clear_entries(w);
  --w->anchor->namespace_users;
  datafriend_writer_free(&w->key);
  free(w->entries);
  free(w);
}
DatafriendView *datafriend_databases_next(DatafriendDatabaseWatch *w, size_t *cursor) {
  while (w && cursor && *cursor < w->count) {
    DatafriendView *v = w->entries[(*cursor)++].watch->result;
    if (datafriend_view_size(v))
      return v;
  }
  return NULL;
}
static bool datafriend_insert_entry(DatafriendDatabaseWatch *w, size_t i, const char *name) {
  if (w->count == w->capacity) {
    size_t capacity = w->capacity ? w->capacity * 2 : 8;
    DatafriendNamespaceEntry *entries = DATAFRIEND_REALLOC(w->entries, capacity * sizeof(*entries));
    if (!entries)
      return false;
    w->entries = entries;
    w->capacity = capacity;
  }
  DatafriendDatabase *s = datafriend_resolve_namespace(w->anchor, name);
  if (!s)
    return false;
  ++s->namespace_users;
  DatafriendWatch *watch = datafriend_watch_query(s, w->query, (DatafriendClosure){datafriend_namespace_changed, w});
  if (!watch) {
    datafriend_release_entry((DatafriendNamespaceEntry){s, NULL});
    return false;
  }
  memmove(w->entries + i + 1, w->entries + i, (w->count - i) * sizeof(*w->entries));
  w->entries[i] = (DatafriendNamespaceEntry){s, watch};
  ++w->count;
  return true;
}
static void datafriend_remove_entry(DatafriendDatabaseWatch *w, size_t i) {
  datafriend_release_entry(w->entries[i]);
  --w->count;
  memmove(w->entries + i, w->entries + i + 1, (w->count - i) * sizeof(*w->entries));
  w->dirty = true;
}
DatafriendStatus datafriend_databases_poll(DatafriendDatabaseWatch *w) {
  if (!w || w->polling)
    return DF_ERROR;
  w->polling = true;
  DatafriendBuffer names = {0};
  if (datafriend_databases_list(w->anchor, &names) != DF_OK)
    goto fail;
  size_t i = 0;
  for (size_t off = 0; off < names.size;) {
    const char *name = (const char *)names.data + off;
    off += strlen(name) + 1;
    if (w->options.include && !w->options.include(w->options.context, name))
      continue;
    while (i < w->count && strcmp(w->entries[i].ns->scope->name, name) < 0)
      datafriend_remove_entry(w, i);
    if (i == w->count || strcmp(w->entries[i].ns->scope->name, name)) {
      if (!datafriend_insert_entry(w, i, name))
        goto fail;
    }
    ++i;
  }
  while (w->count > i)
    datafriend_remove_entry(w, w->count - 1);
  /* A cached subscription may have changes pending even on the first poll.
   * Check permissions again at delivery, including after a concurrent revoke. */
  if (w->anchor->client)
    for (i = 0; i < w->count; ++i)
      if (datafriend_database_poll(w->entries[i].ns) != DF_OK)
        goto fail;
  datafriend_free(names.data);
  if (w->dirty) {
    w->dirty = false;
    if (w->options.changed)
      w->options.changed(w->options.context, w);
  }
  w->polling = false;
  return DF_OK;
fail:
  datafriend_free(names.data);
  datafriend_clear_entries(w);
  w->polling = false;
  return DF_ERROR;
}
DatafriendDatabaseWatch *datafriend_watch_databases(DatafriendDatabase *anchor, DatafriendQuerySpec spec,
                                         DatafriendDatabaseOptions options) {
  if (!anchor || (!anchor->storage && !anchor->client))
    return NULL;
  /* Save the normalized query once. Constants for future subscriptions
   * borrow bytes from this key, independent of the caller's buffers. */
  DatafriendWriter key = {0};
  if (!datafriend_query_template(anchor, spec, &key))
    return NULL;
  DatafriendDatabaseWatch *w = DATAFRIEND_CALLOC(1, sizeof(*w) + spec.count * sizeof(DatafriendMatch));
  DatafriendReader r = {datafriend_written(&key), false};
  if (!w || !datafriend_read_spec(&r, w->clauses, &w->query)) {
    datafriend_writer_free(&key);
    free(w);
    return NULL;
  }
  ++anchor->namespace_users;
  w->anchor = anchor;
  w->key = key;
  w->options = options;
  w->dirty = true;
  if (datafriend_databases_poll(w) != DF_OK)
    datafriend_databases_remove(&w);
  return w;
}
#endif /* DATAFRIEND_IPC */
