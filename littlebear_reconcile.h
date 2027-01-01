#ifndef LITTLEBEAR_RECONCILE_H
#define LITTLEBEAR_RECONCILE_H
#include "littlebear_record_id.h"
#ifdef LB_MEMBER_IDS
static const uint8_t lb_recon_MAGIC[] = {'L', 'B', 'R', 4};
#else
static const uint8_t lb_recon_MAGIC[] = {'L', 'B', 'R', 3};
#endif
enum {
  lb_recon_ID_BYTES = sizeof(LittlebearRecordId),
  lb_recon_FINGERPRINT_BYTES = 8,
  lb_recon_LEAF_IDS = 32,
  lb_recon_FANOUT = 16,
  lb_recon_MAX_SPLIT_BYTES = lb_recon_FANOUT * (2 + 2 * lb_recon_ID_BYTES + lb_recon_FINGERPRINT_BYTES),
  lb_recon_MAX_LIST_BYTES = 2 + 2 * lb_recon_ID_BYTES + 1 +
      lb_recon_LEAF_IDS * (lb_recon_ID_BYTES + lb_recon_FINGERPRINT_BYTES),
  lb_recon_MIN_OUTPUT_CAPACITY = sizeof(lb_recon_MAGIC) +
      (lb_recon_MAX_SPLIT_BYTES > lb_recon_MAX_LIST_BYTES ? lb_recon_MAX_SPLIT_BYTES
                                                          : lb_recon_MAX_LIST_BYTES)
};

// [low, high). high=0 means infinity, so {} covers every ID, including the maximum ID.
typedef struct LittlebearReconRange {
  LittlebearRecordId low, high;
} LittlebearReconRange;
static inline bool littlebear_recon_valid(LittlebearReconRange r) {
  return r.high == 0 || r.low < r.high;
}
static inline bool littlebear_recon_contains(LittlebearReconRange r, LittlebearRecordId id) {
  return id >= r.low && (r.high == 0 || id < r.high);
}
static inline bool littlebear_recon_upper_bound(LittlebearReconRange r, LittlebearRecordId *out) {
  if (r.high == 0)
    return false;
  *out = r.high;
  return true;
}
typedef struct LittlebearReconSummary {
  uint64_t count, fingerprint;
} LittlebearReconSummary;
typedef struct LittlebearReconItem {
  LittlebearRecordId id;
  uint64_t fingerprint;
} LittlebearReconItem;
// All callbacks read one stable snapshot. summarize uses cached count/XOR
// accumulators; select returns the ID at a global zero-based rank. list writes
// the first min(size,capacity) items sorted by unique ID, or SIZE_MAX on error.
// Range XORs combine stored fingerprints, never IDs. The caller chooses both.
typedef struct LittlebearReconSource {
  void *context;
  bool (*summarize)(void *, LittlebearReconRange, LittlebearReconSummary *);
  bool (*select)(void *, uint64_t, LittlebearRecordId *);
  size_t (*list)(void *, LittlebearReconRange, LittlebearReconItem *, size_t);
} LittlebearReconSource;
typedef struct LittlebearReconBytes {
  const uint8_t *data;
  size_t size;
} LittlebearReconBytes;
typedef struct LittlebearReconOutput {
  uint8_t *data;
  size_t capacity, size;
  LittlebearRecordId previous_high;
} LittlebearReconOutput;
// A shared ID with unequal fingerprints appears in BOTH have and need. The
// driver applies namespace authority to choose the version; this is not deletion.
typedef struct LittlebearReconDifferences {
  LittlebearRecordId *have;
  size_t have_capacity, have_count;
  LittlebearRecordId *need;
  size_t need_capacity, need_count;
} LittlebearReconDifferences;
// One LittlebearReconCursor per incoming packet. Keep packet LittlebearReconBytes alive while resuming it.
typedef struct LittlebearReconCursor {
  size_t offset;
  LittlebearReconRange working;
  bool traversing;
  LittlebearRecordId previous_high;
} LittlebearReconCursor;
typedef enum { lb_recon_role_initiator, lb_recon_role_responder } LittlebearReconRole;
typedef enum {
  lb_recon_status_complete,
  lb_recon_status_more,
  lb_recon_status_output_full,
  lb_recon_status_differences_full,
  lb_recon_status_invalid_input,
  lb_recon_status_source_error,
  lb_recon_status_invalid_argument
} LittlebearReconStatus;
typedef enum {
  lb_recon_kind_summary = 0,
  lb_recon_kind_offer = 1,
  lb_recon_kind_answer = 2
} LittlebearReconKind;
typedef struct LittlebearReconWorkspace {
  LittlebearReconItem own[lb_recon_LEAF_IDS + 1]; // Also holds the 16 cut boundaries while refining.
  LittlebearReconItem remote[lb_recon_LEAF_IDS];
  LittlebearRecordId have[lb_recon_LEAF_IDS], need[lb_recon_LEAF_IDS];
  uint64_t summaries[lb_recon_FANOUT];
} LittlebearReconWorkspace;
typedef struct LittlebearReconFrame {
  LittlebearReconRange part;
  LittlebearReconKind type;
  uint64_t fingerprint;
  size_t count;
} LittlebearReconFrame;

