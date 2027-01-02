// Fugue, Algorithm 1 of Weidner & Kleppmann, The Art of the Fugue.
// A run represents a chain of implicit right children. A piece is an
// interval of that chain between cuts, including deleted intervals.
#include "fugue.h"
#include <stdlib.h>
#include <string.h>

typedef struct FugueId {
  uint64_t actor, seq;
} FugueId;
typedef struct FugueNode FugueNode;
typedef struct FugueRun FugueRun;
typedef struct FuguePacket FuguePacket;
struct FugueNode {
  FugueNode *child[2], *up;
  size_t span, own;
  int height;
};
struct FugueRun {
  FugueId id;
  uint32_t part, len;
  const uint8_t *bytes;
  FugueNode *parts;
  FugueRun *right, *sibling;
};
typedef struct FuguePiece {
  FugueNode order, part;
  FugueRun *run, *left;
  uint32_t start, end;
} FuguePiece;

struct FuguePacket {
  FugueId id, missing;
  FuguePacket *next, *wait;
  FugueUpdate wire;
  size_t reserve, count, resume, part;
  bool ready;
  FugueRun runs[];
};
typedef struct FugueSlot {
  FuguePacket *index, *waiting, *log;
} FugueSlot;

typedef struct FugueBlock {
  struct FugueBlock *next;
  FuguePiece pieces[];
} FugueBlock;
struct Fugue {
  uint64_t actor, seq;
  FugueRun root, seed;
  FugueNode *order;
  FugueBlock *blocks;
  FuguePiece *spare;
  size_t available, reserved;
  FugueSlot *slots;
  size_t capacity, count, pending, rejected;
  size_t memory;
  FugueLimits limits;
  FugueError error;
};

static bool fugue_fail(Fugue *d, FugueError error) {
  d->error = error;
  return false;
}
static void *fugue_alloc(Fugue *d, size_t size) {
  if (size > d->limits.memory - d->memory) {
    d->error = FUGUE_LIMIT;
    return NULL;
  }
  void *p = malloc(size);
  if (p)
    d->memory += size;
  else
    d->error = FUGUE_NOMEM;
  return p;
}
static void fugue_free(Fugue *d, void *p, size_t size) {
  d->memory -= size;
  free(p);
}

// Both indexes use the same AVL insertion. The document tree sums visible
// bytes. Each run also has a tree ordered by original byte position.
static int fugue_height(FugueNode *n) { return n ? n->height : 0; }
static size_t fugue_span(FugueNode *n) { return n ? n->span : 0; }
static void fugue_refresh(FugueNode *n) {
  int a = fugue_height(n->child[0]), b = fugue_height(n->child[1]);
  n->height = 1 + (a > b ? a : b);
  n->span = n->own + fugue_span(n->child[0]) + fugue_span(n->child[1]);
}
static FugueNode *fugue_rotate(FugueNode **root, FugueNode *n, int side) {
  FugueNode *p = n->child[side], *middle = p->child[!side];
  if (n->up)
    n->up->child[n->up->child[1] == n] = p;
  else
    *root = p;
  p->up = n->up;
  n->up = p;
  p->child[!side] = n;
  n->child[side] = middle;
  if (middle) middle->up = n;
  fugue_refresh(n);
  fugue_refresh(p);
  return p;
}
static FugueNode *fugue_edge(FugueNode *n, int side) {
  while (n && n->child[side]) n = n->child[side];
  return n;
}
static FugueNode *fugue_next(FugueNode *n) {
  if (n->child[1]) return fugue_edge(n->child[1], 0);
  while (n->up && n == n->up->child[1]) n = n->up;
  return n->up;
}
// Insert immediately after prev (NULL for the first element).
static void fugue_link(FugueNode **root, FugueNode *prev, FugueNode *item) {
  FugueNode *n = prev;
  if (!n || n->child[1]) n = fugue_edge(n ? n->child[1] : *root, 0);
  if (n)
    n->child[n == prev] = item;
  else
    *root = item;
  item->up = n;
  fugue_refresh(item);
  for (; n; n = n->up) {
    fugue_refresh(n);
    int balance = fugue_height(n->child[1]) - fugue_height(n->child[0]);
    if (balance >= -1 && balance <= 1) continue;
    int side = balance > 0;
    FugueNode *p = n->child[side];
    if (fugue_height(p->child[!side]) > fugue_height(p->child[side])) fugue_rotate(root, p, !side);
    n = fugue_rotate(root, n, side);
  }
}
static FuguePiece *fugue_part(FugueNode *n) {
  return (FuguePiece *)((char *)n - offsetof(FuguePiece, part));
}
static FuguePiece *fugue_find(FugueRun *run, uint32_t at) {
  FugueNode *n = run->parts;
  for (;;) {
    FuguePiece *p = fugue_part(n);
    if (at >= p->start && at < p->end) return p;
    n = n->child[at >= p->end];
  }
}
static FuguePiece *fugue_visible(Fugue *d, size_t *fugue_offset) {
  FugueNode *n = d->order;
  for (;;) {
    size_t left = fugue_span(n->child[0]);
    if (*fugue_offset < left)
      n = n->child[0];
    else if (*fugue_offset < left + n->own) {
      *fugue_offset -= left;
      return (FuguePiece *)n;
    } else {
      *fugue_offset -= left + n->own;
      n = n->child[1];
    }
  }
}

