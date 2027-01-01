/* Included by datafriend_engine.c. A declared many column namespaces its type byte at
 * (entity/attribute, canonical key). Scalars namespace their bytes at member 0.
 * The namespace's declaration disambiguates the two, even for singletons. */
static uint64_t datafriend_record_hash(LittlebearRecordId id, DatafriendBytes value) {
  uint8_t bytes[sizeof(id)];
  datafriend_database_id(bytes, id);
  return datafriend_hash_parts(bytes, sizeof(bytes), value);
}
bool datafriend_record_decode(DatafriendDatabase *s, LittlebearRecordId id, DatafriendBytes record, DatafriendBytes *out) {
  uint64_t key = datafriend_primary(id);
  if (record.size < 8 || record.size - 8 > datafriend_value_limit(datafriend_fact_storage(s, key)))
    return datafriend_fail(s, "invalid record size");
  *out = datafriend_span(record.data + 8, record.size - 8);
  if (datafriend_record_hash(id, *out) != datafriend_integer(record))
    return datafriend_fail(s, "fact fingerprint mismatch");
  unsigned type = datafriend_member_type(s, &s->policies, (uint32_t)key);
  if (type) {
    if (out->size != 1 || out->data[0] != type ||
        (type == df_reference && datafriend_member(id) > UINT32_MAX))
      return datafriend_fail(s, "record does not match member type");
  } else if (datafriend_member(id))
    return datafriend_fail(s, "member on a single-valued attribute");
  return true;
}

typedef struct DatafriendDiskEdit {
  DatafriendWriter encoded;
  DatafriendRecords changed;
  bool overflow;
} DatafriendDiskEdit;

static bool datafriend_write_record(DatafriendDatabase *s, MDB_txn *tx, MDB_dbi table, DatafriendDiskEdit *edit,
                         LittlebearRecordId id, const DatafriendBytes *body) {
  uint8_t bytes[DF_DISK_KEY_MAX];
  MDB_val k = datafriend_disk_key(s->namespace_id, id, bytes);
  if (body) {
    DatafriendWriter *w = &edit->encoded;
    w->size = 0;
    datafriend_u64(w, datafriend_record_hash(id, *body));
    datafriend_append(w, body->data, body->size);
    if (!datafriend_memory(s, !w->failed)) return false;
    MDB_val v = datafriend_val(datafriend_written(w));
    if (!datafriend_check(s, mdb_put(tx, table, &k, &v, 0))) return false;
  } else if (!datafriend_check(s, mdb_del(tx, table, &k, NULL))) return false;
  /* Journal publication waits for the same commit as the disk changes.
   * Overflow just forces reconciliation, including on allocation failure. */
  if (s->tracking && table == s->db && !edit->overflow)
    edit->overflow = !datafriend_records_put(&edit->changed, id, 0) || edit->changed.size > 4096;
  return true;
}
static bool datafriend_write_fact(DatafriendDatabase *s, MDB_txn *tx, MDB_dbi table, DatafriendDiskEdit *edit, uint64_t key,
                       unsigned type, DatafriendBox *old, DatafriendBox *next) {
  if (!type) {
    DatafriendBytes body = next ? datafriend_box_bytes(next) : datafriend_span(NULL, 0);
    return datafriend_write_record(s, tx, table, edit, datafriend_record_key(key, 0), next ? &body : NULL);
  }
  DatafriendValue a = old ? datafriend_box_ref(old) : datafriend_empty();
  DatafriendValue b = next ? datafriend_box_ref(next) : datafriend_empty();
  DatafriendMemberDiff diff = datafriend_diff_members(a, b);
  uint8_t tag = type;
  DatafriendBytes body = datafriend_span(&tag, 1);
  uint64_t member;
  bool added;
  while (datafriend_next_member_change(&diff, &member, &added))
    if (!datafriend_write_record(s, tx, table, edit, datafriend_record_key(key, member), added ? &body : NULL))
      return false;
  return true;
}
static void datafriend_publish_records(DatafriendDatabase *s, DatafriendDiskEdit *edit) {
  for (size_t i = 0; !edit->overflow && i < edit->changed.size; ++i)
    edit->overflow = !datafriend_records_put(&s->journal, edit->changed.items[i].key, s->revision) ||
                     s->journal.size > 4096;
  if (edit->overflow) {
    datafriend_records_clear(&s->journal);
    s->journal_floor = s->revision;
  }
}

static bool datafriend_load_box(DatafriendDatabase *s, uint64_t key, DatafriendBox *box) {
  if (!datafriend_memory(s, box != NULL)) return false;
  bool ok = datafriend_value_fits(s, (uint32_t)key, box, false) && datafriend_index_fact(s, key, box);
  datafriend_release(box);
  return ok;
}
static bool datafriend_load_table(DatafriendDatabase *s, MDB_txn *tx, MDB_dbi table, uint32_t scope) {
  MDB_cursor *c = NULL;
  bool ok = false;
  if (!datafriend_check(s, mdb_cursor_open(tx, table, &c))) return false;
  DatafriendWriter members = {0};
  uint64_t previous = 0;
  LittlebearRecordId id = 0;
  MDB_val v;
  for (MDB_cursor_op op = s->namespace_id ? MDB_SET_RANGE : MDB_FIRST;; op = MDB_NEXT) {
    int rc = datafriend_disk_next(c, s->namespace_id, op, &id, &v);
    uint64_t key = datafriend_primary(id);
    if (members.size && (rc || key != previous)) {
      if (!datafriend_load_box(s, previous, datafriend_members_box(s, &members))) break;
      members.size = 0;
    }
    if (rc) {
      ok = datafriend_check(s, rc == MDB_NOTFOUND ? 0 : rc);
      break;
    }
    if (datafriend_fact_storage(s, key) != scope) {
      datafriend_fail(s, "stored attribute conflicts with its storage class");
      break;
    }
    if (!(uint32_t)key) {
      datafriend_fail(s, "stored attribute zero is reserved");
      break;
    }
    if ((key >> 32) >= s->next_entity && !(s->scoped && datafriend_policy_field((uint32_t)key))) {
      datafriend_fail(s, "entity counter behind stored IDs");
      break;
    }
    DatafriendBytes body;
    if (!datafriend_record_decode(s, id, datafriend_span(v.mv_data, v.mv_size), &body)) break;
    unsigned type = datafriend_member_type(s, &s->policies, (uint32_t)key);
    if (type) {
      if (!datafriend_append_member(s, &members, type, datafriend_member(id))) break;
      previous = key;
    } else if (!datafriend_load_box(s, key, datafriend_fact_box(s, body))) break;
  }
  datafriend_writer_free(&members);
  mdb_cursor_close(c);
  return ok;
}