static inline size_t littlebear_recon_integer_bytes(LittlebearRecordId value) {
  size_t width = 0;
  while (value) {
    ++width;
    value >>= 8;
  }
  return width;
}
// Omit whole ID LittlebearReconBytes shared by every integer in this LittlebearReconRange.
static inline size_t littlebear_recon_suffix_bytes(LittlebearReconRange r) {
  return littlebear_recon_integer_bytes(r.low ^ (r.high ? r.high - 1 : ~(LittlebearRecordId)0));
}
static inline size_t littlebear_recon_frame_size(LittlebearReconRange r, LittlebearReconKind type, size_t count) {
  return 2 + littlebear_recon_integer_bytes(r.low) + littlebear_recon_integer_bytes(r.high) +
         (type == lb_recon_kind_summary
              ? (size_t)lb_recon_FINGERPRINT_BYTES
              : 1 + count * (littlebear_recon_suffix_bytes(r) + lb_recon_FINGERPRINT_BYTES));
}
static inline void littlebear_recon_write_integer(LittlebearReconOutput *out, LittlebearRecordId value, size_t width) {
  for (size_t i = width; i != 0; --i)
    out->data[out->size++] = (uint8_t)(value >> (8 * (i - 1)));
}
static inline void littlebear_recon_write_frame(LittlebearReconOutput *out, LittlebearReconRange r, LittlebearReconKind type,
                                        const LittlebearReconItem *items, size_t count,
                                        uint64_t fingerprint) {
  // A first LittlebearReconFrame is always self-contained, so streamed chunks can be joined.
  const bool adjacent = out->previous_high != 0 && r.low == out->previous_high;
#ifdef LB_MEMBER_IDS
  /* LBR4 packs the low width above the two type bits. 17 inherits the last high. */
  unsigned low = adjacent ? 17 : (unsigned)littlebear_recon_integer_bytes(r.low);
  out->data[out->size++] = (uint8_t)(type | (low << 2));
  out->data[out->size++] = (uint8_t)littlebear_recon_integer_bytes(r.high);
#else
  out->data[out->size++] = (uint8_t)(type);
  out->data[out->size++] = (uint8_t)(((adjacent ? 9 : littlebear_recon_integer_bytes(r.low)) << 4) |
                                     littlebear_recon_integer_bytes(r.high));
#endif
  if (!adjacent)
    littlebear_recon_write_integer(out, r.low, littlebear_recon_integer_bytes(r.low));
  littlebear_recon_write_integer(out, r.high, littlebear_recon_integer_bytes(r.high));
  out->previous_high = r.high;
  if (type == lb_recon_kind_summary)
    littlebear_recon_write_integer(out, fingerprint, lb_recon_FINGERPRINT_BYTES);
  else {
    out->data[out->size++] = (uint8_t)(count);
    for (size_t i = 0; i < count; ++i) {
      littlebear_recon_write_integer(out, items[i].id, littlebear_recon_suffix_bytes(r));
      littlebear_recon_write_integer(out, items[i].fingerprint, lb_recon_FINGERPRINT_BYTES);
    }
  }
}
static inline bool littlebear_recon_take(LittlebearReconBytes packet, size_t *position, size_t width,
                                 LittlebearRecordId *value) {
  if (*position > packet.size || width > packet.size - *position)
    return false;
  *value = 0;
  for (size_t i = 0; i < width; ++i)
    *value = (*value << 8) | packet.data[(*position)++];
  return true;
}
static inline bool littlebear_recon_read_frame(LittlebearReconBytes packet, size_t *position, LittlebearReconFrame *f,
                                       LittlebearReconWorkspace *w, LittlebearRecordId previous_high) {
  if (*position > packet.size || packet.size - *position < 2) return false;
  unsigned tag = packet.data[(*position)++], widths = packet.data[(*position)++];
#ifdef LB_MEMBER_IDS
  unsigned low_width = tag >> 2, high_width = widths;
  tag &= 3;
#else
  unsigned low_width = widths >> 4, high_width = widths & 15;
#endif
  const unsigned adjacent = lb_recon_ID_BYTES + 1;
  if (tag > lb_recon_kind_answer || low_width > adjacent || high_width > lb_recon_ID_BYTES ||
      (low_width == adjacent && !previous_high))
    return false;
  f->type = (LittlebearReconKind)tag;
  f->part.low = previous_high;
  if ((low_width != adjacent && (!littlebear_recon_take(packet, position, low_width, &f->part.low) ||
                          littlebear_recon_integer_bytes(f->part.low) != low_width)) ||
      !littlebear_recon_take(packet, position, high_width, &f->part.high) ||
      littlebear_recon_integer_bytes(f->part.high) != high_width || !littlebear_recon_valid(f->part))
    return false;
  LittlebearRecordId value;
  if (f->type == lb_recon_kind_summary) {
    if (!littlebear_recon_take(packet, position, lb_recon_FINGERPRINT_BYTES, &value)) return false;
    f->fingerprint = (uint64_t)value;
    return true;
  }
  if (!littlebear_recon_take(packet, position, 1, &value) || value > lb_recon_LEAF_IDS)
    return false;
  f->count = (size_t)(value);
  const size_t suffix = littlebear_recon_suffix_bytes(f->part);
  const LittlebearRecordId shared = suffix == lb_recon_ID_BYTES ? 0 : f->part.low & ((~(LittlebearRecordId)0) << (suffix * 8));
  for (size_t i = 0; i < f->count; ++i) {
    if (!littlebear_recon_take(packet, position, suffix, &value))
      return false;
    w->remote[i].id = shared | value;
    if (!littlebear_recon_take(packet, position, lb_recon_FINGERPRINT_BYTES, &value))
      return false;
    w->remote[i].fingerprint = (uint64_t)value;
    if (!littlebear_recon_contains(f->part, w->remote[i].id) ||
        (i != 0 && w->remote[i - 1].id >= w->remote[i].id))
      return false;
  }
  return true;
}
static inline bool littlebear_recon_read_own(LittlebearReconSource src, LittlebearReconRange r, LittlebearReconWorkspace *w,
                                     size_t *count) {
  *count = src.list(src.context, r, w->own, lb_recon_LEAF_IDS + 1);
  if (*count > lb_recon_LEAF_IDS + 1)
    return false;
  for (size_t i = 0; i < *count; ++i)
    if (!littlebear_recon_contains(r, w->own[i].id) || (i != 0 && w->own[i - 1].id >= w->own[i].id))
      return false;
  return true;
}
static inline bool littlebear_recon_initialize_output(LittlebearReconOutput *out) {
  out->size = 0;
  out->previous_high = 0;
  if (out->data == NULL || out->capacity < sizeof(lb_recon_MAGIC))
    return false;
  memcpy(out->data, lb_recon_MAGIC, sizeof(lb_recon_MAGIC));
  out->size = sizeof(lb_recon_MAGIC);
  return true;
}
static inline bool littlebear_recon_room(const LittlebearReconOutput *out, size_t needed) {
  return needed <= out->capacity - out->size;
}