// Reserve an upper bound for every pending packet. From the first mutation
// through waking dependents, integration never needs to allocate.
static bool fugue_reserve(Fugue *d, size_t count) {
  if (count > d->limits.memory / sizeof(FuguePiece) - d->reserved) return fugue_fail(d, FUGUE_LIMIT);
  if (d->available >= d->reserved + count) return true;
  size_t n = d->reserved + count - d->available;
  if (n < 64) n = 64;
  if (n > (SIZE_MAX - sizeof(FugueBlock)) / sizeof(FuguePiece)) return fugue_fail(d, FUGUE_LIMIT);
  FugueBlock *b = fugue_alloc(d, sizeof(*b) + n * sizeof(FuguePiece));
  if (!b) return false;
  b->next = d->blocks;
  d->blocks = b;
  for (size_t i = 0; i < n; ++i) {
    b->pieces[i].order.up = (FugueNode *)d->spare;
    d->spare = &b->pieces[i];
  }
  d->available += n;
  return true;
}
static FuguePiece *fugue_piece(Fugue *d, FugueRun *r, uint32_t start, uint32_t end) {
  FuguePiece *p = d->spare;
  d->spare = (FuguePiece *)p->order.up;
  d->available--;
  *p = (FuguePiece){.run = r, .start = start, .end = end};
  return p;
}
static FuguePiece *fugue_split(Fugue *d, FuguePiece *p, uint32_t at) {
  if (p->start == at) return p;
  FuguePiece *q = fugue_piece(d, p->run, at, p->end);
  p->end = at;
  if (p->order.own) {
    p->order.own = at - p->start;
    q->order.own = q->end - at;
  }
  fugue_link(&p->run->parts, &p->part, &q->part);
  fugue_link(&d->order, &p->order, &q->order);
  return q;
}
static bool fugue_before(FugueRun *a, FugueRun *b) {
  if (a->id.actor != b->id.actor) return a->id.actor < b->id.actor;
  if (a->id.seq != b->id.seq) return a->id.seq < b->id.seq;
  return a->part < b->part;
}
static FugueNode *fugue_previous(FugueNode *n) {
  if (n->child[0]) return fugue_edge(n->child[0], 1);
  while (n->up && n == n->up->child[0]) n = n->up;
  return n->up;
}
// Children of the same anchor are ordered by ID. Descend the first
// sibling's left edge to place a new first child before its entire subtree.
static void fugue_insert(Fugue *d, FugueRun *r, FugueRun *parent, uint32_t anchor) {
  FugueRun **children;
  FugueNode *prev = NULL;
  if (anchor == parent->len) {
    children = &parent->right;
    if (parent->len) prev = &fugue_part(fugue_edge(parent->parts, 1))->order;
  } else {
    FuguePiece *at = fugue_split(d, fugue_find(parent, anchor), anchor);
    children = &at->left;
    prev = fugue_previous(&at->order);
  }
  FugueRun **slot = children;
  while (*slot && fugue_before(*slot, r)) slot = &(*slot)->sibling;
  if (*slot) {
    FugueRun *s = *slot;
    FuguePiece *p = fugue_part(fugue_edge(s->parts, 0));
    while (p->left) p = fugue_part(fugue_edge(p->left->parts, 0));
    prev = fugue_previous(&p->order);
  } else if (anchor == parent->len && *children) {
    FugueRun *s = *children;
    for (;;) {
      while (s->sibling) s = s->sibling;
      if (!s->right) break;
      s = s->right;
    }
    prev = &fugue_part(fugue_edge(s->parts, 1))->order;
  }
  r->sibling = *slot;
  *slot = r;
  FuguePiece *p = fugue_piece(d, r, 0, r->len);
  p->order.own = r->len;
  fugue_link(&r->parts, NULL, &p->part);
  fugue_link(&d->order, prev, &p->order);
}
static void fugue_hide(Fugue *d, FugueRun *r, uint32_t start, uint32_t end) {
  FuguePiece *p = fugue_split(d, fugue_find(r, start), start);
  for (;;) {
    if (p->end > end) fugue_split(d, p, end);
    if (p->order.own) {
      p->order.own = 0;
      for (FugueNode *n = &p->order; n; n = n->up) fugue_refresh(n);
    }
    if (p->end == end) break;
    p = fugue_part(fugue_next(&p->part));
  }
}
static bool fugue_boundary(const uint8_t *s, size_t n, size_t i) {
  return i == n || (i < n && (s[i] & 192) != 128);
}
static bool fugue_utf8(const uint8_t *s, size_t n) {
  for (size_t i = 0; i < n;) {
    unsigned a = s[i++];
    if (!a) return false;
    if (a < 128) continue;
    if (a < 194 || a > 244 || i == n) return false;
    if ((a == 224 && s[i] < 160) || (a == 237 && s[i] >= 160) || (a == 240 && s[i] < 144) ||
        (a == 244 && s[i] >= 144))
      return false;
    for (unsigned k = (a < 224 ? 1 : a < 240 ? 2 : 3); k; k--)
      if (i == n || (s[i++] & 192) != 128) return false;
  }
  return true;
}
typedef struct FugueCursor {
  const uint8_t *p;
  size_t n;
  bool bad;
} FugueCursor;
static uint64_t fugue_get(FugueCursor *c) {
  uint64_t v = 0;
  for (unsigned i = 0; i < 64 && c->n; i += 7) {
    unsigned b = *c->p++;
    c->n--;
    if (i == 63 && b > 1) break;
    v |= (uint64_t)(b & 127) << i;
    if (b < 128) {
      if (i && !b) c->bad = true;
      return v;
    }
  }
  c->bad = true;
  c->n = 0;
  return 0;
}
static FugueId fugue_get_id(FugueCursor *c) {
  FugueId id;
  id.actor = fugue_get(c);
  id.seq = fugue_get(c);
  return id;
}
static uint32_t fugue_offset(FugueCursor *c) {
  uint64_t x = fugue_get(c);
  if (x > UINT32_MAX) c->bad = true;
  return (uint32_t)x;
}

