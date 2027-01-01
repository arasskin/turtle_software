/* Included by datafriend_producers.h. Only elide writes when every executed producer
 * supplied exactly one scalar write per instance key. An ordinary write can
 * repair an output independently, so compare against the actual facts too.
 * NULL means to apply the complete edit, including on scratch allocation
 * failure. A replica must have the host verify its stream before using this. */
static DatafriendBytes datafriend_item_bytes(const DatafriendEdit *e, const DatafriendEditItem *item) {
  return datafriend_span(item->size ? e->data + item->offset : NULL, item->size);
}
static bool datafriend_scalar_instance(DatafriendDatabase *s, uint32_t a) {
#ifdef DF_INSTANCE_PATCH_ALLOWED
  /* Host-managed fields must go through the host's full write checks even
   * when a worker asks to claim a value that already exists verbatim. */
  if (!DF_INSTANCE_PATCH_ALLOWED(a)) return false;
#endif
  return a && !datafriend_policy_field(a) && !datafriend_output_field(a) &&
         !datafriend_many_output(s, &s->policies, a) && datafriend_ownership_field(s, &s->policies, a) == DF_INSTANCE_OUTPUTS;
}
bool *datafriend_instance_diff(DatafriendDatabase *s, const DatafriendEdit *e, bool patches) {
  const DatafriendEditItem *items = e->items;
  size_t first = 0, pending = 0;
  while (first < e->count && items[first].op != EDIT_OUTPUTS) ++first;
  if (first == e->count || items[first].attribute != DF_INSTANCE_OUTPUTS) return NULL;
  ContainersMap writes = {0};
  bool *skip = DATAFRIEND_CALLOC(e->count, sizeof(*skip));
  if (!skip || !containers_map_reserve(&writes, e->count)) goto fallback;
  for (size_t i = 0; i < e->count; ++i) {
    const DatafriendEditItem *x = items + i;
    if (x->op == EDIT_OUTPUTS) {
      if (x->attribute != DF_INSTANCE_OUTPUTS || x->patch) goto fallback;
    } else {
      if (x->op != EDIT_SET || !x->size || x->size > DF_LOCAL_VALUE_MAX ||
          datafriend_policy_field(x->attribute) || datafriend_output_field(x->attribute)) goto fallback;
      if (x->produced) ++pending;
    }
    if (!containers_map_put(&writes, datafriend_pair_key(x->entity, x->attribute), (uintptr_t)x)) goto fallback;
  }
  if (writes.size != e->count) goto fallback;
  for (size_t i = first; i < e->count; ++i) {
    const DatafriendEditItem *owner = items + i;
    if (owner->op != EDIT_OUTPUTS) continue;
    DatafriendBox *old = datafriend_current(s, datafriend_pair_key(owner->entity, DF_INSTANCE_OUTPUTS));
    DatafriendBytes bytes = datafriend_item_bytes(e, owner);
    bool same = old ? datafriend_equal(datafriend_box_bytes(old), bytes) : !bytes.size;
    if (!same && !patches) goto fallback;
    skip[i] = same;
    DatafriendValue keys = !bytes.size ? datafriend_empty() : same ? datafriend_box_ref(old) : datafriend_encoded(bytes.data, bytes.size);
    if (bytes.size && datafriend_value_type(keys) != df_integer_value) goto fallback;
    if (!same && old) {
      /* A disappearing set-valued output still needs full set protection. */
      DatafriendMemberDiff diff = datafriend_diff_members(datafriend_box_ref(old), keys);
      uint64_t key;
      bool added;
      while (datafriend_next_member_change(&diff, &key, &added))
        if (!added && !datafriend_scalar_instance(s, (uint32_t)key)) goto fallback;
    }
    DatafriendIterator it = datafriend_each(keys);
    DatafriendValue member;
    while (datafriend_next(&it, &member)) {
      int64_t bits;
      if (datafriend_value_int(member, &bits) != DF_OK) goto fallback;
      ContainersPair *p = containers_map_get(&writes, (uint64_t)bits);
      if (!p || !p->value || !pending) goto fallback;
      const DatafriendEditItem *x = (const DatafriendEditItem *)p->value;
      if (!x->produced || !datafriend_scalar_instance(s, x->attribute)) goto fallback;
      p->value = 0;
      --pending;
      DatafriendBox *current = datafriend_current(s, p->key);
      skip[x - items] = current && datafriend_equal(datafriend_box_bytes(current), datafriend_item_bytes(e, x));
    }
  }
  if (pending) goto fallback;
  containers_map_free(&writes);
  return skip;
fallback:
  containers_map_free(&writes);
  free(skip);
  return NULL;
}

/* Only the guarded IPC decoder creates patches. It already merged each
 * sorted patch into a canonical ownership row. Validate the actual changes
 * against the authoritative reverse index before generating withdrawals. */
static bool datafriend_plan_instance_patches(DatafriendDatabase *s, ContainersMap *changes, const DatafriendEdit *e) {
  ContainersMap add = {0}, drop = {0};
  bool ok = false;
  const DatafriendEditItem *items = e->items;
  for (size_t i = 0; i < e->count; ++i) {
    DatafriendEditItem item = items[i];
    if (item.op == EDIT_SET && !datafriend_policy_field(item.attribute) &&
        !datafriend_output_field(item.attribute) && item.size) continue;
    if (item.op != EDIT_OUTPUTS || !item.patch || item.attribute != DF_INSTANCE_OUTPUTS) {
      datafriend_fail(s, "invalid mix of instance patches and ordinary edits");
      goto done;
    }
    uint64_t owner = datafriend_pair_key(item.entity, DF_INSTANCE_OUTPUTS);
    DatafriendBox *old = datafriend_current(s, owner);
    DatafriendBox *next = (DatafriendBox *)containers_map_get(changes, owner)->value;
    DatafriendMemberDiff diff = datafriend_diff_members(old ? datafriend_box_ref(old) : datafriend_empty(),
                                         next ? datafriend_box_ref(next) : datafriend_empty());
    uint64_t key;
    bool added;
    while (datafriend_next_member_change(&diff, &key, &added)) {
      key ^= UINT64_C(1) << 63;
      ContainersMap *m = added ? &add : &drop;
      if (!datafriend_scalar_instance(s, (uint32_t)key) || containers_map_get(m, key)) {
        datafriend_fail(s, "invalid or overlapping instance claims");
        goto done;
      }
      if (!datafriend_memory(s, containers_map_put(m, key, item.entity))) goto done;
    }
  }
  for (size_t i = 0; i < add.size; ++i) {
    uint64_t key = add.items[i].key;
    ContainersPair *write = containers_map_get(changes, key);
    if (!(write ? (DatafriendBox *)write->value : datafriend_current(s, key))) {
      datafriend_fail(s, "missing producer output");
      goto done;
    }
    DatafriendValues *v = datafriend_integer_rows(datafriend_column_get(s, DF_INSTANCE_OUTPUTS), key);
    ContainersPair *release = containers_map_get(&drop, key);
    if (v && (v->ids.size || !release || v->single != release->value)) {
      datafriend_fail(s, "output belongs to another producer");
      goto done;
    }
  }
  for (size_t i = 0; i < drop.size; ++i) {
    uint64_t key = drop.items[i].key;
    if (!containers_map_get(&add, key) && !containers_map_get(changes, key) &&
        !datafriend_memory(s, containers_map_put(changes, key, 0))) goto done;
  }
  ok = true;
done:
  containers_map_free(&add);
  containers_map_free(&drop);
  return ok;
}
