#include "datafriend_web_namespace.h"
#include "datafriend_web_core.h"
#include "datafriend_web_protocol_reconcile.h"
struct DatafriendWebSnapshot {
  MDB_txn *tx;
  MDB_dbi db;
  uint64_t revision;
  ContainersMap have, need, incoming;
  ContainersPair *outgoing, *fetching;
  size_t outgoing_count, fetching_count, push_offset, fetch_offset;
  bool complete, prepared;
};
static void datafriend_web_snapshot_free(DatafriendWebSnapshot *s) {
  if (!s)
    return;
  if (s->tx)
    mdb_txn_abort(s->tx);
  containers_map_free(&s->have);
  containers_map_free(&s->need);
  datafriend_web_boxes_free(&s->incoming);
  free(s->outgoing);
  free(s->fetching);
  free(s);
}
void datafriend_web_sync_cancel(DatafriendWebDatabase *s) {
  datafriend_web_snapshot_free(s->snapshot);
  s->snapshot = NULL;
}
static DatafriendWebSnapshot *datafriend_web_snapshot_new(DatafriendWebDatabase *ns) {
  DatafriendWebSnapshot *s = DATAFRIEND_WEB_CALLOC(1, sizeof(*s));
  if (!datafriend_web_memory(ns, s != NULL))
    return NULL;
  s->db = ns->db;
  s->revision = ns->revision;
  if (!datafriend_web_check(ns, mdb_txn_begin(ns->env, NULL, MDB_RDONLY, &s->tx))) {
    free(s);
    return NULL;
  }
  return s;
}
static bool datafriend_web_summary(void *ctx, DatafriendWebProtocolReconRange part, DatafriendWebProtocolReconSummary *out) {
  DatafriendWebSnapshot *s = ctx;
  uint8_t lo[8], hi[8];
  datafriend_web_store64(lo, part.low);
  datafriend_web_store64(hi, part.high);
  MDB_val low = {8, lo}, high = {8, hi};
  MDB_agg a = {0};
  if (mdb_agg_range(s->tx, s->db, &low, NULL, part.high ? &high : NULL, NULL, MDB_RANGE_LOWER_INCL,
                    &a))
    return false;
  out->count = a.mv_agg_entries;
  out->fingerprint = datafriend_web_integer(datafriend_web_span(a.mv_agg_hashes, 8));
  return true;
}
static bool datafriend_web_select_id(void *ctx, uint64_t rank, uint64_t *out) {
  DatafriendWebSnapshot *s = ctx;
  MDB_val k = {0}, v = {0};
  if (mdb_agg_select(s->tx, s->db, MDB_AGG_WEIGHT_ENTRIES, rank, &k, &v, NULL) || k.mv_size != 8)
    return false;
  *out = datafriend_web_integer(datafriend_web_span(k.mv_data, 8));
  return true;
}
static size_t datafriend_web_list(void *ctx, DatafriendWebProtocolReconRange part, DatafriendWebProtocolReconItem *out, size_t capacity) {
  DatafriendWebSnapshot *s = ctx;
  MDB_cursor *c = NULL;
  if (mdb_cursor_open(s->tx, s->db, &c))
    return SIZE_MAX;
  uint8_t key[8];
  datafriend_web_store64(key, part.low);
  MDB_val k = {8, key}, v = {0};
  int rc = mdb_cursor_get(c, &k, &v, MDB_SET_RANGE);
  size_t n = 0;
  while (!rc && n < capacity) {
    if (k.mv_size != 8 || v.mv_size < 8) {
      n = SIZE_MAX;
      break;
    }
    uint64_t id = datafriend_web_integer(datafriend_web_span(k.mv_data, 8));
    if (part.high && id >= part.high)
      break;
    out[n++] = (DatafriendWebProtocolReconItem){id, datafriend_web_integer(datafriend_web_span(v.mv_data, 8))};
    rc = mdb_cursor_get(c, &k, &v, MDB_NEXT);
  }
  mdb_cursor_close(c);
  return rc && rc != MDB_NOTFOUND ? SIZE_MAX : n;
}
static DatafriendWebProtocolReconSource datafriend_web_source(DatafriendWebSnapshot *s) {
  DatafriendWebProtocolReconSource src = {s, datafriend_web_summary, datafriend_web_select_id, datafriend_web_list};
  return src;
}
static bool datafriend_web_record(DatafriendWebDatabase *ns, DatafriendWebSnapshot *s, uint64_t id, DatafriendWebBytes *out) {
  uint8_t bytes[8];
  datafriend_web_store64(bytes, id);
  MDB_val k = {8, bytes}, v = {0};
  if (!datafriend_web_check(ns, mdb_get(s->tx, s->db, &k, &v)))
    return false;
  *out = datafriend_web_span(v.mv_data, v.mv_size);
  return true;
}
static bool datafriend_web_begin(DatafriendWebDatabase *ns, DatafriendWebSnapshot *s, DatafriendWebWriter *reply) {
  DatafriendWebProtocolReconWorkspace work = {0};
  uint8_t buffer[4096];
  DatafriendWebProtocolReconOutput out = {buffer, sizeof(buffer), 0, 0};
  if (datafriend_web_protocol_recon_begin(datafriend_web_source(s), &work, &out) != lb_recon_status_complete)
    return datafriend_web_fail(ns, "reconciliation source failure");
  datafriend_web_append(reply, buffer, out.size);
  return datafriend_web_memory(ns, !reply->failed);
}
static bool datafriend_web_receive(DatafriendWebDatabase *ns, DatafriendWebSnapshot *s, DatafriendWebBytes packet, DatafriendWebWriter *reply) {
  DatafriendWebProtocolReconWorkspace work = {0};
  DatafriendWebProtocolReconCursor cursor = {0};
  uint8_t buffer[4096];
  uint64_t have[32], need[32];
  DatafriendWebProtocolReconDifferences diff = {have, 32, 0, need, 32, 0};
  DatafriendWebProtocolReconOutput out = {buffer, sizeof(buffer), 0, 0};
  datafriend_web_append(reply, "LBR\3", 4);
  for (size_t turns = 0;; ++turns) {
    if (turns > 1000000)
      return datafriend_web_fail(ns, "reconciliation work limit");
    DatafriendWebProtocolReconBytes input = {packet.data, packet.size};
    DatafriendWebProtocolReconStatus status = datafriend_web_protocol_recon_receive(datafriend_web_source(s), lb_recon_role_initiator, input, &cursor,
                                              &work, &out, &diff, 64);
    if (status != lb_recon_status_complete && status != lb_recon_status_more &&
        status != lb_recon_status_output_full && status != lb_recon_status_differences_full)
      return datafriend_web_fail(ns, "invalid reconciliation packet or source");
    if (out.size > 4)
      datafriend_web_append(reply, buffer + 4, out.size - 4);
    for (size_t i = 0; i < diff.have_count; ++i)
      if (!datafriend_web_memory(ns, containers_map_put(&s->have, have[i], 0)))
        return false;
    for (size_t i = 0; i < diff.need_count; ++i)
      if (!datafriend_web_memory(ns, containers_map_put(&s->need, need[i], 0)))
        return false;
    if (!datafriend_web_memory(ns, !reply->failed))
      return false;
    if (reply->size > 8 * 1024 * 1024 - 2048 || s->have.size > 1000000 || s->need.size > 1000000)
      return datafriend_web_fail(ns, "reconciliation result limit");
    if (status == lb_recon_status_complete)
      return true;
  }
}
static bool datafriend_web_prepare(DatafriendWebDatabase *ns, DatafriendWebSnapshot *s) {
  ContainersMap ids = {0};
  bool ok = false;
  for (size_t i = 0; i < s->have.size; ++i)
    if (!datafriend_web_memory(ns, containers_map_put(&ids, s->have.items[i].key, 0)))
      goto done;
  for (size_t i = 0; i < s->need.size; ++i)
    if (!datafriend_web_memory(ns, containers_map_put(&ids, s->need.items[i].key, 0)))
      goto done;
  ContainersPair *fetching = DATAFRIEND_WEB_MALLOC((s->need.size ? s->need.size : 1) * sizeof(*fetching));
  if (!datafriend_web_memory(ns, fetching != NULL))
    goto done;
  if (s->need.size)
    memcpy(fetching, s->need.items, s->need.size * sizeof(*fetching));
  qsort(fetching, s->need.size, sizeof(*fetching), containers_key_compare);
  if (ids.size > 1)
    qsort(ids.items, ids.size, sizeof(*ids.items), containers_key_compare);
  s->outgoing = ids.items;
  s->outgoing_count = ids.size;
  ids.items = NULL;
  s->fetching = fetching;
  s->fetching_count = s->need.size;
  s->prepared = true;
  ok = true;
done:
  containers_map_free(&ids);
  return ok;
}
bool datafriend_web_sync(DatafriendWebDatabase *ns, unsigned op, DatafriendWebBytes packet, DatafriendWebWriter *w) {
  if (op == 4) {
    datafriend_web_sync_cancel(ns);
    return true;
  }
  if (!datafriend_web_healthy(ns))
    return false;
  if (op == 0 || op == 5) {
    datafriend_web_sync_cancel(ns);
    ns->snapshot = datafriend_web_snapshot_new(ns);
    if (!ns->snapshot)
      return false;
    if (op == 0)
      return datafriend_web_begin(ns, ns->snapshot, w);
    op = 1;
  }
  DatafriendWebSnapshot *s = ns->snapshot;
  if (!s)
    return datafriend_web_fail(ns, "no active sync");
  if (op == 1) {
    if (s->complete)
      return datafriend_web_fail(ns, "sync already complete");
    if (!datafriend_web_receive(ns, s, packet, w))
      return false;
    s->complete = w->size == 4;
    return true;
  }
  if (!s->complete)
    return datafriend_web_fail(ns, "sync is not complete");
  if (!s->prepared && !datafriend_web_prepare(ns, s))
    return false;
  if (op == 2) {
    uint32_t count = 0;
    datafriend_web_u32(w, 0);
    while (s->push_offset < s->outgoing_count && w->size - 4 < 256 * 1024) {
      uint64_t id = s->outgoing[s->push_offset++].key;
      bool present = containers_map_get(&s->have, id) != NULL;
      ++count;
      datafriend_web_u64(w, id);
      datafriend_web_u8(w, present);
      if (present) {
        DatafriendWebBytes b;
        if (!datafriend_web_record(ns, s, id, &b))
          return false;
        datafriend_web_blob(w, b);
      }
    }
    if (!datafriend_web_memory(ns, !w->failed))
      return false;
    for (unsigned i = 0; i < 4; ++i)
      w->data[i] = (uint8_t)(count >> (24 - 8 * i));
  } else if (op == 3) {
    size_t count = s->fetching_count - s->fetch_offset;
    if (count > 64)
      count = 64;
    datafriend_web_u8(w, s->fetch_offset + count == s->fetching_count);
    datafriend_web_u32(w, (uint32_t)count);
    for (size_t i = 0; i < count; ++i)
      datafriend_web_u64(w, s->fetching[s->fetch_offset++].key);
  } else
    return datafriend_web_fail(ns, "unknown sync operation");
  if (w->size > 8 * 1024 * 1024 - 2048)
    return datafriend_web_fail(ns, "sync transfer exceeds frame limit");
  return datafriend_web_memory(ns, !w->failed);
}
bool datafriend_web_sync_apply(DatafriendWebDatabase *ns, DatafriendWebBytes packet, DatafriendWebWriter *out) {
  DatafriendWebSnapshot *s = ns->snapshot;
  if (!s || !s->complete)
    return datafriend_web_fail(ns, "no completed sync");
  if (s->revision != ns->revision)
    return datafriend_web_fail(ns, "local data changed during pull; retry");
  DatafriendWebReader r = {packet, false};
  uint32_t n = datafriend_web_count(&r, 12);
  ContainersMap batch = {0};
  bool ok = false;
  for (uint32_t i = 0; i < n; ++i) {
    uint64_t id = datafriend_web_read64(&r);
    DatafriendWebBytes record_bytes = datafriend_web_read_blob(&r), value;
    if (r.failed || !containers_map_get(&s->need, id) || containers_map_get(&s->incoming, id) || containers_map_get(&batch, id)) {
      datafriend_web_fail(ns, "unexpected or duplicate transferred fact");
      goto done;
    }
    if (!datafriend_web_fact_decode(ns, id, record_bytes, &value))
      goto done;
    DatafriendWebBox *box = datafriend_web_box_new(value);
    if (!datafriend_web_memory(ns, box != NULL))
      goto done;
    if (!containers_map_put(&batch, id, (uintptr_t)box)) {
      datafriend_web_release(box);
      datafriend_web_fail(ns, "out of memory");
      goto done;
    }
  }
  if (!datafriend_web_end(&r)) {
    datafriend_web_fail(ns, "invalid transfer packet");
    goto done;
  }
  if (!datafriend_web_memory(ns, containers_map_reserve(&s->incoming, s->incoming.size + batch.size)))
    goto done;
  for (size_t i = 0; i < batch.size; ++i)
    containers_map_put(&s->incoming, batch.items[i].key, batch.items[i].value);
  containers_map_clear(&batch);
  if (s->incoming.size != s->need.size) {
    if (!n) {
      datafriend_web_fail(ns, "incomplete fact transfer");
      goto done;
    }
    datafriend_web_u32(out, 0);
    ok = datafriend_web_memory(ns, !out->failed);
    goto done;
  }
  for (size_t i = 0; i < s->have.size; ++i) {
    uint64_t id = s->have.items[i].key;
    if (!containers_map_get(&s->need, id) && !datafriend_web_memory(ns, containers_map_put(&s->incoming, id, 0)))
      goto done;
  }
  /* Values moved into incoming above; release the empty staging table before
   * taking ownership of the complete transfer. */
  containers_map_free(&batch);
  batch = s->incoming;
  memset(&s->incoming, 0, sizeof(s->incoming));
  datafriend_web_sync_cancel(ns);
  ok = datafriend_web_commit(ns, &batch, NULL, out, NULL);
done:
  datafriend_web_boxes_free(&batch);
  return ok;
}
void datafriend_web_track(void *handle) {
  DatafriendWebDatabase *s = handle;
  s->tracking = true;
  containers_map_clear(&s->journal);
  s->journal_floor = s->revision;
}
bool datafriend_web_sync_delta(DatafriendWebDatabase *ns, uint64_t after, DatafriendWebWriter *out, bool *available) {
  *available = false;
  if (!datafriend_web_healthy(ns))
    return false;
  if (!ns->tracking || after < ns->journal_floor || after > ns->revision)
    return true;
  DatafriendWebSnapshot *s = datafriend_web_snapshot_new(ns);
  if (!s)
    return false;
  bool ok = false;
  uint64_t fingerprint;
  if (!datafriend_web_fingerprint(ns, s->tx, &fingerprint))
    goto done;
  datafriend_web_u64(out, fingerprint);
  datafriend_web_u32(out, 0);
  uint32_t count = 0;
  for (size_t i = 0; i < ns->journal.size; ++i) {
    ContainersPair p = ns->journal.items[i];
    if (p.value <= after)
      continue;
    DatafriendWebBox *v = datafriend_web_current(ns, p.key);
    ++count;
    datafriend_web_u64(out, p.key);
    datafriend_web_u8(out, v != NULL);
    if (v) {
      DatafriendWebBytes b;
      if (!datafriend_web_record(ns, s, p.key, &b))
        goto done;
      datafriend_web_blob(out, b);
    }
    if (out->size - 12 > 256 * 1024) {
      out->size = 0;
      ok = true;
      goto done;
    }
  }
  if (!datafriend_web_memory(ns, !out->failed))
    goto done;
  for (unsigned i = 0; i < 4; ++i)
    out->data[8 + i] = (uint8_t)(count >> (24 - 8 * i));
  datafriend_web_sync_cancel(ns);
  ns->snapshot = s;
  s = NULL;
  *available = true;
  ok = true;
done:
  datafriend_web_snapshot_free(s);
  return ok;
}
bool datafriend_web_sync_apply_delta(DatafriendWebDatabase *ns, DatafriendWebBytes packet, DatafriendWebWriter *out, bool *mismatch) {
  DatafriendWebReader r = {packet, false};
  uint64_t expected = datafriend_web_read64(&r);
  uint32_t n = datafriend_web_count(&r, 9);
  ContainersMap changes = {0};
  bool ok = false;
  for (uint32_t i = 0; i < n; ++i) {
    uint64_t id = datafriend_web_read64(&r);
    unsigned present = datafriend_web_read8(&r);
    DatafriendWebBytes value = {0};
    if (present) {
      DatafriendWebBytes b = datafriend_web_read_blob(&r);
      if (!datafriend_web_fact_decode(ns, id, b, &value))
        goto done;
    }
    if (r.failed || present > 1 || containers_map_get(&changes, id)) {
      datafriend_web_fail(ns, "invalid or duplicate delta key");
      goto done;
    }
    DatafriendWebBox *box = present ? datafriend_web_box_new(value) : NULL;
    if (present && !datafriend_web_memory(ns, box != NULL))
      goto done;
    if (!containers_map_put(&changes, id, (uintptr_t)box)) {
      datafriend_web_release(box);
      datafriend_web_fail(ns, "out of memory");
      goto done;
    }
  }
  if (!datafriend_web_end(&r)) {
    datafriend_web_fail(ns, "invalid delta packet");
    goto done;
  }
  datafriend_web_sync_cancel(ns);
  ok = datafriend_web_commit(ns, &changes, &expected, out, mismatch);
done:
  datafriend_web_boxes_free(&changes);
  return ok;
}
int datafriend_web_delta(void *handle, uint64_t after, DatafriendWebBuffer *out) {
  DatafriendWebDatabase *s = handle;
  *out = (DatafriendWebBuffer){0};
  DatafriendWebWriter w = {0};
  bool available = false;
  if (!s || !datafriend_web_sync_delta(s, after, &w, &available)) {
    datafriend_web_writer_free(&w);
    datafriend_web_error(out, s ? s->error : "closed engine");
    return 1;
  }
  if (!available) {
    datafriend_web_writer_free(&w);
    return 2;
  }
  return datafriend_web_reply(&w, out);
}
int datafriend_web_apply_delta(void *handle, const uint8_t *bytes, size_t size, DatafriendWebBuffer *out) {
  DatafriendWebDatabase *s = handle;
  *out = (DatafriendWebBuffer){0};
  DatafriendWebWriter w = {0};
  bool mismatch = false;
  if (!s || (!bytes && size) || !datafriend_web_sync_apply_delta(s, datafriend_web_span(bytes, size), &w, &mismatch)) {
    datafriend_web_writer_free(&w);
    datafriend_web_error(out, s && s->error ? s->error : "invalid delta");
    if (s) datafriend_web_notify_reset(s);
    return 1;
  }
  if (mismatch) {
    datafriend_web_writer_free(&w);
    return 2;
  }
  datafriend_web_notify(s, datafriend_web_written(&w));
  return datafriend_web_reply(&w, out);
}