static bool fugue_equal(FugueId a, FugueId b) { return a.actor == b.actor && a.seq == b.seq; }
static FugueSlot *fugue_slot(Fugue *d, FugueId id) {
  uint64_t x = id.actor * UINT64_C(0x9e3779b97f4a7c15) + id.seq;
  x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
  x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
  return &d->slots[(x ^ (x >> 31)) & (d->capacity - 1)];
}
static FuguePacket *fugue_lookup(Fugue *d, FugueId id) {
  if (!d->capacity) return NULL;
  for (FuguePacket *p = fugue_slot(d, id)->index; p; p = p->next)
    if (fugue_equal(p->id, id)) return p;
  return NULL;
}
static void fugue_wait(Fugue *d, FuguePacket *p) {
  FugueSlot *s = fugue_slot(d, p->missing);
  p->wait = s->waiting;
  s->waiting = p;
}
static void fugue_index(Fugue *d, FuguePacket *p) {
  FugueSlot *s = fugue_slot(d, p->id);
  p->next = s->index;
  s->index = p;
}
static bool fugue_grow(Fugue *d) {
  if (d->count + d->pending < d->capacity) return true;
  size_t cap = d->capacity ? 2 * d->capacity : 16;
  if (cap > SIZE_MAX / sizeof(FugueSlot)) return fugue_fail(d, FUGUE_LIMIT);
  FugueSlot *old = d->slots, *slots = fugue_alloc(d, cap * sizeof(*slots));
  if (!slots) return false;
  memset(slots, 0, cap * sizeof(*slots));
  size_t n = d->capacity;
  d->capacity = cap;
  d->slots = slots;
  for (size_t i = 0; i < n; ++i) {
    slots[i].log = old[i].log;
    for (FuguePacket *p = old[i].index, *next; p; p = next) {
      next = p->next;
      fugue_index(d, p);
      if (!p->ready) fugue_wait(d, p);
    }
  }
  fugue_free(d, old, n * sizeof(*slots));
  return true;
}

