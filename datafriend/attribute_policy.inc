/* Attribute descriptors are ordinary local facts. The map is a disposable
 * projection, including for empty columns. Rebuild it before decoding values
 * so neither key order nor the old storage bits determine the result. */
static bool policy_valid(df_store *s, const ct_map *map, uint32_t a) {
  uint32_t bits = df_policy_bits(s, map, a), type = bits & POLICY_TYPE;
  return !(bits & POLICY_MANY) || type == df_integer_value || type == df_reference ||
         df_fail(s, "many requires an integer or reference attribute");
}
static bool policy_put(df_store *s, ct_map *map, uint32_t id, uint32_t field, df_value value) {
  int64_t n;
  if (!id || df_policy_field(id) || df_output_field(id) ||
      df_value_int(value, &n) != DF_OK || n < 1 ||
      n > (field == DF_ATTRIBUTE_TYPE ? df_reference : field == DF_ATTRIBUTE_LIFETIME ? df_instance : 2))
    return df_fail(s, "invalid attribute metadata");
  ct_pair *entry = ct_map_get(map, id);
  uint32_t bits = entry ? (uint32_t)entry->value : DF_LOCAL;
  if (field == DF_ATTRIBUTE_TYPE)
    bits = (bits & ~POLICY_TYPE) | (uint32_t)n;
  else if (field == DF_ATTRIBUTE_CARDINALITY)
    bits = (bits & ~POLICY_MANY) | (n == df_many ? POLICY_MANY : 0);
  else {
    uint32_t storage = bits & DF_SCOPE_MASK;
    bool durable = storage == DF_SHARED || storage == DF_LOCAL;
    bool local = storage == DF_LOCAL || storage == DF_TRANSIENT;
    if (field == DF_ATTRIBUTE_LIFETIME) {
      durable = n == df_persistent;
      bits = (bits & ~POLICY_INSTANCE) | (n == df_instance ? POLICY_INSTANCE : 0);
    }
    else local = n == df_local;
    bits = (bits & ~DF_SCOPE_MASK) | (durable ? (local ? DF_LOCAL : DF_SHARED)
                                               : (local ? DF_TRANSIENT : DF_PRESENCE));
  }
  return df_memory(s, ct_map_put(map, id, bits));
}

static bool load_policy(df_store *s, MDB_txn *tx) {
  ct_map_clear(&s->policies);
  if (!s->scoped) return true;
  MDB_cursor *cursor = NULL;
  if (!df_check(s, mdb_cursor_open(tx, s->local, &cursor))) return false;
  MDB_val v;
  lb_record_id id = 0;
  bool ok = false;
  for (MDB_cursor_op op = s->namespace_id ? MDB_SET_RANGE : MDB_FIRST;; op = MDB_NEXT) {
    int rc = df_disk_next(cursor, s->namespace_id, op, &id, &v);
    if (rc) {
      ok = df_check(s, rc == MDB_NOTFOUND ? 0 : rc);
      break;
    }
    uint64_t key = df_primary(id);
    if (!df_policy_field((uint32_t)key)) continue;
    df_bytes bytes;
    if (!df_record_decode(s, id, df_span(v.mv_data, v.mv_size), &bytes) ||
        !policy_put(s, &s->policies, key >> 32, (uint32_t)key, df_encoded(bytes.data, bytes.size)))
      break;
  }
  mdb_cursor_close(cursor);
  for (size_t i = 0; ok && i < s->policies.size; ++i)
    ok = policy_valid(s, &s->policies, (uint32_t)s->policies.items[i].key);
  return ok;
}

static bool value_fits(df_store *s, uint32_t a, df_box *box) {
  if (!box) return true;
  uint32_t bits = df_policy_bits(s, &s->policies, a);
  if (box->size > df_attribute_limit(s, a))
    return df_fail(s, "oversized value for attribute distribution");
  uint32_t type = bits & POLICY_TYPE;
  if (!type) return true;
  df_value value = df_box_ref(box);
  if (df_value_type(value) != type)
    return df_fail(s, "value conflicts with attribute type");
  return (bits & POLICY_MANY) || df_value_count(value) == 1 ||
         df_fail(s, "multiple members on a single-valued attribute");
}

/* Prepare against the final edit, regardless of operation order. Expand an
 * actual policy change into the affected column only. Explicit writes and
 * removals in this same edit always take precedence. */
static bool plan_policy(df_store *s, ct_map *changes, ct_map *previous) {
  if (!s->scoped) return true;
  ct_map next = {0}, touched = {0};
  bool ok = false;
  for (size_t i = 0; i < changes->size; ++i) {
    ct_pair p = changes->items[i];
    uint32_t a = (uint32_t)p.key, id = p.key >> 32;
    if (!df_policy_field(a) || df_box_equal(df_current(s,p.key), (df_box *)p.value)) continue;
    if (!p.value && s->env) {
      df_fail(s, "set attribute metadata explicitly instead of removing it");
      goto done;
    }
    if (!touched.size)
      for (size_t j = 0; j < s->policies.size; ++j) {
        ct_pair prior = s->policies.items[j];
        if (!df_memory(s, ct_map_put(&next, prior.key, prior.value))) goto done;
      }
    if (!df_memory(s, ct_map_put(&touched, id, 1))) goto done;
    if (p.value) {
      if (!policy_put(s, &next, id, a, df_box_ref((df_box *)p.value))) goto done;
    } else {
      /* Replica snapshot replacing an old declaration. */
      ct_map_erase(&next, id);
    }
  }
  if (touched.size) {
    for (size_t i = 0; i < touched.size; ++i) {
      uint32_t a = (uint32_t)touched.items[i].key;
      if (!policy_valid(s, &next, a)) goto done;
      if (!s->env) continue;
      df_column *column = df_column_get(s, a);
      if (!column) continue;
      DF_TREE_EACH(&column->entities, fact) {
        uint64_t key = df_pair_key((uint32_t)fact.key, a);
        if (ct_map_get(changes, key)) continue;
        if (!df_memory(s, ct_map_put(changes, key, (uintptr_t)fact.value))) goto done;
        df_retain(fact.value);
      }
    }
    *previous = s->policies;
    s->policies = next;
    s->prior_policies = previous;
    next = (ct_map){0};
  }
  ok = true;
done:
  ct_map_free(&next);
  ct_map_free(&touched);
  return ok;
}

static void finish_policy(df_store *s, bool ok) {
  if (!s->prior_policies) return;
  if (ok) ct_map_free(s->prior_policies);
  else {
    ct_map_free(&s->policies);
    s->policies = *s->prior_policies;
  }
  s->prior_policies = NULL;
}
