#include "datafriend_namespace.h"
#include "datafriend_core.h"
#include "littlebear_reconcile.h"
struct DatafriendSnapshot {
  MDB_txn *tx;
  MDB_dbi db;
  uint32_t namespace_id;
  uint64_t revision, base;
  DatafriendRecords have, need, incoming;
  DatafriendRecord *outgoing, *fetching;
  size_t outgoing_count, fetching_count, push_offset, fetch_offset;
  bool complete, prepared, base_known;
};
static void datafriend_release_records(DatafriendRecords *records) {
  for (size_t i = 0; i < records->size; ++i)
    datafriend_release((DatafriendBox *)records->items[i].value);
  datafriend_records_free(records);
}
static void datafriend_snapshot_free(DatafriendSnapshot *s) {
  if (!s)
    return;
  if (s->tx)
    mdb_txn_abort(s->tx);
  datafriend_records_free(&s->have);
  datafriend_records_free(&s->need);
  datafriend_release_records(&s->incoming);
  free(s->outgoing);
  free(s->fetching);
  free(s);
}
void datafriend_sync_cancel(DatafriendDatabase *s) {
  datafriend_snapshot_free(s->snapshot);
  s->snapshot = NULL;
}
static DatafriendSnapshot *datafriend_snapshot_new(DatafriendDatabase *ns) {
  DatafriendSnapshot *s = DATAFRIEND_CALLOC(1, sizeof(*s));
  if (!datafriend_memory(ns, s != NULL))
    return NULL;
  s->db = ns->db;
  s->namespace_id = ns->namespace_id;
  s->revision = ns->revision;
  if (!datafriend_check(ns, mdb_txn_begin(ns->env, NULL, MDB_RDONLY, &s->tx))) {
    free(s);
    return NULL;
  }
  return s;
}
static bool datafriend_summary(void *ctx, LittlebearReconRange part, LittlebearReconSummary *out) {
  DatafriendSnapshot *s = ctx;
  MDB_agg a = {0};
  if (datafriend_disk_range(s->tx, s->db, s->namespace_id, part.low, part.high, &a))
    return false;
  out->count = a.mv_agg_entries;
  out->fingerprint = datafriend_integer(datafriend_span(a.mv_agg_hashes, 8));
  return true;
}
static bool datafriend_select_id(void *ctx, uint64_t rank, LittlebearRecordId *out) {
  DatafriendSnapshot *s = ctx;
  /* Only reconciliation needs ranks. Calculate the offset in this snapshot
   * once, on the first selection, so delta sync needs no extra tree walk. */
  if (s->namespace_id && !s->base_known) {
    uint8_t bytes[DF_DISK_KEY_MAX];
    MDB_val first = datafriend_disk_key(s->namespace_id, 0, bytes);
    MDB_agg before = {0};
    if (mdb_agg_prefix(s->tx, s->db, &first, NULL, 0, &before))
      return false;
    s->base = before.mv_agg_entries;
    s->base_known = true;
  }
  MDB_val k = {0}, v = {0};
  return rank <= UINT64_MAX - s->base &&
         !mdb_agg_select(s->tx, s->db, MDB_AGG_WEIGHT_ENTRIES, s->base + rank, &k, &v, NULL) &&
         !datafriend_disk_read(s->namespace_id, k, out);
}
static size_t datafriend_list(void *ctx, LittlebearReconRange part, LittlebearReconItem *out, size_t capacity) {
  DatafriendSnapshot *s = ctx;
  MDB_cursor *c = NULL;
  if (mdb_cursor_open(s->tx, s->db, &c))
    return SIZE_MAX;
  LittlebearRecordId id = part.low;
  MDB_val v;
  size_t n = 0;
  int rc = 0;
  for (MDB_cursor_op op = MDB_SET_RANGE; n < capacity; op = MDB_NEXT) {
    rc = datafriend_disk_next(c, s->namespace_id, op, &id, &v);
    if (rc || (part.high && id >= part.high))
      break;
    if (v.mv_size < 8) {
      n = SIZE_MAX;
      break;
    }
    out[n++] = (LittlebearReconItem){id, datafriend_integer(datafriend_span(v.mv_data, 8))};
  }
  mdb_cursor_close(c);
  return rc && rc != MDB_NOTFOUND ? SIZE_MAX : n;
}
static LittlebearReconSource datafriend_source(DatafriendSnapshot *s) {
  LittlebearReconSource src = {s, datafriend_summary, datafriend_select_id, datafriend_list};
  return src;
}
static bool datafriend_record(DatafriendDatabase *ns, DatafriendSnapshot *s, LittlebearRecordId id, DatafriendBytes *out, bool *found) {
  uint8_t bytes[DF_DISK_KEY_MAX];
  MDB_val k = datafriend_disk_key(s->namespace_id, id, bytes), v = {0};
  int rc = mdb_get(s->tx, s->db, &k, &v);
  if (found) {
    *found = rc == 0;
    if (rc == MDB_NOTFOUND) return true;
  }
  if (!datafriend_check(ns, rc)) return false;
  *out = datafriend_span(v.mv_data, v.mv_size);
  return true;
}
static bool datafriend_begin(DatafriendDatabase *ns, DatafriendSnapshot *s, DatafriendWriter *reply) {
  LittlebearReconWorkspace work = {0};
  uint8_t buffer[4096];
  LittlebearReconOutput out = {buffer, sizeof(buffer), 0, 0};
  if (littlebear_recon_begin(datafriend_source(s), &work, &out) != lb_recon_status_complete)
    return datafriend_fail(ns, "reconciliation source failure");
  datafriend_append(reply, buffer, out.size);
  return datafriend_memory(ns, !reply->failed);
}
static bool datafriend_receive(DatafriendDatabase *ns, DatafriendSnapshot *s, DatafriendBytes packet, DatafriendWriter *reply) {
  LittlebearReconWorkspace work = {0};
  LittlebearReconCursor cursor = {0};
  uint8_t buffer[4096];
  LittlebearRecordId have[32], need[32];
  LittlebearReconDifferences diff = {have, 32, 0, need, 32, 0};
  LittlebearReconOutput out = {buffer, sizeof(buffer), 0, 0};
  datafriend_append(reply, lb_recon_MAGIC, sizeof(lb_recon_MAGIC));
  for (size_t turns = 0;; ++turns) {
    if (turns > 1000000)
      return datafriend_fail(ns, "reconciliation work limit");
    LittlebearReconBytes input = {packet.data, packet.size};
    LittlebearReconStatus status = littlebear_recon_receive(datafriend_source(s), lb_recon_role_initiator, input, &cursor,
                                              &work, &out, &diff, 64);
    if (status != lb_recon_status_complete && status != lb_recon_status_more &&
        status != lb_recon_status_output_full && status != lb_recon_status_differences_full)
      return datafriend_fail(ns, "invalid reconciliation packet or source");
    if (out.size > 4)
      datafriend_append(reply, buffer + 4, out.size - 4);
    for (size_t i = 0; i < diff.have_count; ++i)
      if (!datafriend_memory(ns, datafriend_records_put(&s->have, have[i], 0)))
        return false;
    for (size_t i = 0; i < diff.need_count; ++i) {
      // A remote-only key may be an old publication that has since become
      // private. A push must delete it. Check distribution before fetching.
      if (!datafriend_memory(ns, datafriend_records_put(&s->need, need[i], 0))) return false;
    }
    if (!datafriend_memory(ns, !reply->failed))
      return false;
    if (reply->size > 8 * 1024 * 1024 - 2048 || s->have.size > 1000000 || s->need.size > 1000000)
      return datafriend_fail(ns, "reconciliation result limit");
    if (status == lb_recon_status_complete)
      return true;
  }
}
static bool datafriend_prepare(DatafriendDatabase *ns, DatafriendSnapshot *s) {
  DatafriendRecords ids = {0};
  bool ok = false;
  for (size_t i = 0; i < s->have.size; ++i)
    if (!datafriend_memory(ns, datafriend_records_put(&ids, s->have.items[i].key, 0)))
      goto done;
  for (size_t i = 0; i < s->need.size; ++i)
    if (!datafriend_memory(ns, datafriend_records_put(&ids, s->need.items[i].key, 0)))
      goto done;
  DatafriendRecord *fetching = DATAFRIEND_MALLOC((s->need.size ? s->need.size : 1) * sizeof(*fetching));
  if (!datafriend_memory(ns, fetching != NULL))
    goto done;
  if (s->need.size)
    memcpy(fetching, s->need.items, s->need.size * sizeof(*fetching));
  qsort(fetching, s->need.size, sizeof(*fetching), datafriend_record_compare);
  if (ids.size > 1)
    qsort(ids.items, ids.size, sizeof(*ids.items), datafriend_record_compare);
  s->outgoing = ids.items;
  s->outgoing_count = ids.size;
  ids.items = NULL;
  s->fetching = fetching;
  s->fetching_count = s->need.size;
  s->prepared = true;
  ok = true;
done:
  datafriend_records_free(&ids);
  return ok;
}
bool datafriend_sync(DatafriendDatabase *ns, unsigned op, DatafriendBytes packet, DatafriendWriter *w) {
  if (op == 4) {
    datafriend_sync_cancel(ns);
    return true;
  }
  if (!datafriend_healthy(ns))
    return false;
  if (op == 0 || op == 5) {
    datafriend_sync_cancel(ns);
    ns->snapshot = datafriend_snapshot_new(ns);
    if (!ns->snapshot)
      return false;
    if (op == 0)
      return datafriend_begin(ns, ns->snapshot, w);
    op = 1;
  }
  DatafriendSnapshot *s = ns->snapshot;
  if (!s)
    return datafriend_fail(ns, "no active sync");
  if (op == 1) {
    if (s->complete)
      return datafriend_fail(ns, "sync already complete");
    if (!datafriend_receive(ns, s, packet, w))
      return false;
    s->complete = w->size == 4;
    return true;
  }
  if (!s->complete)
    return datafriend_fail(ns, "sync is not complete");
  if (!s->prepared && !datafriend_prepare(ns, s))
    return false;
  if (op == 2) {
    uint32_t count = 0;
    datafriend_u32(w, 0);
    while (s->push_offset < s->outgoing_count && w->size - 4 < 256 * 1024) {
      LittlebearRecordId id = s->outgoing[s->push_offset++].key;
      bool present = datafriend_records_get(&s->have, id) != NULL;
      ++count;
      datafriend_write_id(w, id);
      datafriend_u8(w, present);
      if (present) {
        DatafriendBytes b;
        if (!datafriend_record(ns, s, id, &b, NULL))
          return false;
        datafriend_blob(w, b);
      }
    }
    if (!datafriend_memory(ns, !w->failed))
      return false;
    for (unsigned i = 0; i < 4; ++i)
      w->data[i] = (uint8_t)(count >> (24 - 8 * i));
  } else if (op == 3) {
    size_t count = s->fetching_count - s->fetch_offset;
    if (count > 64)
      count = 64;
    datafriend_u8(w, s->fetch_offset + count == s->fetching_count);
    datafriend_u32(w, (uint32_t)count);
    for (size_t i = 0; i < count; ++i) {
      LittlebearRecordId id = s->fetching[s->fetch_offset++].key;
      if (datafriend_fact_storage(ns, datafriend_primary(id)) != DF_SHARED)
        return datafriend_fail(ns, "private attribute in reconciliation");
      datafriend_write_id(w, id);
    }
  } else
    return datafriend_fail(ns, "unknown sync operation");
  if (w->size > 8 * 1024 * 1024 - 2048)
    return datafriend_fail(ns, "sync transfer exceeds frame limit");
  return datafriend_memory(ns, !w->failed);
}
static bool datafriend_commit_records(DatafriendDatabase *s, DatafriendRecords *records, const uint64_t *expected,
                           DatafriendWriter *out, bool *mismatch) {
  ContainersMap changes = {0};
  DatafriendWriter members = {0};
  bool ok = false;
  /* The transfer is complete. No further lookups use the unsorted positions. */
  if (records->size > 1)
    qsort(records->items, records->size, sizeof(*records->items), datafriend_record_compare);
  for (size_t i = 0, end; i < records->size; i = end) {
    DatafriendRecord *r = records->items + i;
    uint64_t key = datafriend_primary(r->key);
    if (datafriend_fact_storage(s, key) != DF_SHARED) {
      datafriend_fail(s, "private attribute in transfer");
      goto done;
    }
    end = i + 1;
    while (end < records->size && datafriend_primary(records->items[end].key) == key) ++end;
    unsigned type = datafriend_member_type(s, &s->policies, (uint32_t)key);
    DatafriendBox *next = NULL;
    if (type) {
      if (!datafriend_merge_members(s, datafriend_current(s, key), type, r, end - i, &members)) goto done;
      if (members.size) {
        next = datafriend_members_box(s, &members);
        if (!datafriend_memory(s, next != NULL)) goto done;
      }
    } else {
      if (end != i + 1 || datafriend_member(r->key)) {
        datafriend_fail(s, "unexpected member for scalar attribute");
        goto done;
      }
      if (r->value) next = datafriend_retain((DatafriendBox *)r->value);
    }
    if (!datafriend_memory(s, containers_map_put(&changes, key, (uintptr_t)next))) {
      datafriend_release(next);
      goto done;
    }
  }
  ok = datafriend_commit(s, &changes, expected, out, mismatch);
done:
  datafriend_boxes_free(&changes);
  datafriend_writer_free(&members);
  return ok;
}
bool datafriend_sync_apply(DatafriendDatabase *ns, DatafriendBytes packet, DatafriendWriter *out) {
  DatafriendSnapshot *s = ns->snapshot;
  if (!s || !s->complete)
    return datafriend_fail(ns, "no completed sync");
  if (s->revision != ns->revision)
    return datafriend_fail(ns, "local data changed during pull; retry");
  DatafriendReader r = {packet, false};
  uint32_t n = datafriend_count(&r, sizeof(LittlebearRecordId) + 4);
  DatafriendRecords batch = {0};
  bool ok = false;
  for (uint32_t i = 0; i < n; ++i) {
    LittlebearRecordId id = datafriend_read_id(&r);
    DatafriendBytes record_bytes = datafriend_read_blob(&r), value;
    if (r.failed || !datafriend_records_get(&s->need, id) ||
        datafriend_records_get(&s->incoming, id) || datafriend_records_get(&batch, id)) {
      datafriend_fail(ns, "unexpected or duplicate transferred fact");
      goto done;
    }
    if (!datafriend_record_decode(ns, id, record_bytes, &value))
      goto done;
    DatafriendBox *box = datafriend_fact_box(ns, value);
    if (!datafriend_memory(ns, box != NULL))
      goto done;
    if (!datafriend_records_put(&batch, id, (uintptr_t)box)) {
      datafriend_release(box);
      datafriend_fail(ns, "out of memory");
      goto done;
    }
  }
  if (!datafriend_end(&r)) {
    datafriend_fail(ns, "invalid transfer packet");
    goto done;
  }
  if (!datafriend_memory(ns, datafriend_records_reserve(&s->incoming, s->incoming.size + batch.size)))
    goto done;
  for (size_t i = 0; i < batch.size; ++i)
    datafriend_records_put(&s->incoming, batch.items[i].key, batch.items[i].value);
  datafriend_records_clear(&batch);
  if (s->incoming.size != s->need.size) {
    if (!n) {
      datafriend_fail(ns, "incomplete fact transfer");
      goto done;
    }
    datafriend_u32(out, 0);
    ok = datafriend_memory(ns, !out->failed);
    goto done;
  }
  for (size_t i = 0; i < s->have.size; ++i) {
    LittlebearRecordId id = s->have.items[i].key;
    if (!datafriend_records_get(&s->need, id) && !datafriend_memory(ns, datafriend_records_put(&s->incoming, id, 0)))
      goto done;
  }
  /* Values moved into incoming above; release the empty staging table before
   * taking ownership of the complete transfer. */
  datafriend_records_free(&batch);
  batch = s->incoming;
  memset(&s->incoming, 0, sizeof(s->incoming));
  datafriend_sync_cancel(ns);
  ok = datafriend_commit_records(ns, &batch, NULL, out, NULL);
done:
  datafriend_release_records(&batch);
  return ok;
}
void datafriend_track(void *handle) {
  DatafriendDatabase *s = handle;
  s->tracking = true;
  datafriend_records_clear(&s->journal);
  s->journal_floor = s->revision;
}
bool datafriend_sync_delta(DatafriendDatabase *ns, uint64_t after, DatafriendWriter *out, bool *available) {
  *available = false;
  if (!datafriend_healthy(ns))
    return false;
  if (!ns->tracking || after < ns->journal_floor || after > ns->revision)
    return true;
  DatafriendSnapshot *s = datafriend_snapshot_new(ns);
  if (!s)
    return false;
  bool ok = false;
  uint64_t fingerprint;
  if (!datafriend_fingerprint(ns, s->tx, &fingerprint))
    goto done;
  datafriend_u64(out, fingerprint);
  datafriend_u32(out, 0);
  uint32_t count = 0;
  for (size_t i = 0; i < ns->journal.size; ++i) {
    DatafriendRecord p = ns->journal.items[i];
    if (p.value <= after)
      continue;
    /* A removed member may still have siblings in this same attribute. */
    DatafriendBytes body;
    bool present;
    if (!datafriend_record(ns, s, p.key, &body, &present)) goto done;
    ++count;
    datafriend_write_id(out, p.key);
    datafriend_u8(out, present);
    if (present) datafriend_blob(out, body);
    if (out->size - 12 > 256 * 1024) {
      out->size = 0;
      ok = true;
      goto done;
    }
  }
  if (!datafriend_memory(ns, !out->failed))
    goto done;
  for (unsigned i = 0; i < 4; ++i)
    out->data[8 + i] = (uint8_t)(count >> (24 - 8 * i));
  datafriend_sync_cancel(ns);
  ns->snapshot = s;
  s = NULL;
  *available = true;
  ok = true;
done:
  datafriend_snapshot_free(s);
  return ok;
}
bool datafriend_sync_apply_delta(DatafriendDatabase *ns, DatafriendBytes packet, DatafriendWriter *out, bool *mismatch) {
  DatafriendReader r = {packet, false};
  uint64_t expected = datafriend_read64(&r);
  uint32_t n = datafriend_count(&r, sizeof(LittlebearRecordId) + 1);
  DatafriendRecords changes = {0};
  bool ok = false;
  for (uint32_t i = 0; i < n; ++i) {
    LittlebearRecordId id = datafriend_read_id(&r);
    unsigned present = datafriend_read8(&r);
    DatafriendBytes value = {0};
    if (present) {
      DatafriendBytes b = datafriend_read_blob(&r);
      if (!datafriend_record_decode(ns, id, b, &value))
        goto done;
    }
    if (r.failed || datafriend_fact_storage(ns, datafriend_primary(id)) != DF_SHARED ||
        present > 1 || datafriend_records_get(&changes, id)) {
      datafriend_fail(ns, "invalid or duplicate delta key");
      goto done;
    }
    DatafriendBox *box = present ? datafriend_fact_box(ns, value) : NULL;
    if (present && !datafriend_memory(ns, box != NULL))
      goto done;
    if (!datafriend_records_put(&changes, id, (uintptr_t)box)) {
      datafriend_release(box);
      datafriend_fail(ns, "out of memory");
      goto done;
    }
  }
  if (!datafriend_end(&r)) {
    datafriend_fail(ns, "invalid delta packet");
    goto done;
  }
  datafriend_sync_cancel(ns);
  ok = datafriend_commit_records(ns, &changes, &expected, out, mismatch);
done:
  datafriend_release_records(&changes);
  return ok;
}
int datafriend_delta(void *handle, uint64_t after, DatafriendBuffer *out) {
  DatafriendDatabase *s = handle;
  *out = (DatafriendBuffer){0};
  DatafriendWriter w = {0};
  bool available = false;
  if (!s || s->client || !datafriend_sync_delta(s, after, &w, &available)) {
    datafriend_writer_free(&w);
    datafriend_error(out, s && s->error ? s->error : "sync requires a local namespace");
    return 1;
  }
  if (!available) {
    datafriend_writer_free(&w);
    return 2;
  }
  return datafriend_reply(&w, out);
}
int datafriend_apply_delta(void *handle, const uint8_t *bytes, size_t size, DatafriendBuffer *out) {
  DatafriendDatabase *s = handle;
  *out = (DatafriendBuffer){0};
  DatafriendWriter w = {0};
  bool mismatch = false;
  if (!s || s->client || (!bytes && size) || !datafriend_sync_apply_delta(s, datafriend_span(bytes, size), &w, &mismatch)) {
    datafriend_writer_free(&w);
    datafriend_error(out, s && s->error ? s->error : "invalid delta");
    if (s) datafriend_notify_reset(s);
    return 1;
  }
  if (mismatch) {
    datafriend_writer_free(&w);
    return 2;
  }
  datafriend_notify(s, datafriend_written(&w));
  return datafriend_reply(&w, out);
}