// Version 1: packet ID, number of inserted runs, deleted byte
// count, insertion records,
// then deletion records until EOF. Fields are canonical unsigned LEB128.
// A record names a run by packet ID and zero-based insertion number.
enum { FUGUE_VERSION = 1 };
typedef struct FugueRecord {
  FugueId id;
  uint32_t part, at, len;
  const uint8_t *text;
} FugueRecord;
static FugueRecord fugue_record(FugueCursor *c, bool insert) {
  FugueRecord r = {0};
  r.id = fugue_get_id(c);
  r.part = fugue_offset(c);
  r.at = fugue_offset(c);
  r.len = fugue_offset(c);
  if (insert) {
    if (r.len > c->n)
      c->bad = true;
    else {
      r.text = c->p;
      c->p += r.len;
      c->n -= r.len;
    }
  }
  return r;
}
static bool fugue_scan(FugueCursor c, FugueId id, size_t count, uint64_t removed, size_t *reserve) {
  size_t i = 0;
  if (!c.n || count > c.n / 6) return false;
  while (c.n) {
    bool insert = i < count;
    FugueRecord r = fugue_record(&c, insert);
    if (c.bad || !r.len || (r.id.actor && !r.id.seq) ||
        (!r.id.actor && (r.id.seq > 1 || r.part || (!r.id.seq && (!insert || r.at)))) ||
        (r.id.actor == id.actor && r.id.seq >= id.seq))
      return false;
    if (insert && !fugue_utf8(r.text, r.len)) return false;
    if (!insert) {
      if (r.len > UINT32_MAX - r.at || r.len > removed) return false;
      removed -= r.len;
    }
    ++i;
  }
  if (i < count || removed) return false;
  *reserve = 2 * i; // one piece and a cut per insert, two cuts per deletion
  return true;
}
static FugueRun *fugue_target(Fugue *d, FugueRecord r, bool *missing) {
  if (!r.id.actor) return r.id.seq ? &d->seed : &d->root;
  FuguePacket *p = fugue_lookup(d, r.id);
  if (!p || !p->ready) {
    *missing = true;
    return NULL;
  }
  return r.part < p->count ? &p->runs[r.part] : NULL;
}
// Validated references never move or change. Resume at the first missing
// reference when its dependency arrives, including for large deletions.
static bool fugue_resolve(Fugue *d, FuguePacket *p) {
  FugueCursor c = {p->wire.data + p->resume, p->wire.size - p->resume, false};
  p->missing = (FugueId){0};
  while (c.n) {
    bool insert = p->part < p->count;
    FugueRecord r = fugue_record(&c, insert);
    bool missing = false;
    FugueRun *run = fugue_target(d, r, &missing);
    if (missing) {
      p->missing = r.id;
      return true;
    }
    if (!run || (!run->len && run != &d->root) || !fugue_boundary(run->bytes, run->len, r.at))
      return false;
    if (!insert && (r.len > run->len - r.at || !fugue_boundary(run->bytes, run->len, r.at + r.len)))
      return false;
    p->resume = p->wire.size - c.n;
    p->part++;
  }
  return true;
}
static void fugue_apply(Fugue *d, FuguePacket *p) {
  FugueCursor c = {p->wire.data, p->wire.size, false};
  fugue_get(&c);
  fugue_get_id(&c);
  fugue_get(&c);
  fugue_get(&c);
  for (size_t i = 0; c.n; ++i) {
    FugueRecord r = fugue_record(&c, i < p->count);
    bool missing = false;
    FugueRun *run = fugue_target(d, r, &missing);
    if (r.text) {
      FugueRun *child = &p->runs[i];
      *child = (FugueRun){.id = p->id, .part = (uint32_t)i, .bytes = r.text, .len = r.len};
      fugue_insert(d, child, run, r.at);
    } else
      fugue_hide(d, run, r.at, r.at + r.len);
  }
  p->ready = true;
  d->slots[d->count++].log = p;
  if (p->id.actor == d->actor && p->id.seq > d->seq) d->seq = p->id.seq;
}
static size_t fugue_packet_size(size_t count, size_t bytes) {
  return sizeof(FuguePacket) + count * sizeof(FugueRun) + bytes;
}
// Wake only packets waiting for this ID. Use an iterative work list even
// when the last packet unlocks an entire reversed history.
static void fugue_drain(Fugue *d, FuguePacket *work) {
  work->wait = NULL;
  while (work) {
    FuguePacket *p = work;
    work = p->wait;
    fugue_apply(d, p);
    FuguePacket **link = &fugue_slot(d, p->id)->waiting;
    while (*link) {
      FuguePacket *q = *link;
      if (!fugue_equal(q->missing, p->id)) {
        link = &q->wait;
        continue;
      }
      *link = q->wait;
      bool ok = fugue_resolve(d, q);
      if (ok && q->missing.actor) {
        fugue_wait(d, q);
        continue;
      }
      --d->pending;
      d->reserved -= q->reserve;
      if (ok) {
        q->wait = work;
        work = q;
      } else {
        FuguePacket **entry = &fugue_slot(d, q->id)->index;
        while (*entry != q) entry = &(*entry)->next;
        *entry = q->next;
        ++d->rejected;
        fugue_free(d, q, fugue_packet_size(q->count, q->wire.size));
      }
    }
  }
}
static FuguePacket *fugue_accept(Fugue *d, FugueUpdate u) {
  d->error = FUGUE_INVALID;
  if (!u.data || !u.size) return NULL;
  if (u.size > d->limits.packet) {
    d->error = FUGUE_LIMIT;
    return NULL;
  }
  FugueCursor c = {u.data, u.size, false};
  if (fugue_get(&c) != FUGUE_VERSION) return NULL;
  FugueId id = fugue_get_id(&c);
  size_t count = fugue_offset(&c), reserve;
  uint64_t removed = fugue_get(&c);
  if (c.bad || !id.actor || !id.seq) return NULL;
  FuguePacket *p = fugue_lookup(d, id);
  if (p) {
    if (p->wire.size != u.size || memcmp(p->wire.data, u.data, u.size)) {
      d->error = FUGUE_CONFLICT;
      return NULL;
    }
    d->error = FUGUE_OK;
    return p;
  }
  if (!fugue_scan(c, id, count, removed, &reserve)) return NULL;
  if (u.size > SIZE_MAX - sizeof(*p) || count > (SIZE_MAX - sizeof(*p) - u.size) / sizeof(FugueRun)) {
    d->error = FUGUE_LIMIT;
    return NULL;
  }
  size_t size = fugue_packet_size(count, u.size);
  p = fugue_alloc(d, size);
  if (!p) return NULL;
  uint8_t *data = (uint8_t *)(p->runs + count);
  *p = (FuguePacket){
      .id = id, .wire = {data, u.size}, .count = count, .reserve = reserve, .resume = u.size - c.n};
  memcpy(data, u.data, u.size);
  if (!fugue_resolve(d, p)) goto fail;
  if (p->missing.actor && d->pending >= d->limits.pending) {
    d->error = FUGUE_LIMIT;
    goto fail;
  }
  if (!fugue_grow(d) || !fugue_reserve(d, reserve)) goto fail;
  fugue_index(d, p);
  if (p->missing.actor) {
    d->pending++;
    d->reserved += reserve;
    fugue_wait(d, p);
  } else
    fugue_drain(d, p);
  d->error = FUGUE_OK;
  return p;
fail:
  fugue_free(d, p, size);
  return NULL;
}
bool fugue_receive(Fugue *d, FugueUpdate u) { return d && fugue_accept(d, u); }
FugueError fugue_error(const Fugue *d) { return d ? d->error : FUGUE_INVALID; }
size_t fugue_rejected(const Fugue *d) { return d ? d->rejected : 0; }
bool fugue_complete(const Fugue *d) { return d && !d->pending; }
size_t fugue_update_count(const Fugue *d) { return d ? d->count : 0; }
FugueUpdate fugue_update_at(const Fugue *d, size_t index) {
  return d && index < d->count ? d->slots[index].log->wire : (FugueUpdate){0};
}
size_t fugue_memory(const Fugue *d) { return d ? d->memory : 0; }

