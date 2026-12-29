/* Included by engine.c. A producer owns a set of (entity, attribute) pairs.
 * The edit holds both the pending outputs and their ordinary value writes.
 * A slot survives reallocations and allows interleaved or nested builders. */
static df_producer begin_producer(df_store *s, df_edit *e, uint32_t entity, uint32_t field) {
  if (!e) return (df_producer){0};
  if (!s || !s->scoped || (e->store && e->store != s) ||
      !edit_append(e, entity, field, df_empty(), EDIT_PRODUCER_OPEN)) {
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
df_producer df_producer_begin(df_store *s, df_edit *e, uint32_t entity) {
  return begin_producer(s, e, entity, DF_OUTPUTS);
}
df_producer df_producer_begin_instance(df_store *s, df_edit *e, uint32_t entity) {
  return begin_producer(s, e, entity, DF_INSTANCE_OUTPUTS);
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
  if (!attribute || df_output_field(attribute) || df_policy_field(attribute)) {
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
  if (!df_set(e, entity, attribute, value)) return false;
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

  df_iterator it = df_each(keys);
  df_value member;
  while (df_next(&it, &member)) {
    int64_t bits;
    if (df_value_int(member, &bits) != DF_OK)
      return df_fail(s, "invalid producer output key");
    uint64_t key = (uint64_t)bits;
    uint32_t a = (uint32_t)key;
    ct_pair *write = ct_map_get(changes, key);
    if (!a || df_output_field(a) || df_policy_field(a) || !write || !write->value)
      return df_fail(s, "missing or reserved producer output");
    if (ct_map_get(claims, key))
      return df_fail(s, "two producers claimed the same output");
    uint32_t field = ownership_field(s, &s->policies, a);
    df_values *v = output_owners(df_column_get(s, field), key);
    if (v && (v->ids.size || !ct_map_get(changes, df_pair_key(v->single, field))))
      return df_fail(s, "output belongs to another producer");
    if (!v && df_current(s, key) && many_output(s, changes, a))
      return df_fail(s, "cannot claim an ordinary set");
    if (!df_memory(s, ct_map_put(claims, key, producer))) return false;
  }
  return true;
}

/* Resolve policy on the writer, including declarations later in this edit.
 * A new declaration without an explicit lifetime defaults to persistent. */
static uint32_t pending_field(df_store *s, ct_map *changes, uint32_t a) {
  ct_pair *p = ct_map_get(changes, df_pair_key(a, DF_ATTRIBUTE_LIFETIME));
  if (p && p->value) {
    int64_t n;
    if (df_value_int(df_box_ref((df_box *)p->value), &n) == DF_OK &&
        n >= df_persistent && n <= df_instance)
      return DF_OUTPUTS + (uint32_t)n - 1;
    return 0;
  }
  if (!ct_map_get(&s->policies, a))
    for (uint32_t f = DF_ATTRIBUTE_DISTRIBUTION; f <= DF_ATTRIBUTE_CARDINALITY; ++f)
      if (ct_map_get(changes, df_pair_key(a, f))) return DF_OUTPUTS;
  return ownership_field(s, &s->policies, a);
}

/* One logical execution is sent over IPC. Preserve the encoded set when
 * all outputs have the same lifetime, including the usual instance case. */
static bool partition_outputs(df_store *s, ct_map *changes, edit_item item) {
  uint64_t key = df_pair_key(item.entity, item.attribute);
  df_box *box = (df_box *)ct_map_get(changes, key)->value;
  df_value keys = box ? df_box_ref(box) : df_empty();
  uint32_t only = 0;
  if (box) {
    df_iterator it = df_each(keys);
    df_value member;
    while (df_next(&it, &member)) {
      int64_t bits;
      if (df_value_int(member, &bits) != DF_OK) return df_fail(s, "invalid producer key");
      uint32_t field = pending_field(s, changes, (uint32_t)bits);
      if (!field) return df_fail(s, "invalid output lifetime");
      if (item.attribute == DF_INSTANCE_OUTPUTS && field != DF_INSTANCE_OUTPUTS)
        return df_fail(s, "instance producer requires instance attributes");
      only = !only || only == field ? field : UINT32_MAX;
    }
  }
  if (item.attribute == DF_INSTANCE_OUTPUTS) return true;
  if (only != UINT32_MAX) {
    if (only && only != DF_OUTPUTS) {
      if (!df_memory(s, ct_map_put(changes, df_pair_key(item.entity, only), (uintptr_t)box))) return false;
      ct_map_get(changes, key)->value = 0;
    }
    for (uint32_t f = DF_SESSION_OUTPUTS; f <= DF_INSTANCE_OUTPUTS; ++f) {
      uint64_t old = df_pair_key(item.entity, f);
      if (only != f && df_current(s, old) && !df_memory(s, ct_map_put(changes, old, 0))) return false;
    }
    return true;
  }
  df_owned_value sets[3];
  for (unsigned i = 0; i < 3; ++i) sets[i] = df_value_retain(df_empty());
  bool ok = false;
  df_iterator it = df_each(keys);
  df_value member;
  while (df_next(&it, &member)) {
    int64_t bits;
    if (df_value_int(member, &bits) != DF_OK) goto done;
    unsigned i = pending_field(s, changes, (uint32_t)bits) - DF_OUTPUTS;
    df_owned_value next = df_add(df_borrow(&sets[i]), member);
    if (!df_memory(s, df_value_valid(df_borrow(&next)))) goto done;
    df_value_release(&sets[i]);
    sets[i] = next;
  }
  for (unsigned i = 0; i < 3; ++i) {
    df_value set = df_borrow(&sets[i]);
    df_writer w = {0};
    bool wrote = (df_is_empty(set) || df_memory(s, df_encode_value(&w, set, DF_LOCAL_VALUE_MAX))) &&
                 change(s, changes, df_pair_key(item.entity, DF_OUTPUTS+i), df_written(&w), !df_is_empty(set));
    df_writer_free(&w);
    if (!wrote) goto done;
  }
  ok = true;
done:
  for (unsigned i = 0; i < 3; ++i) df_value_release(&sets[i]);
  return ok;
}

/* Expand withdrawals against the latest committed facts, on the writer.
 * A replacement in this edit takes precedence regardless of call order.
 * This also covers deleting the producer entity itself. */
static bool plan_outputs(df_store *s, ct_map *changes, const df_edit *edit) {
  ct_map claims = {0};
  bool ok = false;
  const edit_item *items = edit->items;
  for (size_t i = 0; i < edit->count; ++i)
    if (items[i].op == EDIT_OUTPUTS && !partition_outputs(s, changes, items[i])) goto done;
  size_t n = changes->size;
  for (size_t i = 0; i < n; ++i) {
    ct_pair p = changes->items[i];
    if (df_output_field((uint32_t)p.key) && p.value &&
        !claim_outputs(s, changes, &claims, p.key >> 32, (df_box *)p.value)) goto done;
  }
  /* Normalization keeps only the last write. Check mixed edits against
   * the original operations so an ordinary addition cannot be lost. */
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
    if (!df_output_field((uint32_t)key)) continue;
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

/* Older stores saved every claim in DF_OUTPUTS, even for memory-only
 * values. On cold open only those expired claims are stale. Preserve
 * durable claims even when their producer is no longer in the program. */
static bool upgrade_ownership(df_store *s) {
  if (!s->scoped) return true;
  df_column *owners = df_column_get(s, DF_OUTPUTS);
  if (!owners) return true;
  ct_map changes = {0};
  df_writer ids = {0};
  bool ok = true;
  DF_TREE_EACH(&owners->entities, row) {
    df_value keys = df_box_ref(row.value), member;
    df_iterator it = df_each(keys);
    df_owned_value keep = df_value_retain(keys);
    bool changed = false;
    while (df_next(&it, &member)) {
      int64_t bits;
      if (df_value_int(member, &bits) != DF_OK) {
        ok = df_fail(s, "invalid stored output");
        break;
      }
      if (ownership_field(s, &s->policies, (uint32_t)bits) == DF_OUTPUTS) continue;
      df_owned_value next = df_remove(df_borrow(&keep), member);
      df_value_release(&keep);
      keep = next;
      if (!(ok = df_memory(s, df_value_valid(df_borrow(&keep))))) break;
      changed = true;
    }
    if (ok && changed) {
      df_writer w = {0};
      bool present = !df_is_empty(df_borrow(&keep));
      ok = (!present || df_memory(s, df_encode_value(&w, df_borrow(&keep), DF_LOCAL_VALUE_MAX))) &&
           change(s, &changes, df_pair_key(row.key, DF_OUTPUTS), df_written(&w), present);
      df_writer_free(&w);
    }
    df_value_release(&keep);
    if (!ok) break;
  }
  if (ok && changes.size) ok = df_commit(s, &changes, NULL, &ids, NULL);
  df_writer_free(&ids);
  df_boxes_free(&changes);
  return ok;
}