// Partition by accumulated record count. Each group has n/16 records, with one
// extra in the first n%16 groups. Rank selection supplies actual ID boundaries.
// Keep the parent's full extent, including gaps containing only the peer's IDs.
static inline LittlebearReconStatus littlebear_recon_refine(LittlebearReconSource src, LittlebearReconRange parent,
                                              uint64_t count, LittlebearReconWorkspace *w,
                                              LittlebearReconOutput *out) {
  if (count <= lb_recon_LEAF_IDS)
    return lb_recon_status_source_error;
  LittlebearReconSummary before = CT_ZERO;
  if (parent.low && !src.summarize(src.context, (LittlebearReconRange){0, parent.low}, &before))
    return lb_recon_status_source_error;
  if (count > UINT64_MAX - before.count)
    return lb_recon_status_source_error;
  uint64_t rank = before.count;
  LittlebearRecordId low = parent.low;
  const uint64_t per_group = count / lb_recon_FANOUT, extra = count % lb_recon_FANOUT;
  size_t needed = 0;
  for (size_t i = 0; i < lb_recon_FANOUT; ++i) {
    rank += per_group + (i < extra);
    LittlebearRecordId high = parent.high;
    if (i + 1 != lb_recon_FANOUT &&
        (!src.select(src.context, rank, &high) || high <= low || !littlebear_recon_contains(parent, high)))
      return lb_recon_status_source_error;
    w->own[i].id = high;
    needed += littlebear_recon_frame_size((LittlebearReconRange){low, high}, lb_recon_kind_summary, 0);
    low = high;
  }
  if (!littlebear_recon_room(out, needed))
    return lb_recon_status_output_full;
  low = parent.low;
  for (size_t i = 0; i < lb_recon_FANOUT; ++i) {
    LittlebearReconSummary child;
    if (!src.summarize(src.context, (LittlebearReconRange){low, w->own[i].id}, &child) ||
        child.count != per_group + (i < extra))
      return lb_recon_status_source_error;
    w->summaries[i] = child.fingerprint;
    low = w->own[i].id;
  }
  low = parent.low;
  for (size_t i = 0; i < lb_recon_FANOUT; ++i) {
    littlebear_recon_write_frame(out, (LittlebearReconRange){low, w->own[i].id}, lb_recon_kind_summary, NULL, 0,
                         w->summaries[i]);
    low = w->own[i].id;
  }
  return lb_recon_status_complete;
}
// Preserve the small opening: one whole-namespace XOR for larger sets. The
// count accumulator avoids probing IDs until explicit enumeration is needed.
static inline LittlebearReconStatus littlebear_recon_begin(LittlebearReconSource src, LittlebearReconWorkspace *w,
                                             LittlebearReconOutput *out) {
  if (out)
    out->size = 0;
  if (!src.list || !src.summarize || !src.select || !w || !out)
    return lb_recon_status_invalid_argument;
  if (!littlebear_recon_initialize_output(out))
    return lb_recon_status_output_full;
  LittlebearReconSummary root;
  if (!src.summarize(src.context, (LittlebearReconRange)CT_ZERO, &root))
    return lb_recon_status_source_error;
  if (root.count <= lb_recon_LEAF_IDS) {
    if (!littlebear_recon_room(out, littlebear_recon_frame_size((LittlebearReconRange)CT_ZERO, lb_recon_kind_offer,
                                                (size_t)(root.count))))
      return lb_recon_status_output_full;
    size_t count;
    if (!littlebear_recon_read_own(src, (LittlebearReconRange)CT_ZERO, w, &count) || count != root.count)
      return lb_recon_status_source_error;
    littlebear_recon_write_frame(out, (LittlebearReconRange)CT_ZERO, lb_recon_kind_offer, w->own, count, 0);
  } else {
    if (!littlebear_recon_room(out, littlebear_recon_frame_size((LittlebearReconRange)CT_ZERO, lb_recon_kind_summary, 0)))
      return lb_recon_status_output_full;
    littlebear_recon_write_frame(out, (LittlebearReconRange)CT_ZERO, lb_recon_kind_summary, NULL, 0,
                         root.fingerprint);
  }
  return lb_recon_status_complete;
}

