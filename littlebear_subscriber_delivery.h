#ifndef LITTLEBEAR_SUBSCRIBER_DELIVERY_H
#define LITTLEBEAR_SUBSCRIBER_DELIVERY_H
#include "littlebear_models.h"
#include "littlebear_namespaces.h"
#include "littlebear_codec.h"
#include "littlebear_exchange.h"
#include "littlebear_index_sync.h"
typedef struct LittlebearWatch LittlebearWatch;
struct LittlebearSharedUpdate {
  size_t refs, size;
  uint64_t before, after;
  uint8_t data[]; /* status, epoch, revision, fingerprint, records */
};
typedef struct LittlebearDelivery {
  struct LittlebearDelivery *next;
  LittlebearSharedUpdate *update;
} LittlebearDelivery;
enum { LB_DELIVERY_LIMIT = 16 * 1024 * 1024 };
struct LittlebearWatch {
  LittlebearNamespace ns;
  LittlebearWatch *collision_next;
  LittlebearSubscription *head;
};
struct LittlebearSubscription {
  LittlebearPeer *owner;
  uint32_t channel_id;
  struct LittlebearWatch *watch;
  LittlebearSubscription *prev, *next, *dirty_prev, *dirty_next;
  bool dirty;
  bool resync, presence_enabled;
  LittlebearSharedUpdate *presence;
  LittlebearDelivery *head, *tail;
};
typedef struct LittlebearSubscribers {
  size_t subscription_count, watch_count;
  ContainersMap watches;
  size_t update_bytes, delivery_count;
  void *context;
  bool (*reserve)(void *, size_t);
  void (*wake)(void *, LittlebearPeer *);
} LittlebearSubscribers;
static inline size_t littlebear_subscriber_memory(const LittlebearSubscribers *s) {
  return s->subscription_count * sizeof(LittlebearSubscription) + s->watch_count * sizeof(LittlebearWatch) +
      s->watches.capacity * sizeof(ContainersPair) + s->watches.buckets * sizeof(uint32_t) +
      s->update_bytes + s->delivery_count * sizeof(LittlebearDelivery);
}
static inline bool littlebear_delivery_reserve(LittlebearSubscribers *s, size_t bytes) {
  return s->reserve && s->reserve(s->context, bytes);
}
static inline void littlebear_update_release(LittlebearSubscribers *s, LittlebearSharedUpdate *update) {
  assert(update && update->refs);
  if (!--update->refs) {
    s->update_bytes -= sizeof(*update) + update->size;
    free(update);
  }
}
/* Transfer a queue's reference to the caller, including its logical byte cost. */
static inline LittlebearSharedUpdate *littlebear_delivery_pop(LittlebearSubscribers *s, LittlebearSubscription *sub) {
  LittlebearDelivery *d = sub->head;
  LittlebearSharedUpdate *update;
  if (!d) return NULL;
  update = d->update;
  sub->head = d->next;
  if (!sub->head) sub->tail = NULL;
  sub->owner->delivery_bytes -= sizeof(*d);
  --s->delivery_count;
  free(d);
  return update;
}
static inline void littlebear_delivery_release(LittlebearSubscribers *s, LittlebearPeer *c, LittlebearSharedUpdate *update) {
  c->delivery_bytes -= sizeof(c->output_header) + update->size;
  littlebear_update_release(s, update);
}
static inline void littlebear_deliveries_clear(LittlebearSubscribers *s, LittlebearSubscription *sub) {
  LittlebearSharedUpdate *update;
  while ((update = littlebear_delivery_pop(s, sub))) littlebear_delivery_release(s, sub->owner, update);
}
static inline void littlebear_output_update_release(LittlebearSubscribers *s, LittlebearPeer *c) {
  if (!c->output_update) return;
  littlebear_delivery_release(s, c, c->output_update);
  c->output_update = NULL;
}
static inline void littlebear_delivery_integer(uint8_t *p, uint64_t value, unsigned bytes) {
  for (unsigned i = 0; i < bytes; ++i)
    p[bytes - i - 1] = (uint8_t)(value >> (8 * i));
}
static inline void littlebear_delivery_start(LittlebearSubscribers *s, LittlebearSubscription *sub, LittlebearChannel *ch) {
  LittlebearPeer *c = sub->owner;
  assert(!c->output_update && sub->head);
  c->output_update = littlebear_delivery_pop(s, sub);
  /* Connection-owned frame prefix; shared body is never copied per peer. */
  littlebear_delivery_integer(c->output_header, c->output_update->size + 8, 4);
  littlebear_delivery_integer(c->output_header + 4, 0, 4);
  littlebear_delivery_integer(c->output_header + 8, ch->id, 4);
  ch->known = true;
  ch->announced = c->output_update->after;
}
static inline void littlebear_subscription_clean(LittlebearSubscription *sub) {
  LittlebearPeer *c = sub->owner;
  if (!sub->dirty) return;
  if (sub->dirty_prev) sub->dirty_prev->dirty_next = sub->dirty_next;
  else c->dirty_head = sub->dirty_next;
  if (sub->dirty_next) sub->dirty_next->dirty_prev = sub->dirty_prev;
  else c->dirty_tail = sub->dirty_prev;
  sub->dirty_prev = sub->dirty_next = NULL;
  sub->dirty = false;
}
static inline void littlebear_subscription_dirty(LittlebearSubscribers *s, LittlebearSubscription *sub) {
  LittlebearPeer *c = sub->owner;
  if (c->closing) return;
  if (!sub->dirty) {
    sub->dirty = true;
    sub->dirty_prev = c->dirty_tail;
    if (c->dirty_tail) c->dirty_tail->dirty_next = sub;
    else c->dirty_head = sub;
    c->dirty_tail = sub;
  }
  if (s->wake) s->wake(s->context, c);
}
static inline LittlebearWatch *littlebear_watch_find(LittlebearSubscribers *s, LittlebearNamespace ns) {
  ContainersPair *p = containers_map_get(&s->watches, ns.low64);
  LittlebearWatch *w = p ? (LittlebearWatch *)p->value : NULL;
  while (w && !littlebear_namespace_equal(w->ns, ns)) w = w->collision_next;
  return w;
}
static inline bool littlebear_subscription_add(LittlebearSubscribers *s, LittlebearPeer *c, LittlebearChannel *ch) {
  LittlebearNamespace ns = littlebear_name(ch->name);
  LittlebearWatch *w = littlebear_watch_find(s, ns);
  LittlebearSubscription *sub;
  if (ch->subscription) {
    littlebear_subscription_dirty(s, ch->subscription);
    return true;
  }
  sub = (LittlebearSubscription *)calloc(1, sizeof(*sub));
  if (!sub) return false;
  if (!w) {
    ContainersPair *p = containers_map_get(&s->watches, ns.low64);
    w = (LittlebearWatch *)calloc(1, sizeof(*w));
    if (!w) { free(sub); return false; }
    w->ns = ns;
    w->collision_next = p ? (LittlebearWatch *)p->value : NULL;
    if (!containers_map_put(&s->watches, ns.low64, (uintptr_t)w)) {
      free(w); free(sub); return false;
    }
    ++s->watch_count;
  }
  sub->owner = c;
  sub->channel_id = ch->id;
  sub->watch = w;
  sub->next = w->head;
  if (w->head) w->head->prev = sub;
  w->head = sub;
  ch->subscription = sub;
  ++s->subscription_count;
  littlebear_subscription_dirty(s, sub);
  return true;
}
static inline void littlebear_presence_clear(LittlebearSubscribers *s, LittlebearSubscription *sub) {
  if (sub->presence) littlebear_delivery_release(s, sub->owner, sub->presence);
  sub->presence = NULL;
}
/* At most one pending presence image per subscriber. Drop under pressure.
 * Slow readers do not accumulate a history of cursor positions. */
