#ifndef LB_INDEX_SYNC_H
#define LB_INDEX_SYNC_H
#include "reconcile.h"
#include "index.h"
#ifdef LB_MEMBER_IDS
static inline ct_summary lb_index_before(lb_index *t, lb_record_id bound) {
  uint64_t key = bound >> 64, member = (uint64_t)bound;
  ct_summary s = ct_radix_below_weighted(t->root, key, lb_weight);
  if (member) {
    ct_record r;
    if (ct_radix_get(t, key, &r)) {
      ct_radix_branch *sub = lb_members(r.value);
      ct_summary extra = sub ? ct_radix_below(sub, member) : (ct_summary){1, r.hash};
      s.count += extra.count;
      s.hash ^= extra.hash;
    }
  }
  return s;
}
static inline bool lb_index_summarize_cb(void *ctx, lb_recon_range range, lb_recon_summary *out) {
  lb_index *t = ctx;
  /* Most cuts stay inside a collection. Avoid computing the same outer
   * prefix twice only to cancel it when combining the two summaries. */
  if (range.high && (range.low >> 64) == (range.high >> 64)) {
    ct_record r;
    *out = (lb_recon_summary){0};
    if (!ct_radix_get(t, range.low >> 64, &r))
      return true;
    lb_index sub = {lb_members(r.value), t->pool};
    if (!sub.root) {
      if (!(uint64_t)range.low)
        *out = (lb_recon_summary){1, r.hash};
      return true;
    }
    ct_summary s =
        ct_radix_summary(&sub, (ct_range){(uint64_t)range.low, (uint64_t)range.high, true});
    *out = (lb_recon_summary){s.count, s.hash};
    return true;
  }
  ct_summary a = lb_index_before(t, range.low);
  ct_summary b = range.high ? lb_index_before(t, range.high)
                            : (ct_summary){ct_radix_count(t), ct_radix_hash(t)};
  *out = (lb_recon_summary){b.count - a.count, b.hash ^ a.hash};
  return true;
}
/* A half-open composite range can start or end inside a collection. */
static inline size_t lb_index_list_cb(void *ctx, lb_recon_range r, lb_recon_item *out, size_t cap) {
  lb_index *t = ctx;
  uint64_t lo = r.low >> 64, hi = r.high >> 64;
  ct_range parents = {lo, hi, r.high && !(uint64_t)r.high};
  if ((uint64_t)r.high && hi < UINT64_MAX) {
    parents.high = hi + 1;
    parents.bounded = true;
  }
  ct_record batch[(lb_recon_LEAF_IDS + 1)], items[(lb_recon_LEAF_IDS + 1)];
  size_t used = 0;
  while (used < cap) {
    size_t count = ct_radix_list(t, parents, batch, CT_MIN(cap - used, (lb_recon_LEAF_IDS + 1)));
    if (!count)
      break;
    for (size_t i = 0; i < count && used < cap; i++) {
      ct_record row = batch[i];
      lb_index sub = {lb_members(row.value), t->pool};
      if (!sub.root) {
        lb_record_id id = lb_pair(row.key, 0);
        if (lb_recon_contains(r, id))
          out[used++] = (lb_recon_item){id, row.hash};
        continue;
      }
      ct_range part = {row.key == lo ? (uint64_t)r.low : 0, (uint64_t)r.high,
                       r.high && row.key == hi};
      while (used < cap) {
        size_t limit = CT_MIN((lb_recon_LEAF_IDS + 1), cap - used);
        size_t size = ct_radix_list(&sub, part, items, limit);
        for (size_t j = 0; j < size; j++)
          out[used++] = (lb_recon_item){lb_pair(row.key, items[j].key), items[j].hash};
        if (size < limit || items[size - 1].key == UINT64_MAX)
          break;
        part.low = items[size - 1].key + 1;
      }
    }
    if (batch[count - 1].key == UINT64_MAX)
      break;
    parents.low = batch[count - 1].key + 1;
  }
  return used;
}
#else
static inline ct_range lb_index_bounds(lb_recon_range p) {
  ct_range r = {p.low, p.high, p.high != 0};
  return r;
}
static inline bool lb_index_summarize_cb(void *ctx, lb_recon_range p, lb_recon_summary *out) {
  ct_summary s = lb_index_summary((lb_index *)ctx, lb_index_bounds(p));
  out->count = s.count;
  out->fingerprint = s.hash;
  return true;
}
static inline size_t lb_index_list_cb(void *ctx, lb_recon_range p, lb_recon_item *out,
                                      size_t capacity) {
  /* Normal reconciliation requests fit in one walk. Preserve the source
   * contract for larger buffers without a rank lookup per record. */
  ct_record records[lb_recon_LEAF_IDS + 1];
  ct_range range = lb_index_bounds(p);
  size_t used = 0;
  while (used < capacity) {
    size_t limit = CT_MIN(capacity - used, lb_recon_LEAF_IDS + 1);
    size_t n = ct_radix_list((lb_index *)ctx, range, records, limit);
    for (size_t i = 0; i < n; ++i)
      out[used++] = (lb_recon_item){records[i].key, records[i].hash};
    if (n < limit || records[n - 1].key == UINT64_MAX)
      break;
    range.low = records[n - 1].key + 1;
  }
  return used;
}
#endif
static inline bool lb_index_select_cb(void *ctx, uint64_t rank, lb_record_id *out) {
  return lb_index_select_id((lb_index *)ctx, rank, out);
}
static inline lb_recon_source lb_index_source(lb_index *h) {
  lb_recon_source s = {h, lb_index_summarize_cb, lb_index_select_cb, lb_index_list_cb};
  return s;
}
#endif
