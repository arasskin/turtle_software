#ifndef DATAFRIEND_WEB_PROTOCOL_RECONCILE_H
#define DATAFRIEND_WEB_PROTOCOL_RECONCILE_H
#include "datafriend_web_protocol_base.h"
static const uint8_t lb_recon_MAGIC[] = {'L', 'B', 'R', 3};
enum {
  lb_recon_ID_BYTES = 8,
  lb_recon_FINGERPRINT_BYTES = 8,
  lb_recon_LEAF_IDS = 32,
  lb_recon_FANOUT = 16,
  lb_recon_MAX_SPLIT_BYTES = lb_recon_FANOUT * (2 + 16 + lb_recon_FINGERPRINT_BYTES),
  lb_recon_MAX_LIST_BYTES = 2 + 16 + 1 +
      lb_recon_LEAF_IDS * (lb_recon_ID_BYTES + lb_recon_FINGERPRINT_BYTES),
  lb_recon_MIN_OUTPUT_CAPACITY = sizeof(lb_recon_MAGIC) +
      (lb_recon_MAX_SPLIT_BYTES > lb_recon_MAX_LIST_BYTES ? lb_recon_MAX_SPLIT_BYTES
                                                          : lb_recon_MAX_LIST_BYTES)
};

// [low, high). high=0 means infinity, so {} covers every ID, including UINT64_MAX.
typedef struct DatafriendWebProtocolReconRange {
  uint64_t low, high;
} DatafriendWebProtocolReconRange;
static inline bool datafriend_web_protocol_recon_valid(DatafriendWebProtocolReconRange r) {
  return r.high == 0 || r.low < r.high;
}
static inline bool datafriend_web_protocol_recon_contains(DatafriendWebProtocolReconRange r, uint64_t id) {
  return id >= r.low && (r.high == 0 || id < r.high);
}
static inline bool datafriend_web_protocol_recon_upper_bound(DatafriendWebProtocolReconRange r, uint64_t *out) {
  if (r.high == 0)
    return false;
  *out = r.high;
  return true;
}
typedef struct DatafriendWebProtocolReconSummary {
  uint64_t count, fingerprint;
} DatafriendWebProtocolReconSummary;
typedef struct DatafriendWebProtocolReconItem {
  uint64_t id, fingerprint;
} DatafriendWebProtocolReconItem;
// All callbacks read one stable snapshot. summarize uses cached count/XOR
// accumulators; select returns the ID at a global zero-based rank. list writes
// the first min(size,capacity) items sorted by unique ID, or SIZE_MAX on error.
// Range XORs combine stored fingerprints, never IDs. The caller chooses both.
typedef struct DatafriendWebProtocolReconSource {
  void *context;
  bool (*summarize)(void *, DatafriendWebProtocolReconRange, DatafriendWebProtocolReconSummary *);
  bool (*select)(void *, uint64_t, uint64_t *);
  size_t (*list)(void *, DatafriendWebProtocolReconRange, DatafriendWebProtocolReconItem *, size_t);
} DatafriendWebProtocolReconSource;
typedef struct DatafriendWebProtocolReconBytes {
  const uint8_t *data;
  size_t size;
} DatafriendWebProtocolReconBytes;
typedef struct DatafriendWebProtocolReconOutput {
  uint8_t *data;
  size_t capacity, size;
  uint64_t previous_high;
} DatafriendWebProtocolReconOutput;
// A shared ID with unequal fingerprints appears in BOTH have and need. The
// driver applies namespace authority to choose the version; this is not deletion.
typedef struct DatafriendWebProtocolReconDifferences {
  uint64_t *have;
  size_t have_capacity, have_count;
  uint64_t *need;
  size_t need_capacity, need_count;
} DatafriendWebProtocolReconDifferences;
// One DatafriendWebProtocolReconCursor per incoming packet. Keep packet DatafriendWebProtocolReconBytes alive while resuming it.
typedef struct DatafriendWebProtocolReconCursor {
  size_t offset;
  DatafriendWebProtocolReconRange working;
  bool traversing;
  uint64_t previous_high;
} DatafriendWebProtocolReconCursor;
typedef enum { lb_recon_role_initiator, lb_recon_role_responder } DatafriendWebProtocolReconRole;
typedef enum {
  lb_recon_status_complete,
  lb_recon_status_more,
  lb_recon_status_output_full,
  lb_recon_status_differences_full,
  lb_recon_status_invalid_input,
  lb_recon_status_source_error,
  lb_recon_status_invalid_argument
} DatafriendWebProtocolReconStatus;
typedef enum {
  lb_recon_kind_summary = 0,
  lb_recon_kind_offer = 1,
  lb_recon_kind_answer = 2
} DatafriendWebProtocolReconKind;
typedef struct DatafriendWebProtocolReconWorkspace {
  DatafriendWebProtocolReconItem own[lb_recon_LEAF_IDS + 1]; // Also holds the 16 cut boundaries while refining.
  DatafriendWebProtocolReconItem remote[lb_recon_LEAF_IDS];
  uint64_t have[lb_recon_LEAF_IDS], need[lb_recon_LEAF_IDS];
  uint64_t summaries[lb_recon_FANOUT];
} DatafriendWebProtocolReconWorkspace;
typedef struct DatafriendWebProtocolReconFrame {
  DatafriendWebProtocolReconRange part;
  DatafriendWebProtocolReconKind type;
  uint64_t fingerprint;
  size_t count;
} DatafriendWebProtocolReconFrame;

