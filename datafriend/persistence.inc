/* Included by engine.c. A declared many column stores its type byte at
 * (entity/attribute, canonical key). Scalars store their bytes at member 0.
 * The namespace's declaration disambiguates the two, even for singletons. */
static uint64_t record_hash(lb_record_id id, df_bytes value) {
  uint8_t bytes[sizeof(id)];
  df_store_id(bytes, id);
  return hash_parts(bytes, sizeof(bytes), value);
}
bool df_record_decode(df_store *s, lb_record_id id, df_bytes record, df_bytes *out) {
  uint64_t key = df_primary(id);
  if (record.size < 8 || record.size - 8 > df_value_limit(df_storage(s, key)))
    return df_fail(s, "invalid record size");
  *out = df_span(record.data + 8, record.size - 8);
  if (record_hash(id, *out) != df_integer(record))
    return df_fail(s, "fact fingerprint mismatch");
  unsigned type = df_member_type(s, &s->policies, (uint32_t)key);
  if (type) {
    if (out->size != 1 || out->data[0] != type ||
        (type == df_reference && df_member(id) > UINT32_MAX))
      return df_fail(s, "record does not match member type");
  } else if (df_member(id))
    return df_fail(s, "member on a single-valued attribute");
  return true;
}

typedef struct disk_edit {
  df_writer encoded;
  df_records changed;
  bool overflow;
} disk_edit;

static bool write_record(df_store *s, MDB_txn *tx, MDB_dbi table, disk_edit *edit,
                         lb_record_id id, const df_bytes *body) {
  uint8_t bytes[DF_DISK_KEY_MAX];
  MDB_val k = df_disk_key(s->namespace_id, id, bytes);
  if (body) {
    df_writer *w = &edit->encoded;
    w->size = 0;
    df_u64(w, record_hash(id, *body));
    df_append(w, body->data, body->size);
    if (!df_memory(s, !w->failed)) return false;
    MDB_val v = val(df_written(w));
    if (!df_check(s, mdb_put(tx, table, &k, &v, 0))) return false;
  } else if (!df_check(s, mdb_del(tx, table, &k, NULL))) return false;
  /* Journal publication waits for the same commit as the disk changes.
   * Overflow just forces reconciliation, including on allocation failure. */
  if (s->tracking && table == s->db && !edit->overflow)
    edit->overflow = !df_records_put(&edit->changed, id, 0) || edit->changed.size > 4096;
  return true;
}
static bool write_fact(df_store *s, MDB_txn *tx, MDB_dbi table, disk_edit *edit, uint64_t key,
                       unsigned type, df_box *old, df_box *next) {
  if (!type) {
    df_bytes body = next ? df_box_bytes(next) : df_span(NULL, 0);
    return write_record(s, tx, table, edit, df_record_key(key, 0), next ? &body : NULL);
  }
  df_value a = old ? df_box_ref(old) : df_empty();
  df_value b = next ? df_box_ref(next) : df_empty();
  df_member_diff diff = df_diff_members(a, b);
  uint8_t tag = type;
  df_bytes body = df_span(&tag, 1);
  uint64_t member;
  bool added;
  while (df_next_member_change(&diff, &member, &added))
    if (!write_record(s, tx, table, edit, df_record_key(key, member), added ? &body : NULL))
      return false;
  return true;
}
static void publish_records(df_store *s, disk_edit *edit) {
  for (size_t i = 0; !edit->overflow && i < edit->changed.size; ++i)
    edit->overflow = !df_records_put(&s->journal, edit->changed.items[i].key, s->revision) ||
                     s->journal.size > 4096;
  if (edit->overflow) {
    df_records_clear(&s->journal);
    s->journal_floor = s->revision;
  }
}

static bool load_box(df_store *s, uint64_t key, df_box *box) {
  if (!df_memory(s, box != NULL)) return false;
  bool ok = value_fits(s, (uint32_t)key, box) && df_index_fact(s, key, box);
  df_release(box);
  return ok;
}
static bool load_table(df_store *s, MDB_txn *tx, MDB_dbi table, uint32_t scope) {
  MDB_cursor *c = NULL;
  bool ok = false;
  if (!df_check(s, mdb_cursor_open(tx, table, &c))) return false;
  df_writer members = {0};
  uint64_t previous = 0;
  lb_record_id id = 0;
  MDB_val v;
  for (MDB_cursor_op op = s->namespace_id ? MDB_SET_RANGE : MDB_FIRST;; op = MDB_NEXT) {
    int rc = df_disk_next(c, s->namespace_id, op, &id, &v);
    uint64_t key = df_primary(id);
    if (members.size && (rc || key != previous)) {
      if (!load_box(s, previous, df_members_box(s, &members))) break;
      members.size = 0;
    }
    if (rc) {
      ok = df_check(s, rc == MDB_NOTFOUND ? 0 : rc);
      break;
    }
    if (df_storage(s, key) != scope) {
      df_fail(s, "stored attribute conflicts with its storage class");
      break;
    }
    if (!(uint32_t)key) {
      df_fail(s, "stored attribute zero is reserved");
      break;
    }
    if ((key >> 32) >= s->next_entity && !(s->scoped && df_policy_field((uint32_t)key))) {
      df_fail(s, "entity counter behind stored IDs");
      break;
    }
    df_bytes body;
    if (!df_record_decode(s, id, df_span(v.mv_data, v.mv_size), &body)) break;
    unsigned type = df_member_type(s, &s->policies, (uint32_t)key);
    if (type) {
      if (!df_append_member(s, &members, type, df_member(id))) break;
      previous = key;
    } else if (!load_box(s, key, df_fact_box(s, body))) break;
  }
  df_writer_free(&members);
  mdb_cursor_close(c);
  return ok;
}
