/* Included by engine.c. A producer owns a set of (entity, attribute) pairs.
 * The edit holds both the pending outputs and their ordinary value writes.
 * A slot survives reallocations and allows interleaved or nested builders. */
df_producer df_producer_begin(df_store *s, df_edit *e, uint32_t entity) {
  if (!e) return (df_producer){0};
  if (!s || !s->scoped || (e->store && e->store != s) ||
      !edit_append(e, entity, DF_OUTPUTS, df_empty(), EDIT_PRODUCER_OPEN)) {
    e->failed = true;
    return (df_producer){0};
  }
  e->store = s;
  edit_item *item = (edit_item *)e->items + e->count - 1;
  item->retained = df_value_retain(df_empty());
  item->deferred = true;
  /* Until sealed the slot has no byte span. Distinguish a reused slot after
   * clear, including a second execution of the same producer entity. */
  item->offset = ++s->producer_token;
  return (df_producer){s, e, e->count - 1, item->offset};
}
static edit_item *producer_slot(df_producer p) {
  df_edit *e = p._edit;
  if (!e || e->failed || e->store != p._store || p._slot >= e->count) return NULL;
  edit_item *item = (edit_item *)e->items + p._slot;
  return item->op == EDIT_PRODUCER_OPEN && item->offset == p._token ? item : NULL;
}
bool df_producer_set(df_producer p, uint32_t entity, uint32_t attribute, df_value value) {
  edit_item *item = producer_slot(p);
  if (!item) return false;
  df_edit *e = p._edit;
  if (!attribute || attribute == DF_OUTPUTS || df_policy_field(attribute)) {
    e->failed = true;
    return false;
  }
  df_value key = df_int((int64_t)df_pair_key(entity, attribute));
  df_value keys = df_borrow(&item->retained);
  /* Empty is an omission. Only undo a write if this execution made it. */
  if (df_is_empty(value) && !df_contains(keys, key)) return true;
  df_owned_value next = df_is_empty(value) ? df_remove(keys, key) : df_add(keys, key);
  if (!df_value_valid(df_borrow(&next))) {
    e->failed = true;
    return false;
  }
  df_value_release(&item->retained);
  item->retained = next;
  if (!df_edit_set(e, entity, attribute, value)) return false;
  if (!df_is_empty(value)) ((edit_item *)e->items)[e->count - 1].produced = true;
  return true;
}
bool df_producer_apply(df_producer p) {
  edit_item *item = producer_slot(p);
  if (!item) return false;
  item->op = EDIT_OUTPUTS;
  item->offset = 0;
  if (df_is_empty(df_borrow(&item->retained))) {
    df_value_release(&item->retained);
    item->deferred = false;
  }
  return true;
}

/* Include cardinality declared in the same edit as the first output. */
static bool many_output(df_store *s, ct_map *changes, uint32_t a) {
  ct_pair *p = ct_map_get(changes, df_pair_key(a, DF_ATTRIBUTE_CARDINALITY));
  if (!p) return (df_policy_bits(s, &s->policies, a) & POLICY_MANY) != 0;
  return p->value && df_equal_values(df_box_ref((df_box *)p->value), df_int(df_many));
}

/* Resolve the final owner of every claimed key before touching the store.
 * The existing reverse index answers who owns a member now. A producer
 * participating in this edit replaces its entire previous output set. */
static bool claim_outputs(df_store *s, ct_map *changes, ct_map *claims,
                          uint32_t producer, df_box *outputs) {
  df_value keys = df_box_ref(outputs);
  if (df_value_type(keys) != df_integer_value)
    return df_fail(s, "invalid producer output set");
  df_column *owners = df_column_get(s, DF_OUTPUTS);
  df_iterator it = df_each(keys);
  df_value member;
  while (df_next(&it, &member)) {
    int64_t bits;
    if (df_value_int(member, &bits) != DF_OK)
      return df_fail(s, "invalid producer output key");
    uint64_t key = (uint64_t)bits;
    uint32_t a = (uint32_t)key;
    ct_pair *write = ct_map_get(changes, key);
    if (!a || a == DF_OUTPUTS || df_policy_field(a) || !write || !write->value)
      return df_fail(s, "missing or reserved producer output");
    if (ct_map_get(claims, key))
      return df_fail(s, "two producers claimed the same output");
    df_values *v = output_owners(owners, key);
    if (v && (v->ids.size || !ct_map_get(changes, df_pair_key(v->single, DF_OUTPUTS))))
      return df_fail(s, "output belongs to another producer");
    if (!v && df_current(s, key) && many_output(s, changes, a))
      return df_fail(s, "cannot claim an ordinary set");
    if (!df_memory(s, ct_map_put(claims, key, producer))) return false;
  }
  return true;
}

/* Expand withdrawals against the latest committed facts, on the writer.
 * A replacement in this edit takes precedence regardless of call order.
 * This also covers deleting the producer entity itself. */
static bool plan_outputs(df_store *s, ct_map *changes, const df_edit *edit) {
  ct_map claims = {0};
  bool ok = false;
  size_t n = changes->size;
  for (size_t i = 0; i < n; ++i) {
    ct_pair p = changes->items[i];
    if ((uint32_t)p.key == DF_OUTPUTS && p.value &&
        !claim_outputs(s, changes, &claims, p.key >> 32, (df_box *)p.value)) goto done;
  }
  /* Normalization keeps only the last write. Check mixed edits against
   * the original operations so an ordinary addition cannot be lost. */
  const edit_item *items = edit->items;
  for (size_t i = 0; claims.size && i < edit->count; ++i) {
    const edit_item *item = &items[i];
    if (item->op != EDIT_SET || item->produced) continue;
    if (ct_map_get(&claims, df_pair_key(item->entity, item->attribute)) &&
        many_output(s, changes, item->attribute)) {
      df_fail(s, "ordinary and producer writes to the same set");
      goto done;
    }
  }
  for (size_t i = 0; i < n; ++i) {
    uint64_t key = changes->items[i].key;
    if ((uint32_t)key != DF_OUTPUTS) continue;
    df_box *old = df_current(s, key);
    if (!old) continue;
    df_iterator it = df_each(df_box_ref(old));
    df_value member;
    while (df_next(&it, &member)) {
      int64_t bits;
      if (df_value_int(member, &bits) != DF_OK) {
        df_fail(s, "invalid stored producer output");
        goto done;
      }
      uint64_t output = (uint64_t)bits;
      if (!ct_map_get(changes, output) && !df_memory(s, ct_map_put(changes, output, 0)))
        goto done;
    }
  }
  ok = true;
done:
  ct_map_free(&claims);
  return ok;
}