static inline size_t datafriend_web_protocol_recon_integer_bytes(uint64_t value) {
  size_t width = 0;
  while (value) {
    ++width;
    value >>= 8;
  }
  return width;
}
// Omit whole ID DatafriendWebProtocolReconBytes shared by every integer in this DatafriendWebProtocolReconRange.
static inline size_t datafriend_web_protocol_recon_suffix_bytes(DatafriendWebProtocolReconRange r) {
  return datafriend_web_protocol_recon_integer_bytes(r.low ^ (r.high ? r.high - 1 : UINT64_MAX));
}
static inline size_t datafriend_web_protocol_recon_frame_size(DatafriendWebProtocolReconRange r, DatafriendWebProtocolReconKind type, size_t count) {
  return 2 + datafriend_web_protocol_recon_integer_bytes(r.low) + datafriend_web_protocol_recon_integer_bytes(r.high) +
         (type == lb_recon_kind_summary
              ? (size_t)lb_recon_FINGERPRINT_BYTES
              : 1 + count * (datafriend_web_protocol_recon_suffix_bytes(r) + lb_recon_FINGERPRINT_BYTES));
}
static inline void datafriend_web_protocol_recon_write_integer(DatafriendWebProtocolReconOutput *out, uint64_t value, size_t width) {
  for (size_t i = width; i != 0; --i)
    out->data[out->size++] = (uint8_t)(value >> (8 * (i - 1)));
}
static inline void datafriend_web_protocol_recon_write_frame(DatafriendWebProtocolReconOutput *out, DatafriendWebProtocolReconRange r, DatafriendWebProtocolReconKind type,
                                        const DatafriendWebProtocolReconItem *items, size_t count,
                                        uint64_t fingerprint) {
  // A first DatafriendWebProtocolReconFrame is always self-contained, so streamed chunks can be joined.
  const bool adjacent = out->previous_high != 0 && r.low == out->previous_high;
  out->data[out->size++] = (uint8_t)(type);
  out->data[out->size++] = (uint8_t)(((adjacent ? 9 : datafriend_web_protocol_recon_integer_bytes(r.low)) << 4) |
                                     datafriend_web_protocol_recon_integer_bytes(r.high));
  if (!adjacent)
    datafriend_web_protocol_recon_write_integer(out, r.low, datafriend_web_protocol_recon_integer_bytes(r.low));
  datafriend_web_protocol_recon_write_integer(out, r.high, datafriend_web_protocol_recon_integer_bytes(r.high));
  out->previous_high = r.high;
  if (type == lb_recon_kind_summary)
    datafriend_web_protocol_recon_write_integer(out, fingerprint, lb_recon_FINGERPRINT_BYTES);
  else {
    out->data[out->size++] = (uint8_t)(count);
    for (size_t i = 0; i < count; ++i) {
      datafriend_web_protocol_recon_write_integer(out, items[i].id, datafriend_web_protocol_recon_suffix_bytes(r));
      datafriend_web_protocol_recon_write_integer(out, items[i].fingerprint, lb_recon_FINGERPRINT_BYTES);
    }
  }
}
static inline bool datafriend_web_protocol_recon_take(DatafriendWebProtocolReconBytes packet, size_t *position, size_t width,
                                 uint64_t *value) {
  if (*position > packet.size || width > packet.size - *position)
    return false;
  *value = 0;
  for (size_t i = 0; i < width; ++i)
    *value = (*value << 8) | packet.data[(*position)++];
  return true;
}
static inline bool datafriend_web_protocol_recon_read_frame(DatafriendWebProtocolReconBytes packet, size_t *position, DatafriendWebProtocolReconFrame *f,
                                       DatafriendWebProtocolReconWorkspace *w, uint64_t previous_high) {
  uint64_t type, widths;
  if (!datafriend_web_protocol_recon_take(packet, position, 1, &type) || type > (uint8_t)(lb_recon_kind_answer) ||
      !datafriend_web_protocol_recon_take(packet, position, 1, &widths))
    return false;
  f->type = (DatafriendWebProtocolReconKind)(type);
  const size_t low_width = widths >> 4, high_width = widths & 15;
  if (low_width > 9 || high_width > 8 || (low_width == 9 && previous_high == 0))
    return false;
  f->part.low = previous_high;
  if ((low_width != 9 && (!datafriend_web_protocol_recon_take(packet, position, low_width, &f->part.low) ||
                          datafriend_web_protocol_recon_integer_bytes(f->part.low) != low_width)) ||
      !datafriend_web_protocol_recon_take(packet, position, high_width, &f->part.high) ||
      datafriend_web_protocol_recon_integer_bytes(f->part.high) != high_width || !datafriend_web_protocol_recon_valid(f->part))
    return false;
  if (f->type == lb_recon_kind_summary)
    return datafriend_web_protocol_recon_take(packet, position, lb_recon_FINGERPRINT_BYTES, &f->fingerprint);
  uint64_t value;
  if (!datafriend_web_protocol_recon_take(packet, position, 1, &value) || value > lb_recon_LEAF_IDS)
    return false;
  f->count = (size_t)(value);
  const size_t suffix = datafriend_web_protocol_recon_suffix_bytes(f->part);
  const uint64_t shared = suffix == 8 ? 0 : f->part.low & (UINT64_MAX << (suffix * 8));
  for (size_t i = 0; i < f->count; ++i) {
    if (!datafriend_web_protocol_recon_take(packet, position, suffix, &value))
      return false;
    w->remote[i].id = shared | value;
    if (!datafriend_web_protocol_recon_take(packet, position, lb_recon_FINGERPRINT_BYTES, &w->remote[i].fingerprint))
      return false;
    if (!datafriend_web_protocol_recon_contains(f->part, w->remote[i].id) ||
        (i != 0 && w->remote[i - 1].id >= w->remote[i].id))
      return false;
  }
  return true;
}
static inline bool datafriend_web_protocol_recon_read_own(DatafriendWebProtocolReconSource src, DatafriendWebProtocolReconRange r, DatafriendWebProtocolReconWorkspace *w,
                                     size_t *count) {
  *count = src.list(src.context, r, w->own, lb_recon_LEAF_IDS + 1);
  if (*count > lb_recon_LEAF_IDS + 1)
    return false;
  for (size_t i = 0; i < *count; ++i)
    if (!datafriend_web_protocol_recon_contains(r, w->own[i].id) || (i != 0 && w->own[i - 1].id >= w->own[i].id))
      return false;
  return true;
}
static inline bool datafriend_web_protocol_recon_initialize_output(DatafriendWebProtocolReconOutput *out) {
  out->size = 0;
  out->previous_high = 0;
  if (out->data == NULL || out->capacity < sizeof(lb_recon_MAGIC))
    return false;
  memcpy(out->data, lb_recon_MAGIC, sizeof(lb_recon_MAGIC));
  out->size = sizeof(lb_recon_MAGIC);
  return true;
}
static inline bool datafriend_web_protocol_recon_room(const DatafriendWebProtocolReconOutput *out, size_t needed) {
  return needed <= out->capacity - out->size;
}