static inline void littlebear_subscribers_presence(LittlebearSubscribers *s, LittlebearNamespace ns, LittlebearBytes image) {
  LittlebearWatch *w = littlebear_watch_find(s, ns);
  if (!w || image.size > 65536) return;
  size_t size = 17 + image.size, bytes = sizeof(LittlebearSharedUpdate) + size;
  LittlebearSharedUpdate *u = NULL;
  for (LittlebearSubscription *sub = w->head; sub; sub = sub->next) {
    LittlebearPeer *c = sub->owner;
    if (!sub->presence_enabled || c->closing) continue;
    littlebear_presence_clear(s, sub);
    if (c->delivery_bytes > LB_DELIVERY_LIMIT - sizeof(c->output_header) - size) continue;
    if (!u) {
      if (!littlebear_delivery_reserve(s, bytes) || !(u = (LittlebearSharedUpdate *)calloc(1, bytes))) return;
      s->update_bytes += bytes;
      u->size = size;
      u->data[0] = lb_status_presence;
      memcpy(u->data + 17, image.data, image.size);
    }
    ++u->refs;
    sub->presence = u;
    c->delivery_bytes += sizeof(c->output_header) + size;
    littlebear_subscription_dirty(s, sub);
  }
}
static inline void littlebear_subscription_remove(LittlebearSubscribers *s, LittlebearSubscription *sub) {
  LittlebearWatch *w;
  if (!sub) return;
  w = sub->watch;
  littlebear_subscription_clean(sub);
  littlebear_presence_clear(s, sub);
  littlebear_deliveries_clear(s, sub);
  if (sub->prev) sub->prev->next = sub->next;
  else w->head = sub->next;
  if (sub->next) sub->next->prev = sub->prev;
  free(sub);
  --s->subscription_count;
  if (!w->head) {
    ContainersPair *p = containers_map_get(&s->watches, w->ns.low64);
    LittlebearWatch *head = (LittlebearWatch *)p->value;
    if (head == w) p->value = (uintptr_t)w->collision_next;
    else {
      while (head->collision_next != w) head = head->collision_next;
      head->collision_next = w->collision_next;
    }
    if (!p->value) containers_map_erase(&s->watches, w->ns.low64);
    free(w);
    --s->watch_count;
  }
}
static inline void littlebear_subscribers_published(LittlebearSubscribers *s, LittlebearNamespace ns, uint64_t before,
                                         uint64_t after, uint64_t epoch, uint64_t fingerprint,
                                         LittlebearBytes records) {
  LittlebearWatch *w = littlebear_watch_find(s, ns);
  LittlebearSharedUpdate *update = NULL;
  bool unavailable = records.size > LB_MAX_FRAME - 33;
  if (!w) return; /* No history retained for absent/future subscribers. */
  for (LittlebearSubscription *sub = w->head; sub; sub = sub->next) {
    LittlebearPeer *c = sub->owner;
    ContainersPair *found;
    LittlebearChannel *ch;
    size_t cost = sizeof(LittlebearDelivery) + sizeof(c->output_header) + 25 + records.size;
    LittlebearDelivery *d;
    if (c->closing) continue;
    found = containers_map_get(&c->channel_index, sub->channel_id);
    assert(found);
    ch = &c->channels[found->value];
    if (!ch->optimistic || !ch->known || sub->resync ||
        (sub->tail ? sub->tail->update->after : ch->announced) != before ||
        cost > LB_DELIVERY_LIMIT || c->delivery_bytes > LB_DELIVERY_LIMIT - cost)
      goto fallback;
    if (!update && !unavailable) {
      size_t bytes = sizeof(*update) + 25 + records.size;
      if (littlebear_delivery_reserve(s, bytes + sizeof(*d))) update = (LittlebearSharedUpdate *)malloc(bytes);
      if (update) {
        update->refs = 1; /* Publisher retains a reference through fanout. */
        update->size = 25 + records.size;
        update->before = before;
        update->after = after;
        update->data[0] = lb_status_record_changes;
        littlebear_delivery_integer(update->data + 1, epoch, 8);
        littlebear_delivery_integer(update->data + 9, after, 8);
        littlebear_delivery_integer(update->data + 17, fingerprint, 8);
        if (records.size) memcpy(update->data + 25, records.data, records.size);
        s->update_bytes += bytes;
      } else unavailable = true;
    }
    if (!update || !littlebear_delivery_reserve(s, sizeof(*d))) goto fallback;
    d = (LittlebearDelivery *)malloc(sizeof(*d));
    if (!d) goto fallback;
    d->next = NULL;
    d->update = update;
    ++update->refs;
    ++s->delivery_count;
    c->delivery_bytes += cost;
    if (sub->tail) sub->tail->next = d;
    else sub->head = d;
    sub->tail = d;
    littlebear_subscription_dirty(s, sub);
    continue;
fallback:
    /* Only this subscription loses its chain. Already submitted socket bytes
     * remain pinned until completion; send a fresh opening after they drain. */
    littlebear_deliveries_clear(s, sub);
    sub->resync = true;
    littlebear_subscription_dirty(s, sub);
  }
  if (update) littlebear_update_release(s, update);
}
static inline void littlebear_subscribers_changed(LittlebearSubscribers *s, LittlebearNamespace ns,
                                       const LittlebearPublication *publication) {
  if (publication) {
    littlebear_subscribers_published(s, ns, publication->before, publication->after,
                           publication->epoch, publication->fingerprint, publication->records);
    return;
  }
  LittlebearWatch *w = littlebear_watch_find(s, ns);
  if (w) for (LittlebearSubscription *sub = w->head; sub; sub = sub->next)
    littlebear_subscription_dirty(s, sub);
}
/* The caller decides when a fresh namespace view supersedes queued batches. */
static inline void littlebear_subscription_reset_revision(LittlebearSubscribers *s, LittlebearChannel *ch, uint64_t revision) {
  if (!ch || !ch->subscribed) return;
  ch->announced = revision;
  ch->known = true;
  if (ch->subscription) {
    littlebear_deliveries_clear(s, ch->subscription);
    ch->subscription->resync = false;
  }
}
/* At most one dirty subscription per turn. Busy namespaces are reawakened by
 * publication after unlock; an unchanged subscription does not spin. */