// Output/difference counts reset each call. *_full and more are resumable:
// drain results and retain the packet/LittlebearReconCursor. Only the initiator gets have/need.
// A visit handles one LittlebearReconSummary (up to 16 child summaries) or at most 32 local IDs.
// Input must not overlap LittlebearReconOutput, LittlebearReconDifferences, or LittlebearReconWorkspace. Finish a
// direction only once every input chunk is consumed and no response frames remain.
static inline LittlebearReconStatus littlebear_recon_receive(LittlebearReconSource src, LittlebearReconRole side,
                                               LittlebearReconBytes packet, LittlebearReconCursor *at,
                                               LittlebearReconWorkspace *w, LittlebearReconOutput *out,
                                               LittlebearReconDifferences *diff, size_t work_budget) {
  if (out)
    out->size = 0;
  if (diff)
    diff->have_count = diff->need_count = 0;
  if (!src.list || !src.summarize || !src.select || !w || !out || !diff || !at || !packet.data ||
      work_budget == 0 || (diff->have_capacity && !diff->have) ||
      (diff->need_capacity && !diff->need))
    return lb_recon_status_invalid_argument;
  if (packet.size < sizeof(lb_recon_MAGIC) ||
      memcmp(packet.data, lb_recon_MAGIC, sizeof(lb_recon_MAGIC)) != 0 ||
      (at->offset != 0 && at->offset < sizeof(lb_recon_MAGIC)) || at->offset > packet.size)
    return lb_recon_status_invalid_input;
  if (!littlebear_recon_initialize_output(out))
    return lb_recon_status_output_full;
  if (at->offset == 0)
    at->offset = sizeof(lb_recon_MAGIC);
  size_t visits = 0;
  while (at->offset != packet.size && visits < work_budget) {
    size_t end = at->offset;
    LittlebearReconFrame incoming = CT_ZERO;
    if (!littlebear_recon_read_frame(packet, &end, &incoming, w, at->previous_high))
      return lb_recon_status_invalid_input;
    if (incoming.type == lb_recon_kind_summary) {
      if (at->traversing)
        return lb_recon_status_invalid_input;
      ++visits;
      LittlebearReconSummary own;
      if (!src.summarize(src.context, incoming.part, &own))
        return lb_recon_status_source_error;
      if (incoming.fingerprint != own.fingerprint) {
        if (own.count > lb_recon_LEAF_IDS) {
          const LittlebearReconStatus refined = littlebear_recon_refine(src, incoming.part, own.count, w, out);
          if (refined != lb_recon_status_complete)
            return refined;
        } else {
          if (!littlebear_recon_room(out, littlebear_recon_frame_size(incoming.part, lb_recon_kind_offer,
                                                      (size_t)(own.count))))
            return lb_recon_status_output_full;
          size_t count;
          if (!littlebear_recon_read_own(src, incoming.part, w, &count) || count != own.count)
            return lb_recon_status_source_error;
          littlebear_recon_write_frame(out, incoming.part, lb_recon_kind_offer, w->own, count, 0);
        }
      }
      at->offset = end;
      at->previous_high = incoming.part.high;
      continue;
    }
    if (side == lb_recon_role_responder && incoming.type == lb_recon_kind_answer)
      return lb_recon_status_invalid_input;
    if (!at->traversing) {
      at->working = incoming.part;
      at->traversing = true;
    }
    if (!littlebear_recon_valid(at->working) || at->working.high != incoming.part.high ||
        !littlebear_recon_contains(incoming.part, at->working.low))
      return lb_recon_status_invalid_input;
    while (visits < work_budget) {
      ++visits;
      size_t own_count;
      if (!littlebear_recon_read_own(src, at->working, w, &own_count))
        return lb_recon_status_source_error;
      LittlebearReconRange chunk = at->working;
      const bool remaining = own_count > lb_recon_LEAF_IDS;
      if (remaining) {
        chunk.high = w->own[lb_recon_LEAF_IDS].id;
        own_count = lb_recon_LEAF_IDS;
      }
      if (side == lb_recon_role_responder) {
        if (!littlebear_recon_room(out, littlebear_recon_frame_size(chunk, lb_recon_kind_answer, own_count)))
          return lb_recon_status_output_full;
        littlebear_recon_write_frame(out, chunk, lb_recon_kind_answer, w->own, own_count, 0);
      } else {
        size_t first = 0;
        while (first < incoming.count && w->remote[first].id < chunk.low)
          ++first;
        size_t count = 0;
        while (first + count < incoming.count &&
               littlebear_recon_contains(chunk, w->remote[first + count].id))
          ++count;
        const LittlebearReconItem *remote = w->remote + first;
        size_t i = 0, j = 0, have = 0, need = 0;
        while (i < own_count || j < count) {
          if (j == count || (i < own_count && w->own[i].id < remote[j].id))
            w->have[have++] = w->own[i++].id;
          else if (i == own_count || remote[j].id < w->own[i].id)
            w->need[need++] = remote[j++].id;
          else {
            if (w->own[i].fingerprint != remote[j].fingerprint) {
              w->have[have++] = w->own[i].id;
              w->need[need++] = remote[j].id;
            }
            ++i;
            ++j;
          }
        }
        if (have > diff->have_capacity - diff->have_count ||
            need > diff->need_capacity - diff->need_count)
          return lb_recon_status_differences_full;
        if (have)
          memcpy(diff->have + diff->have_count, w->have, have * sizeof(LittlebearRecordId));
        if (need)
          memcpy(diff->need + diff->need_count, w->need, need * sizeof(LittlebearRecordId));
        diff->have_count += have;
        diff->need_count += need;
      }
      if (!remaining) {
        at->traversing = false;
        at->offset = end;
        at->previous_high = incoming.part.high;
        break;
      }
      at->working.low = chunk.high;
    }
  }
  return at->offset == packet.size ? lb_recon_status_complete : lb_recon_status_more;
}

typedef char LittlebearReconLayoutCheck[(sizeof(LittlebearReconItem) == lb_recon_ID_BYTES + 8 &&
    sizeof(LittlebearReconWorkspace) == 1680 + 129 * (lb_recon_ID_BYTES - 8))?1:-1];
#endif