// Partition by accumulated record count. Each group has n/16 records, with one
// extra in the first n%16 groups. Rank selection supplies actual ID boundaries.
// Keep the parent's full extent, including gaps containing only the peer's IDs.
static inline DatafriendWebProtocolReconStatus datafriend_web_protocol_recon_refine(DatafriendWebProtocolReconSource src, DatafriendWebProtocolReconRange parent,
                                              uint64_t count, DatafriendWebProtocolReconWorkspace *w,
                                              DatafriendWebProtocolReconOutput *out) {
  if (count <= lb_recon_LEAF_IDS)
    return lb_recon_status_source_error;
  DatafriendWebProtocolReconSummary before = CT_ZERO;
  if (parent.low && !src.summarize(src.context, (DatafriendWebProtocolReconRange){0, parent.low}, &before))
    return lb_recon_status_source_error;
  if (count > UINT64_MAX - before.count)
    return lb_recon_status_source_error;
  uint64_t rank = before.count, low = parent.low;
  const uint64_t per_group = count / lb_recon_FANOUT, extra = count % lb_recon_FANOUT;
  size_t needed = 0;
  for (size_t i = 0; i < lb_recon_FANOUT; ++i) {
    rank += per_group + (i < extra);
    uint64_t high = parent.high;
    if (i + 1 != lb_recon_FANOUT &&
        (!src.select(src.context, rank, &high) || high <= low || !datafriend_web_protocol_recon_contains(parent, high)))
      return lb_recon_status_source_error;
    w->own[i].id = high;
    needed += datafriend_web_protocol_recon_frame_size((DatafriendWebProtocolReconRange){low, high}, lb_recon_kind_summary, 0);
    low = high;
  }
  if (!datafriend_web_protocol_recon_room(out, needed))
    return lb_recon_status_output_full;
  low = parent.low;
  for (size_t i = 0; i < lb_recon_FANOUT; ++i) {
    DatafriendWebProtocolReconSummary child;
    if (!src.summarize(src.context, (DatafriendWebProtocolReconRange){low, w->own[i].id}, &child) ||
        child.count != per_group + (i < extra))
      return lb_recon_status_source_error;
    w->summaries[i] = child.fingerprint;
    low = w->own[i].id;
  }
  low = parent.low;
  for (size_t i = 0; i < lb_recon_FANOUT; ++i) {
    datafriend_web_protocol_recon_write_frame(out, (DatafriendWebProtocolReconRange){low, w->own[i].id}, lb_recon_kind_summary, NULL, 0,
                         w->summaries[i]);
    low = w->own[i].id;
  }
  return lb_recon_status_complete;
}
// Preserve the small opening: one whole-namespace XOR for larger sets. The
// count accumulator avoids probing IDs until explicit enumeration is needed.
static inline DatafriendWebProtocolReconStatus datafriend_web_protocol_recon_begin(DatafriendWebProtocolReconSource src, DatafriendWebProtocolReconWorkspace *w,
                                             DatafriendWebProtocolReconOutput *out) {
  if (out)
    out->size = 0;
  if (!src.list || !src.summarize || !src.select || !w || !out)
    return lb_recon_status_invalid_argument;
  if (!datafriend_web_protocol_recon_initialize_output(out))
    return lb_recon_status_output_full;
  DatafriendWebProtocolReconSummary root;
  if (!src.summarize(src.context, (DatafriendWebProtocolReconRange)CT_ZERO, &root))
    return lb_recon_status_source_error;
  if (root.count <= lb_recon_LEAF_IDS) {
    if (!datafriend_web_protocol_recon_room(out, datafriend_web_protocol_recon_frame_size((DatafriendWebProtocolReconRange)CT_ZERO, lb_recon_kind_offer,
                                                (size_t)(root.count))))
      return lb_recon_status_output_full;
    size_t count;
    if (!datafriend_web_protocol_recon_read_own(src, (DatafriendWebProtocolReconRange)CT_ZERO, w, &count) || count != root.count)
      return lb_recon_status_source_error;
    datafriend_web_protocol_recon_write_frame(out, (DatafriendWebProtocolReconRange)CT_ZERO, lb_recon_kind_offer, w->own, count, 0);
  } else {
    if (!datafriend_web_protocol_recon_room(out, datafriend_web_protocol_recon_frame_size((DatafriendWebProtocolReconRange)CT_ZERO, lb_recon_kind_summary, 0)))
      return lb_recon_status_output_full;
    datafriend_web_protocol_recon_write_frame(out, (DatafriendWebProtocolReconRange)CT_ZERO, lb_recon_kind_summary, NULL, 0,
                         root.fingerprint);
  }
  return lb_recon_status_complete;
}

