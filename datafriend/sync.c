#include "store.h"
#include "core.h"
#include "reconcile.h"
struct df_snapshot {
  MDB_txn *tx;
  MDB_dbi db;
  uint32_t namespace_id;
  uint64_t revision, base;
  df_records have, need, incoming;
  df_record *outgoing, *fetching;
  size_t outgoing_count, fetching_count, push_offset, fetch_offset;
  bool complete, prepared, base_known;
};
static void release_records(df_records *records) {
  for (size_t i = 0; i < records->size; ++i)
    df_release((df_box *)records->items[i].value);
  df_records_free(records);
}
static void snapshot_free(df_snapshot *s) {
  if (!s)
    return;
  if (s->tx)
    mdb_txn_abort(s->tx);
  df_records_free(&s->have);
  df_records_free(&s->need);
  release_records(&s->incoming);
  free(s->outgoing);
  free(s->fetching);
  free(s);
}
void df_sync_cancel(df_store *s) {
  snapshot_free(s->snapshot);
  s->snapshot = NULL;
}
static df_snapshot *snapshot_new(df_store *store) {
  df_snapshot *s = calloc(1, sizeof(*s));
  if (!df_memory(store, s != NULL))
    return NULL;
  s->db = store->db;
  s->namespace_id = store->namespace_id;
  s->revision = store->revision;
  if (!df_check(store, mdb_txn_begin(store->env, NULL, MDB_RDONLY, &s->tx))) {
    free(s);
    return NULL;
  }
  return s;
}
static bool summary(void *ctx, lb_recon_range part, lb_recon_summary *out) {
  df_snapshot *s = ctx;
  MDB_agg a = {0};
  if (df_disk_range(s->tx, s->db, s->namespace_id, part.low, part.high, &a))
    return false;
  out->count = a.mv_agg_entries;
  out->fingerprint = df_integer(df_span(a.mv_agg_hashes, 8));
  return true;
}
static bool select_id(void *ctx, uint64_t rank, lb_record_id *out) {
  df_snapshot *s = ctx;
  /* Only reconciliation needs ranks. Calculate the offset in this snapshot
   * once, on the first selection, so delta sync needs no extra tree walk. */
  if (s->namespace_id && !s->base_known) {
    uint8_t bytes[DF_DISK_KEY_MAX];
    MDB_val first = df_disk_key(s->namespace_id, 0, bytes);
    MDB_agg before = {0};
    if (mdb_agg_prefix(s->tx, s->db, &first, NULL, 0, &before))
      return false;
    s->base = before.mv_agg_entries;
    s->base_known = true;
  }
  MDB_val k = {0}, v = {0};
  return rank <= UINT64_MAX - s->base &&
         !mdb_agg_select(s->tx, s->db, MDB_AGG_WEIGHT_ENTRIES, s->base + rank, &k, &v, NULL) &&
         !df_disk_read(s->namespace_id, k, out);
}
static size_t list(void *ctx, lb_recon_range part, lb_recon_item *out, size_t capacity) {
  df_snapshot *s = ctx;
  MDB_cursor *c = NULL;
  if (mdb_cursor_open(s->tx, s->db, &c))
    return SIZE_MAX;
  lb_record_id id = part.low;
  MDB_val v;
  size_t n = 0;
  int rc = 0;
  for (MDB_cursor_op op = MDB_SET_RANGE; n < capacity; op = MDB_NEXT) {
    rc = df_disk_next(c, s->namespace_id, op, &id, &v);
    if (rc || (part.high && id >= part.high))
      break;
    if (v.mv_size < 8) {
      n = SIZE_MAX;
      break;
    }
    out[n++] = (lb_recon_item){id, df_integer(df_span(v.mv_data, 8))};
  }
  mdb_cursor_close(c);
  return rc && rc != MDB_NOTFOUND ? SIZE_MAX : n;
}
static lb_recon_source source(df_snapshot *s) {
  lb_recon_source src = {s, summary, select_id, list};
  return src;
}
static bool record(df_store *store, df_snapshot *s, lb_record_id id, df_bytes *out, bool *found) {
  uint8_t bytes[DF_DISK_KEY_MAX];
  MDB_val k = df_disk_key(s->namespace_id, id, bytes), v = {0};
  int rc = mdb_get(s->tx, s->db, &k, &v);
  if (found) {
    *found = rc == 0;
    if (rc == MDB_NOTFOUND) return true;
  }
  if (!df_check(store, rc)) return false;
  *out = df_span(v.mv_data, v.mv_size);
  return true;
}
static bool begin(df_store *store, df_snapshot *s, df_writer *reply) {
  lb_recon_workspace work = {0};
  uint8_t buffer[4096];
  lb_recon_output out = {buffer, sizeof(buffer), 0, 0};
  if (lb_recon_begin(source(s), &work, &out) != lb_recon_status_complete)
    return df_fail(store, "reconciliation source failure");
  df_append(reply, buffer, out.size);
  return df_memory(store, !reply->failed);
}
static bool receive(df_store *store, df_snapshot *s, df_bytes packet, df_writer *reply) {
  lb_recon_workspace work = {0};
  lb_recon_cursor cursor = {0};
  uint8_t buffer[4096];
  lb_record_id have[32], need[32];
  lb_recon_differences diff = {have, 32, 0, need, 32, 0};
  lb_recon_output out = {buffer, sizeof(buffer), 0, 0};
  df_append(reply, lb_recon_MAGIC, sizeof(lb_recon_MAGIC));
  for (size_t turns = 0;; ++turns) {
    if (turns > 1000000)
      return df_fail(store, "reconciliation work limit");
    lb_recon_bytes input = {packet.data, packet.size};
    lb_recon_status status = lb_recon_receive(source(s), lb_recon_role_initiator, input, &cursor,
                                              &work, &out, &diff, 64);
    if (status != lb_recon_status_complete && status != lb_recon_status_more &&
        status != lb_recon_status_output_full && status != lb_recon_status_differences_full)
      return df_fail(store, "invalid reconciliation packet or source");
    if (out.size > 4)
      df_append(reply, buffer + 4, out.size - 4);
    for (size_t i = 0; i < diff.have_count; ++i)
      if (!df_memory(store, df_records_put(&s->have, have[i], 0)))
        return false;
    for (size_t i = 0; i < diff.need_count; ++i) {
      if (df_storage(store, df_primary(need[i])) != DF_SHARED)
        return df_fail(store, "private attribute in reconciliation");
      if (!df_memory(store, df_records_put(&s->need, need[i], 0))) return false;
    }
    if (!df_memory(store, !reply->failed))
      return false;
    if (reply->size > 8 * 1024 * 1024 - 2048 || s->have.size > 1000000 || s->need.size > 1000000)
      return df_fail(store, "reconciliation result limit");
    if (status == lb_recon_status_complete)
      return true;
  }
}
static bool prepare(df_store *store, df_snapshot *s) {
  df_records ids = {0};
  bool ok = false;
  for (size_t i = 0; i < s->have.size; ++i)
    if (!df_memory(store, df_records_put(&ids, s->have.items[i].key, 0)))
      goto done;
  for (size_t i = 0; i < s->need.size; ++i)
    if (!df_memory(store, df_records_put(&ids, s->need.items[i].key, 0)))
      goto done;
  df_record *fetching = malloc((s->need.size ? s->need.size : 1) * sizeof(*fetching));
  if (!df_memory(store, fetching != NULL))
    goto done;
  if (s->need.size)
    memcpy(fetching, s->need.items, s->need.size * sizeof(*fetching));
  qsort(fetching, s->need.size, sizeof(*fetching), df_record_compare);
  if (ids.size > 1)
    qsort(ids.items, ids.size, sizeof(*ids.items), df_record_compare);
  s->outgoing = ids.items;
  s->outgoing_count = ids.size;
  ids.items = NULL;
  s->fetching = fetching;
  s->fetching_count = s->need.size;
  s->prepared = true;
  ok = true;
done:
  df_records_free(&ids);
  return ok;
}
bool df_sync(df_store *store, unsigned op, df_bytes packet, df_writer *w) {
  if (op == 4) {
    df_sync_cancel(store);
    return true;
  }
  if (!df_healthy(store))
    return false;
  if (op == 0 || op == 5) {
    df_sync_cancel(store);
    store->snapshot = snapshot_new(store);
    if (!store->snapshot)
      return false;
    if (op == 0)
      return begin(store, store->snapshot, w);
    op = 1;
  }
  df_snapshot *s = store->snapshot;
  if (!s)
    return df_fail(store, "no active sync");
  if (op == 1) {
    if (s->complete)
      return df_fail(store, "sync already complete");
    if (!receive(store, s, packet, w))
      return false;
    s->complete = w->size == 4;
    return true;
  }
  if (!s->complete)
    return df_fail(store, "sync is not complete");
  if (!s->prepared && !prepare(store, s))
    return false;
  if (op == 2) {
    uint32_t count = 0;
    df_u32(w, 0);
    while (s->push_offset < s->outgoing_count && w->size - 4 < 256 * 1024) {
      lb_record_id id = s->outgoing[s->push_offset++].key;
      bool present = df_records_get(&s->have, id) != NULL;
      ++count;
      df_write_id(w, id);
      df_u8(w, present);
      if (present) {
        df_bytes b;
        if (!record(store, s, id, &b, NULL))
          return false;
        df_blob(w, b);
      }
    }
    if (!df_memory(store, !w->failed))
      return false;
    for (unsigned i = 0; i < 4; ++i)
      w->data[i] = (uint8_t)(count >> (24 - 8 * i));
  } else if (op == 3) {
    size_t count = s->fetching_count - s->fetch_offset;
    if (count > 64)
      count = 64;
    df_u8(w, s->fetch_offset + count == s->fetching_count);
    df_u32(w, (uint32_t)count);
    for (size_t i = 0; i < count; ++i)
      df_write_id(w, s->fetching[s->fetch_offset++].key);
  } else
    return df_fail(store, "unknown sync operation");
  if (w->size > 8 * 1024 * 1024 - 2048)
    return df_fail(store, "sync transfer exceeds frame limit");
  return df_memory(store, !w->failed);
}
static bool commit_records(df_store *s, df_records *records, const uint64_t *expected,
                           df_writer *out, bool *mismatch) {
  ct_map changes = {0};
  df_writer members = {0};
  bool ok = false;
  /* The transfer is complete. No further lookups use the unsorted positions. */
  if (records->size > 1)
    qsort(records->items, records->size, sizeof(*records->items), df_record_compare);
  for (size_t i = 0, end; i < records->size; i = end) {
    df_record *r = records->items + i;
    uint64_t key = df_primary(r->key);
    if (df_storage(s, key) != DF_SHARED) {
      df_fail(s, "private attribute in transfer");
      goto done;
    }
    end = i + 1;
    while (end < records->size && df_primary(records->items[end].key) == key) ++end;
    unsigned type = df_member_type(s, &s->policies, (uint32_t)key);
    df_box *next = NULL;
    if (type) {
      if (!df_merge_members(s, df_current(s, key), type, r, end - i, &members)) goto done;
      if (members.size) {
        next = df_members_box(s, &members);
        if (!df_memory(s, next != NULL)) goto done;
      }
    } else {
      if (end != i + 1 || df_member(r->key)) {
        df_fail(s, "unexpected member for scalar attribute");
        goto done;
      }
      if (r->value) next = df_retain((df_box *)r->value);
    }
    if (!df_memory(s, ct_map_put(&changes, key, (uintptr_t)next))) {
      df_release(next);
      goto done;
    }
  }
  ok = df_commit(s, &changes, expected, out, mismatch);
done:
  df_boxes_free(&changes);
  df_writer_free(&members);
  return ok;
}
bool df_sync_apply(df_store *store, df_bytes packet, df_writer *out) {
  df_snapshot *s = store->snapshot;
  if (!s || !s->complete)
    return df_fail(store, "no completed sync");
  if (s->revision != store->revision)
    return df_fail(store, "local data changed during pull; retry");
  df_reader r = {packet, false};
  uint32_t n = df_count(&r, sizeof(lb_record_id) + 4);
  df_records batch = {0};
  bool ok = false;
  for (uint32_t i = 0; i < n; ++i) {
    lb_record_id id = df_read_id(&r);
    df_bytes record_bytes = df_read_blob(&r), value;
    if (r.failed || !df_records_get(&s->need, id) ||
        df_records_get(&s->incoming, id) || df_records_get(&batch, id)) {
      df_fail(store, "unexpected or duplicate transferred fact");
      goto done;
    }
    if (!df_record_decode(store, id, record_bytes, &value))
      goto done;
    df_box *box = df_fact_box(store, value);
    if (!df_memory(store, box != NULL))
      goto done;
    if (!df_records_put(&batch, id, (uintptr_t)box)) {
      df_release(box);
      df_fail(store, "out of memory");
      goto done;
    }
  }
  if (!df_end(&r)) {
    df_fail(store, "invalid transfer packet");
    goto done;
  }
  if (!df_memory(store, df_records_reserve(&s->incoming, s->incoming.size + batch.size)))
    goto done;
  for (size_t i = 0; i < batch.size; ++i)
    df_records_put(&s->incoming, batch.items[i].key, batch.items[i].value);
  df_records_clear(&batch);
  if (s->incoming.size != s->need.size) {
    if (!n) {
      df_fail(store, "incomplete fact transfer");
      goto done;
    }
    df_u32(out, 0);
    ok = df_memory(store, !out->failed);
    goto done;
  }
  for (size_t i = 0; i < s->have.size; ++i) {
    lb_record_id id = s->have.items[i].key;
    if (!df_records_get(&s->need, id) && !df_memory(store, df_records_put(&s->incoming, id, 0)))
      goto done;
  }
  /* Values moved into incoming above; release the empty staging table before
   * taking ownership of the complete transfer. */
  df_records_free(&batch);
  batch = s->incoming;
  memset(&s->incoming, 0, sizeof(s->incoming));
  df_sync_cancel(store);
  ok = commit_records(store, &batch, NULL, out, NULL);
done:
  release_records(&batch);
  return ok;
}
void df_track(void *handle) {
  df_store *s = handle;
  s->tracking = true;
  df_records_clear(&s->journal);
  s->journal_floor = s->revision;
}
bool df_sync_delta(df_store *store, uint64_t after, df_writer *out, bool *available) {
  *available = false;
  if (!df_healthy(store))
    return false;
  if (!store->tracking || after < store->journal_floor || after > store->revision)
    return true;
  df_snapshot *s = snapshot_new(store);
  if (!s)
    return false;
  bool ok = false;
  uint64_t fingerprint;
  if (!df_fingerprint(store, s->tx, &fingerprint))
    goto done;
  df_u64(out, fingerprint);
  df_u32(out, 0);
  uint32_t count = 0;
  for (size_t i = 0; i < store->journal.size; ++i) {
    df_record p = store->journal.items[i];
    if (p.value <= after)
      continue;
    /* A removed member may still have siblings in this same attribute. */
    df_bytes body;
    bool present;
    if (!record(store, s, p.key, &body, &present)) goto done;
    ++count;
    df_write_id(out, p.key);
    df_u8(out, present);
    if (present) df_blob(out, body);
    if (out->size - 12 > 256 * 1024) {
      out->size = 0;
      ok = true;
      goto done;
    }
  }
  if (!df_memory(store, !out->failed))
    goto done;
  for (unsigned i = 0; i < 4; ++i)
    out->data[8 + i] = (uint8_t)(count >> (24 - 8 * i));
  df_sync_cancel(store);
  store->snapshot = s;
  s = NULL;
  *available = true;
  ok = true;
done:
  snapshot_free(s);
  return ok;
}
bool df_sync_apply_delta(df_store *store, df_bytes packet, df_writer *out, bool *mismatch) {
  df_reader r = {packet, false};
  uint64_t expected = df_read64(&r);
  uint32_t n = df_count(&r, sizeof(lb_record_id) + 1);
  df_records changes = {0};
  bool ok = false;
  for (uint32_t i = 0; i < n; ++i) {
    lb_record_id id = df_read_id(&r);
    unsigned present = df_read8(&r);
    df_bytes value = {0};
    if (present) {
      df_bytes b = df_read_blob(&r);
      if (!df_record_decode(store, id, b, &value))
        goto done;
    }
    if (r.failed || df_storage(store, df_primary(id)) != DF_SHARED ||
        present > 1 || df_records_get(&changes, id)) {
      df_fail(store, "invalid or duplicate delta key");
      goto done;
    }
    df_box *box = present ? df_fact_box(store, value) : NULL;
    if (present && !df_memory(store, box != NULL))
      goto done;
    if (!df_records_put(&changes, id, (uintptr_t)box)) {
      df_release(box);
      df_fail(store, "out of memory");
      goto done;
    }
  }
  if (!df_end(&r)) {
    df_fail(store, "invalid delta packet");
    goto done;
  }
  df_sync_cancel(store);
  ok = commit_records(store, &changes, &expected, out, mismatch);
done:
  release_records(&changes);
  return ok;
}
int df_delta(void *handle, uint64_t after, df_buffer *out) {
  df_store *s = handle;
  *out = (df_buffer){0};
  df_writer w = {0};
  bool available = false;
  if (!s || s->client || !df_sync_delta(s, after, &w, &available)) {
    df_writer_free(&w);
    df_error(out, s && s->error ? s->error : "sync requires a local store");
    return 1;
  }
  if (!available) {
    df_writer_free(&w);
    return 2;
  }
  return df_reply(&w, out);
}
int df_apply_delta(void *handle, const uint8_t *bytes, size_t size, df_buffer *out) {
  df_store *s = handle;
  *out = (df_buffer){0};
  df_writer w = {0};
  bool mismatch = false;
  if (!s || s->client || (!bytes && size) || !df_sync_apply_delta(s, df_span(bytes, size), &w, &mismatch)) {
    df_writer_free(&w);
    df_error(out, s && s->error ? s->error : "invalid delta");
    if (s) df_notify_reset(s);
    return 1;
  }
  if (mismatch) {
    df_writer_free(&w);
    return 2;
  }
  df_notify(s, df_written(&w));
  return df_reply(&w, out);
}