static inline bool littlebear_subscriber_next(LittlebearSubscribers *s, LittlebearPeer *peer, const LittlebearDirectory *namespaces, uint64_t epoch,
                                    LittlebearBuffer *reply, uint32_t *channel_id) {
  LittlebearSubscription *sub = peer->dirty_head;
  LittlebearChannel *ch;
  LittlebearNamespace ns;
  uint64_t revision;
  ContainersPair *found;
  if (!sub) return true;
  found = containers_map_get(&peer->channel_index, sub->channel_id);
  assert(found);
  ch = &peer->channels[found->value];
  littlebear_subscription_clean(sub);
  if (sub->head && !sub->resync) {
    assert(ch->known && ch->announced == sub->head->update->before);
    littlebear_delivery_start(s, sub, ch);
    littlebear_subscription_dirty(s, sub);
    return true;
  }
  if (sub->presence) {
    assert(!peer->output_update);
    peer->output_update = sub->presence;
    sub->presence = NULL;
    littlebear_delivery_integer(peer->output_header, peer->output_update->size + 8, 4);
    littlebear_delivery_integer(peer->output_header + 4, 0, 4);
    littlebear_delivery_integer(peer->output_header + 8, ch->id, 4);
    littlebear_subscription_dirty(s, sub);
    return true;
  }
  ns = littlebear_name(ch->name);
  if (littlebear_namespace_writing(namespaces, ns)) return true;
  revision = littlebear_namespace_revision(namespaces, ns);
  if (ch->known && ch->announced == revision && !sub->resync) return true;
  LittlebearNamespaceEntry *entry = littlebear_directory_entry(namespaces, ns);
  littlebear_reply_header(reply, entry ? lb_status_namespace_changed : lb_status_absent, epoch, revision);
  if (entry && !littlebear_exchange_begin(littlebear_index_source(&entry->value), reply)) return false;
  if (reply->failed) return false;
  *channel_id = ch->id;
  ch->known = true;
  ch->announced = revision;
  sub->resync = false;
  return true;
}
#endif
