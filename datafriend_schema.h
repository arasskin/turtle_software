/* The ID column's ordinary reverse index is the descriptor directory.
 * A remote client asks the writer the same equality question. */
static bool datafriend_find_descriptor(DatafriendDatabase *s, uint32_t id, uint32_t *row) {
  *row = 0;
  if (!s || !s->scoped || !datafriend_healthy(s) || !id) return false;
#ifdef DATAFRIEND_IPC
  if (s->client) {
    DatafriendMatch term = {datafriend_var(0), DF_ATTRIBUTE_ID, datafriend_int(id), true};
    DatafriendView *v = datafriend_query_once(s, (DatafriendQuerySpec){&term, 1, false});
    if (!v) return false;
    uint64_t key = 0;
    size_t count = datafriend_view_size(v);
    if (count == 1) datafriend_view_at(v, 0, &key);
    datafriend_view_release(v);
    *row = key >> 32;
    return !count || *row;
  }
#endif
  DatafriendValues *owners = datafriend_integer_rows(datafriend_column_get(s, DF_ATTRIBUTE_ID), id);
  if (owners) *row = owners->single;
  return !owners || (!owners->ids.size && *row);
}

uint32_t datafriend_attribute_entity(DatafriendDatabase *s, uint32_t id) {
  uint32_t row;
  return datafriend_find_descriptor(s, id, &row) ? row : 0;
}

static DatafriendStatus datafriend_schema_number(DatafriendEdit *e, DatafriendDatabase *s, uint32_t row, uint32_t a, int64_t *n) {
  const DatafriendEditItem *items = e->items;
  for (size_t i = e->count; i; --i) {
    const DatafriendEditItem *p = &items[i-1];
    if (p->entity != row || p->attribute != a) continue;
    if (p->op == EDIT_UNSET) return DF_ABSENT;
    if (p->op != EDIT_SET || p->deferred) return DF_ERROR;
    return datafriend_value_int(datafriend_encoded(e->data + p->offset, p->size), n);
  }
  DatafriendValue v;
  DatafriendStatus status = datafriend_get(s, row, a, &v);
  return status == DF_OK ? datafriend_value_int(v, n) : status;
}

static bool datafriend_begin_schema(DatafriendEdit *e, DatafriendDatabase *s) {
  if (!e || e->failed || !s || !s->scoped || (e->ns && e->ns != s)) return false;
  e->ns = s;
  int64_t version;
  DatafriendStatus rc = datafriend_schema_number(e, s, 0, DF_SCHEMA_VERSION, &version);
  if (rc == DF_ABSENT) return datafriend_set(e, 0, DF_SCHEMA_VERSION, datafriend_int(1));
  return rc == DF_OK && version == 1;
}

uint32_t datafriend_ensure_attribute(DatafriendEdit *e, DatafriendDatabase *s, DatafriendAttribute f) {
  uint32_t row = 0;
  if (!datafriend_attribute_key(&f) || f.database_name || datafriend_policy_field(f.id) || datafriend_output_field(f.id) ||
      !datafriend_begin_schema(e, s)) goto fail;
  const DatafriendEditItem *items = e->items;
  for (size_t i = 0; i < e->count; ++i) {
    const DatafriendEditItem *p = &items[i];
    if (p->attribute != DF_ATTRIBUTE_ID || p->op != EDIT_SET || p->deferred) continue;
    int64_t id;
    if (datafriend_value_int(datafriend_encoded(e->data + p->offset, p->size), &id) != DF_OK) goto fail;
    if (id == f.id) { row = p->entity; break; }
  }
  if (!row && !datafriend_find_descriptor(s, f.id, &row)) goto fail;
  if (row) {
    int64_t type, cardinality;
    if (datafriend_schema_number(e, s, row, DF_ATTRIBUTE_TYPE, &type) != DF_OK || type != f.type ||
        datafriend_schema_number(e, s, row, DF_ATTRIBUTE_CARDINALITY, &cardinality) != DF_OK ||
        cardinality != (f.cardinality ? f.cardinality : df_one)) goto fail;
    return row;
  }
  row = datafriend_edit_create_entity(e, s);
  if (!row) goto fail;
  if (row < DF_SCHEMA_ENTITY_START) {
    row = DF_SCHEMA_ENTITY_START;
    e->next_entity = (uint64_t)row + 1;
  }
  if (!datafriend_set(e, row, DF_ATTRIBUTE_ID, datafriend_int(f.id)) ||
      !datafriend_set(e, row, DF_ATTRIBUTE_LIFETIME, datafriend_int(f.lifetime ? f.lifetime : df_persistent)) ||
      !datafriend_set(e, row, DF_ATTRIBUTE_DISTRIBUTION, datafriend_int(f.distribution ? f.distribution : df_local)) ||
      !datafriend_set(e, row, DF_ATTRIBUTE_TYPE, datafriend_int(f.type)) ||
      !datafriend_set(e, row, DF_ATTRIBUTE_CARDINALITY, datafriend_int(f.cardinality ? f.cardinality : df_one))) goto fail;
  return row;
fail:
  if (e) e->failed = true;
  return 0;
}

bool datafriend_ensure_schema(DatafriendEdit *e, DatafriendDatabase *s, const DatafriendAttribute *schema, size_t count) {
  if ((!schema && count) || !datafriend_begin_schema(e, s)) {
    if (e) e->failed = true;
    return false;
  }
  for (size_t i = 0; i < count; ++i)
    if (!datafriend_ensure_attribute(e, s, schema[i])) return false;
  return true;
}
