#ifndef LITTLEBEAR_INDEX_SYNC_H
#define LITTLEBEAR_INDEX_SYNC_H
#include "littlebear_reconcile.h"
#include "littlebear_index.h"
#ifdef LB_MEMBER_IDS
static inline ContainersSummary littlebear_index_before(LittlebearIndex *t, LittlebearRecordId bound) {
  uint64_t key = bound >> 64, member = (uint64_t)bound;
  ContainersSummary s = containers_radix_below_weighted(t->root, key, littlebear_weight);
  if (member) {
    ContainersRecord r;
    if (containers_radix_get(t, key, &r)) {
      ContainersRadixBranch *sub = littlebear_members(r.value);
      ContainersSummary extra = sub ? containers_radix_below(sub, member) : (ContainersSummary){1, r.hash};
      s.count += extra.count;
      s.hash ^= extra.hash;
    }
  }
  return s;
}
static inline bool littlebear_index_summarize_cb(void *ctx, LittlebearReconRange range, LittlebearReconSummary *out) {
  LittlebearIndex *t = ctx;
  /* Most cuts stay inside a collection. Avoid computing the same outer
   * prefix twice only to cancel it when combining the two summaries. */
  if (range.high && (range.low >> 64) == (range.high >> 64)) {
    ContainersRecord r;
    *out = (LittlebearReconSummary){0};
    if (!containers_radix_get(t, range.low >> 64, &r))
      return true;
    LittlebearIndex sub = {littlebear_members(r.value), t->pool};
    if (!sub.root) {
      if (!(uint64_t)range.low)
        *out = (LittlebearReconSummary){1, r.hash};
      return true;
    }
    ContainersSummary s =
        containers_radix_summary(&sub, (ContainersRange){(uint64_t)range.low, (uint64_t)range.high, true});
    *out = (LittlebearReconSummary){s.count, s.hash};
    return true;
  }
  ContainersSummary a = littlebear_index_before(t, range.low);
  ContainersSummary b = range.high ? littlebear_index_before(t, range.high)
                            : (ContainersSummary){containers_radix_count(t), containers_radix_hash(t)};
  *out = (LittlebearReconSummary){b.count - a.count, b.hash ^ a.hash};
  return true;
}
/* A half-open composite range can start or end inside a collection. */
static inline size_t littlebear_index_list_cb(void *ctx, LittlebearReconRange r, LittlebearReconItem *out, size_t cap) {
  LittlebearIndex *t = ctx;
  uint64_t lo = r.low >> 64, hi = r.high >> 64;
  ContainersRange parents = {lo, hi, r.high && !(uint64_t)r.high};
  if ((uint64_t)r.high && hi < UINT64_MAX) {
    parents.high = hi + 1;
    parents.bounded = true;
  }
  ContainersRecord batch[(lb_recon_LEAF_IDS + 1)], items[(lb_recon_LEAF_IDS + 1)];
  size_t used = 0;
  while (used < cap) {
    size_t count = containers_radix_list(t, parents, batch, CT_MIN(cap - used, (lb_recon_LEAF_IDS + 1)));
    if (!count)
      break;
    for (size_t i = 0; i < count && used < cap; i++) {
      ContainersRecord row = batch[i];
      LittlebearIndex sub = {littlebear_members(row.value), t->pool};
      if (!sub.root) {
        LittlebearRecordId id = littlebear_pair(row.key, 0);
        if (littlebear_recon_contains(r, id))
          out[used++] = (LittlebearReconItem){id, row.hash};
        continue;
      }
      ContainersRange part = {row.key == lo ? (uint64_t)r.low : 0, (uint64_t)r.high,
                       r.high && row.key == hi};
      while (used < cap) {
        size_t limit = CT_MIN((lb_recon_LEAF_IDS + 1), cap - used);
        size_t size = containers_radix_list(&sub, part, items, limit);
        for (size_t j = 0; j < size; j++)
          out[used++] = (LittlebearReconItem){littlebear_pair(row.key, items[j].key), items[j].hash};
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
static inline ContainersRange littlebear_index_bounds(LittlebearReconRange p) {
  ContainersRange r = {p.low, p.high, p.high != 0};
  return r;
}
static inline bool littlebear_index_summarize_cb(void *ctx, LittlebearReconRange p, LittlebearReconSummary *out) {
  ContainersSummary s = littlebear_index_summary((LittlebearIndex *)ctx, littlebear_index_bounds(p));
  out->count = s.count;
  out->fingerprint = s.hash;
  return true;
}
static inline size_t littlebear_index_list_cb(void *ctx, LittlebearReconRange p, LittlebearReconItem *out,
                                      size_t capacity) {
  /* Normal reconciliation requests fit in one walk. Preserve the source
   * contract for larger buffers without a rank lookup per record. */
  ContainersRecord records[lb_recon_LEAF_IDS + 1];
  ContainersRange range = littlebear_index_bounds(p);
  size_t used = 0;
  while (used < capacity) {
    size_t limit = CT_MIN(capacity - used, lb_recon_LEAF_IDS + 1);
    size_t n = containers_radix_list((LittlebearIndex *)ctx, range, records, limit);
    for (size_t i = 0; i < n; ++i)
      out[used++] = (LittlebearReconItem){records[i].key, records[i].hash};
    if (n < limit || records[n - 1].key == UINT64_MAX)
      break;
    range.low = records[n - 1].key + 1;
  }
  return used;
}
#endif
static inline bool littlebear_index_select_cb(void *ctx, uint64_t rank, LittlebearRecordId *out) {
  return littlebear_index_select_id((LittlebearIndex *)ctx, rank, out);
}
static inline LittlebearReconSource littlebear_index_source(LittlebearIndex *h) {
  LittlebearReconSource s = {h, littlebear_index_summarize_cb, littlebear_index_select_cb, littlebear_index_list_cb};
  return s;
}
#endif