typedef struct FugueBuffer {
  Fugue *doc;
  uint8_t *data;
  size_t n, capacity;
  uint8_t local[128];
} FugueBuffer;
static bool fugue_write(FugueBuffer *b, const void *src, size_t len) {
  Fugue *d = b->doc;
  if (d->error) return false;
  if (len > d->limits.packet - b->n) return fugue_fail(d, FUGUE_LIMIT);
  if (b->n + len > b->capacity) {
    size_t cap = b->capacity;
    while (cap < b->n + len) cap = cap > d->limits.packet / 2 ? d->limits.packet : cap * 2;
    uint8_t *next = fugue_alloc(d, cap);
    if (!next) return false;
    memcpy(next, b->data, b->n);
    if (b->data != b->local) fugue_free(d, b->data, b->capacity);
    b->data = next;
    b->capacity = cap;
  }
  memcpy(b->data + b->n, src, len);
  b->n += len;
  return true;
}
static void fugue_put(FugueBuffer *b, uint64_t value) {
  uint8_t bytes[10];
  size_t n = 0;
  while (value >= 128) {
    bytes[n++] = (uint8_t)(value | 128);
    value >>= 7;
  }
  bytes[n++] = (uint8_t)value;
  fugue_write(b, bytes, n);
}
static void fugue_reference(FugueBuffer *b, FugueRun *run, uint32_t at, size_t len) {
  fugue_put(b, run->id.actor);
  fugue_put(b, run->id.seq);
  fugue_put(b, run->part);
  fugue_put(b, at);
  fugue_put(b, len);
}
// The visible predecessor may have a right child. In that case attach
// to the left of its physical successor, even when that successor is hidden.
static bool fugue_encode_insert(FugueBuffer *b, FugueEdit edit) {
  Fugue *d = b->doc;
  FugueRun *run = &d->root;
  uint32_t at = 0;
  FugueNode *next = NULL;
  if (edit.at) {
    size_t offset = edit.at - 1;
    FuguePiece *p = fugue_visible(d, &offset);
    run = p->run;
    at = p->start + (uint32_t)offset + 1;
    if (!fugue_boundary(run->bytes, run->len, at)) return fugue_fail(d, FUGUE_INVALID);
    if (at == p->end && (at < run->len || run->right)) next = fugue_next(&p->order);
  } else
    next = fugue_edge(d->order, 0);
  if (next) {
    FuguePiece *p = (FuguePiece *)next;
    run = p->run;
    at = p->start;
  }
  size_t len = strlen(edit.insert);
  fugue_reference(b, run, at, len);
  return fugue_write(b, edit.insert, len);
}
static bool fugue_encode_delete(FugueBuffer *b, FugueEdit edit) {
  size_t offset = edit.at;
  FuguePiece *p = fugue_visible(b->doc, &offset);
  size_t left = edit.remove;
  while (left) {
    uint32_t at = p->start + (uint32_t)offset;
    uint32_t len = p->end - at;
    if (len > left) len = (uint32_t)left;
    if (!fugue_boundary(p->run->bytes, p->run->len, at) ||
        !fugue_boundary(p->run->bytes, p->run->len, at + len))
      return fugue_fail(b->doc, FUGUE_INVALID);
    fugue_reference(b, p->run, at, len);
    if (b->doc->error) return false;
    left -= len;
    offset = 0;
    if (left) {
      do p = (FuguePiece *)fugue_next(&p->order);
      while (!p->order.own);
    }
  }
  return true;
}