// Output/difference counts reset each call. *_full and more are resumable:
// drain results and retain the packet/DatafriendWebProtocolReconCursor. Only the initiator gets have/need.
// A visit handles one DatafriendWebProtocolReconSummary (up to 16 child summaries) or at most 32 local IDs.
// Input must not overlap DatafriendWebProtocolReconOutput, DatafriendWebProtocolReconDifferences, or DatafriendWebProtocolReconWorkspace. Finish a
// direction only once every input chunk is consumed and no response frames remain.
static inline DatafriendWebProtocolReconStatus datafriend_web_protocol_recon_receive(DatafriendWebProtocolReconSource src, DatafriendWebProtocolReconRole side,
                                               DatafriendWebProtocolReconBytes packet, DatafriendWebProtocolReconCursor *at,
                                               DatafriendWebProtocolReconWorkspace *w, DatafriendWebProtocolReconOutput *out,
                                               DatafriendWebProtocolReconDifferences *diff, size_t work_budget) {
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
  if (!datafriend_web_protocol_recon_initialize_output(out))
    return lb_recon_status_output_full;
  if (at->offset == 0)
    at->offset = sizeof(lb_recon_MAGIC);
  size_t visits = 0;
  while (at->offset != packet.size && visits < work_budget) {
    size_t end = at->offset;
    DatafriendWebProtocolReconFrame incoming = CT_ZERO;
    if (!datafriend_web_protocol_recon_read_frame(packet, &end, &incoming, w, at->previous_high))
      return lb_recon_status_invalid_input;
    if (incoming.type == lb_recon_kind_summary) {
      if (at->traversing)
        return lb_recon_status_invalid_input;
      ++visits;
      DatafriendWebProtocolReconSummary own;
      if (!src.summarize(src.context, incoming.part, &own))
        return lb_recon_status_source_error;
      if (incoming.fingerprint != own.fingerprint) {
        if (own.count > lb_recon_LEAF_IDS) {
          const DatafriendWebProtocolReconStatus refined = datafriend_web_protocol_recon_refine(src, incoming.part, own.count, w, out);
          if (refined != lb_recon_status_complete)
            return refined;
        } else {
          if (!datafriend_web_protocol_recon_room(out, datafriend_web_protocol_recon_frame_size(incoming.part, lb_recon_kind_offer,
                                                      (size_t)(own.count))))
            return lb_recon_status_output_full;
          size_t count;
          if (!datafriend_web_protocol_recon_read_own(src, incoming.part, w, &count) || count != own.count)
            return lb_recon_status_source_error;
          datafriend_web_protocol_recon_write_frame(out, incoming.part, lb_recon_kind_offer, w->own, count, 0);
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
    if (!datafriend_web_protocol_recon_valid(at->working) || at->working.high != incoming.part.high ||
        !datafriend_web_protocol_recon_contains(incoming.part, at->working.low))
      return lb_recon_status_invalid_input;
    while (visits < work_budget) {
      ++visits;
      size_t own_count;
      if (!datafriend_web_protocol_recon_read_own(src, at->working, w, &own_count))
        return lb_recon_status_source_error;
      DatafriendWebProtocolReconRange chunk = at->working;
      const bool remaining = own_count > lb_recon_LEAF_IDS;
      if (remaining) {
        chunk.high = w->own[lb_recon_LEAF_IDS].id;
        own_count = lb_recon_LEAF_IDS;
      }
      if (side == lb_recon_role_responder) {
        if (!datafriend_web_protocol_recon_room(out, datafriend_web_protocol_recon_frame_size(chunk, lb_recon_kind_answer, own_count)))
          return lb_recon_status_output_full;
        datafriend_web_protocol_recon_write_frame(out, chunk, lb_recon_kind_answer, w->own, own_count, 0);
      } else {
        size_t first = 0;
        while (first < incoming.count && w->remote[first].id < chunk.low)
          ++first;
        size_t count = 0;
        while (first + count < incoming.count &&
               datafriend_web_protocol_recon_contains(chunk, w->remote[first + count].id))
          ++count;
        const DatafriendWebProtocolReconItem *remote = w->remote + first;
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
          memcpy(diff->have + diff->have_count, w->have, have * sizeof(uint64_t));
        if (need)
          memcpy(diff->need + diff->need_count, w->need, need * sizeof(uint64_t));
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

typedef char DatafriendWebProtocolReconLayoutCheck[(sizeof(DatafriendWebProtocolReconItem)==16 && sizeof(DatafriendWebProtocolReconWorkspace)==1680)?1:-1];
#ifdef __cplusplus
#include "datafriend_web_protocol_cpp_reconcile.h"
#endif
#endif