FugueUpdate fugue_edit(Fugue *d, const FugueEdit *edits, size_t count) {
  FugueUpdate result = {0};
  if (!d) return result;
  d->error = FUGUE_INVALID;
  if (!edits || !count) return result;
  if (!fugue_complete(d)) {
    d->error = FUGUE_INCOMPLETE;
    return result;
  }
  if (d->seq == UINT64_MAX || count > d->limits.packet / 5) {
    d->error = FUGUE_LIMIT;
    return result;
  }
  size_t visible = fugue_span(d->order), inserts = 0, removed = 0;
  for (size_t i = 0; i < count; i++) {
    FugueEdit e = edits[i];
    if (!e.insert || (!e.remove && !*e.insert) || e.at > visible || e.remove > visible - e.at ||
        (i && (e.at <= edits[i - 1].at || e.at < edits[i - 1].at + edits[i - 1].remove)))
      return result;
    if (*e.insert) ++inserts;
    removed += e.remove;
  }
  d->error = FUGUE_OK;
  FugueBuffer b = {.doc = d};
  b.data = b.local;
  b.capacity = sizeof(b.local);
  fugue_put(&b, FUGUE_VERSION);
  fugue_put(&b, d->actor);
  fugue_put(&b, d->seq + 1);
  fugue_put(&b, inserts);
  fugue_put(&b, removed);
  for (size_t i = 0; i < count; i++)
    if (*edits[i].insert && !fugue_encode_insert(&b, edits[i])) goto done;
  for (size_t i = 0; i < count; i++)
    if (edits[i].remove && !fugue_encode_delete(&b, edits[i])) goto done;
  FuguePacket *p = fugue_accept(d, (FugueUpdate){b.data, b.n});
  if (p) result = p->wire;
done:
  if (b.data != b.local) fugue_free(d, b.data, b.capacity);
  return result;
}

FugueUpdate fugue_splice(Fugue *d, size_t at, size_t remove, const char *insert) {
  return fugue_edit(d, &(FugueEdit){at, remove, insert}, 1);
}
bool fugue_valid_text(const char *text) {
  return text && fugue_utf8((const uint8_t *)text,strlen(text));
}
Fugue *fugue_open_with_limits(uint64_t actor, const char *seed, FugueLimits limits) {
  if (!actor || !seed) return NULL;
  if (!limits.memory) limits.memory = 256u << 20;
  if (!limits.packet) limits.packet = 16u << 20;
  if (!limits.pending) limits.pending = 65536;
  if (limits.packet > UINT32_MAX) limits.packet = UINT32_MAX;
  size_t len = strlen(seed);
  if (len > UINT32_MAX || limits.memory < sizeof(Fugue) || len > limits.memory - sizeof(Fugue) ||
      !fugue_utf8((const uint8_t *)seed, len))
    return NULL;
  Fugue *d = malloc(sizeof(*d) + len);
  if (!d) return NULL;
  *d = (Fugue){.actor = actor, .limits = limits, .memory = sizeof(*d) + len};
  if (len) {
    if (!fugue_reserve(d, 1)) {
      fugue_close(d);
      return NULL;
    }
    uint8_t *data = (uint8_t *)(d + 1);
    memcpy(data, seed, len);
    d->seed = (FugueRun){.id = {0, 1}, .len = (uint32_t)len, .bytes = data};
    fugue_insert(d, &d->seed, &d->root, 0);
  }
  return d;
}
Fugue *fugue_open(uint64_t actor, const char *seed) {
  return fugue_open_with_limits(actor, seed, (FugueLimits){0});
}
char *fugue_text(const Fugue *d) {
  if (!fugue_complete(d)) return NULL;
  char *s = malloc(fugue_span(d->order) + 1);
  if (!s) return NULL;
  size_t offset = 0;
  for (FugueNode *n = fugue_edge(d->order, 0); n; n = fugue_next(n)) {
    if (!n->own) continue;
    FuguePiece *p = (FuguePiece *)n;
    memcpy(s + offset, p->run->bytes + p->start, n->own);
    offset += n->own;
  }
  s[offset] = 0;
  return s;
}
void fugue_close(Fugue *d) {
  if (!d) return;
  for (size_t i = 0; i < d->capacity; i++)
    for (FuguePacket *p = d->slots[i].index, *next; p; p = next) {
      next = p->next;
      free(p);
    }
  while (d->blocks) {
    FugueBlock *next = d->blocks->next;
    free(d->blocks);
    d->blocks = next;
  }
  free(d->slots);
  free(d);
}
