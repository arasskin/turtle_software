/* Attribute descriptors are ordinary local facts. The map is a disposable
 * projection, including for empty columns. Rebuild it before decoding values
 * so neither key order nor the old storage bits determine the result. */
static bool datafriend_policy_valid(DatafriendDatabase *s, const ContainersMap *map, uint32_t a) {
  uint32_t bits = datafriend_policy_bits(s, map, a), type = bits & POLICY_TYPE;
  return !(bits & POLICY_MANY) || type == df_integer_value || type == df_reference ||
         datafriend_fail(s, "many requires an integer or reference attribute");
}
static bool datafriend_policy_put(DatafriendDatabase *s, ContainersMap *map, uint32_t id, uint32_t field, DatafriendValue value) {
  int64_t n;
  if (!id || datafriend_policy_field(id) || datafriend_output_field(id) ||
      datafriend_value_int(value, &n) != DF_OK || n < 1 ||
      n > (field == DF_ATTRIBUTE_TYPE ? df_reference : field == DF_ATTRIBUTE_LIFETIME ? df_instance : 2))
    return datafriend_fail(s, "invalid attribute metadata");
  ContainersPair *entry = containers_map_get(map, id);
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
  return datafriend_memory(s, containers_map_put(map, id, bits));
}

/* Reconstruct descriptors from the five metadata columns only. The temporary
 * map is keyed by (subject, field), so ordering on disk, in a snapshot or
 * within a transaction never determines which attribute receives a policy. */
static bool datafriend_policy_fact(DatafriendDatabase *s, ContainersMap *facts, uint64_t key, DatafriendValue value) {
  int64_t n;
  if (datafriend_value_type(value) != df_integer_value || datafriend_value_int(value, &n) != DF_OK || n < 1 || n > UINT32_MAX)
    return datafriend_fail(s, "invalid schema value");
  return datafriend_memory(s, containers_map_put(facts, key, (uintptr_t)n));
}

static bool datafriend_project_policy(DatafriendDatabase *s, ContainersMap *facts, ContainersMap *map) {
  ContainersPair *version = containers_map_get(facts, DF_SCHEMA_VERSION);
  /* Attribute zero is invalid. Its cache slot records wire-mode activation
   * of a schema and follows the same transactional swap as the policies. */
  if (version && !datafriend_memory(s, containers_map_put(map, 0, 1))) return false;
  for (size_t i = 0; i < facts->size; ++i) {
    ContainersPair p = facts->items[i];
    uint32_t row = p.key >> 32, field = (uint32_t)p.key;
    if (field == DF_SCHEMA_VERSION) {
      if (row || p.value != 1) return datafriend_fail(s, "invalid schema version");
      continue;
    }
    ContainersPair *link = containers_map_get(facts, datafriend_pair_key(row, DF_ATTRIBUTE_ID));
    if (field != DF_ATTRIBUTE_ID && link) continue;
    if (!link) {
      /* Wire namespaces can encode policy directly on a protocol key. */
      ContainersPair *existing = containers_map_get(map, row);
      if (existing && (existing->value & POLICY_DECLARED))
        return datafriend_fail(s, "duplicate attribute policy");
      if (!datafriend_policy_put(s, map, row, field, datafriend_int(p.value))) return false;
      continue;
    }
    uint32_t id = (uint32_t)link->value;
    if (!version || row < DF_SCHEMA_ENTITY_START || containers_map_get(map, id))
      return datafriend_fail(s, "invalid or duplicate attribute ID");
    for (uint32_t a = DF_ATTRIBUTE_LIFETIME; a <= DF_ATTRIBUTE_CARDINALITY; ++a) {
      ContainersPair *v = containers_map_get(facts, datafriend_pair_key(row, a));
      if (!v) return datafriend_fail(s, "incomplete attribute descriptor");
      if (!datafriend_policy_put(s, map, id, a, datafriend_int(v->value))) return false;
    }
    containers_map_get(map, id)->value |= POLICY_DECLARED;
  }
  for (size_t i = 0; i < map->size; ++i)
    if (!datafriend_policy_valid(s, map, (uint32_t)map->items[i].key)) return false;
  return true;
}

static uint32_t datafriend_policy_attribute(DatafriendDatabase *s, ContainersMap *changes, uint32_t row) {
  uint64_t key = datafriend_pair_key(row, DF_ATTRIBUTE_ID);
  ContainersPair *pending = containers_map_get(changes, key);
  DatafriendBox *b = pending ? (DatafriendBox *)pending->value : datafriend_current(s, key);
  int64_t n;
  return b && datafriend_value_int(datafriend_box_ref(b), &n) == DF_OK ? (uint32_t)n : row;
}

static bool datafriend_index_policy(DatafriendDatabase *s, ContainersMap *changes, ContainersMap *map, bool replay) {
  ContainersMap facts = {0};
  bool ok = false;
  for (uint32_t a = DF_ATTRIBUTE_LIFETIME; a <= DF_SCHEMA_VERSION; ++a) {
    if (!datafriend_policy_field(a)) continue;
    DatafriendColumn *column = datafriend_column_get(s, a);
    if (!column) continue;
    DF_TREE_EACH(&column->entities, fact) {
      if (!datafriend_policy_fact(s, &facts, datafriend_pair_key(fact.key, a), datafriend_box_ref(fact.value))) goto done;
    }
  }
  if (changes) for (size_t i = 0; i < changes->size; ++i) {
    ContainersPair p = changes->items[i];
    uint32_t a = (uint32_t)p.key;
    if (!datafriend_policy_field(a)) continue;
    DatafriendBox *old = datafriend_current(s, p.key);
    if (datafriend_box_equal(old, (DatafriendBox *)p.value)) continue;
    if (!replay && old && (a == DF_ATTRIBUTE_ID || a == DF_SCHEMA_VERSION ||
        ((a == DF_ATTRIBUTE_TYPE || a == DF_ATTRIBUTE_CARDINALITY) &&
         datafriend_current(s, datafriend_pair_key(p.key >> 32, DF_ATTRIBUTE_ID))))) {
      datafriend_fail(s, "attribute identity, type and cardinality are immutable");
      goto done;
    }
    if (p.value) {
      if (!datafriend_policy_fact(s, &facts, p.key, datafriend_box_ref((DatafriendBox *)p.value))) goto done;
    } else containers_map_erase(&facts, p.key);
  }
  if (!datafriend_project_policy(s, &facts, map)) goto done;
  if (changes && !replay) for (size_t i = 0; i < changes->size; ++i) {
    ContainersPair p = changes->items[i];
    uint32_t a = (uint32_t)p.key, row = p.key >> 32;
    if (!datafriend_policy_field(a) || a == DF_SCHEMA_VERSION || datafriend_box_equal(datafriend_current(s, p.key), (DatafriendBox *)p.value)) continue;
    if (!p.value) {
      datafriend_fail(s, "cannot remove attribute metadata");
      goto done;
    }
    if ((!s->wire_keys || containers_map_get(map, 0)) && !containers_map_get(&facts, datafriend_pair_key(row, DF_ATTRIBUTE_ID))) {
      datafriend_fail(s, "missing descriptor ID");
      goto done;
    }
  }
  ok = true;
done:
  containers_map_free(&facts);
  return ok;
}

static bool datafriend_load_policy(DatafriendDatabase *s, MDB_txn *tx) {
  containers_map_clear(&s->policies);
  if (!s->scoped) return true;
  MDB_cursor *cursor = NULL;
  if (!datafriend_check(s, mdb_cursor_open(tx, s->local, &cursor))) return false;
  ContainersMap facts = {0};
  MDB_val v;
  LittlebearRecordId id = 0;
  bool ok = false;
  for (MDB_cursor_op op = s->namespace_id ? MDB_SET_RANGE : MDB_FIRST;; op = MDB_NEXT) {
    int rc = datafriend_disk_next(cursor, s->namespace_id, op, &id, &v);
    if (rc) {
      ok = datafriend_check(s, rc == MDB_NOTFOUND ? 0 : rc);
      break;
    }
    uint64_t key = datafriend_primary(id);
    if (!datafriend_policy_field((uint32_t)key)) continue;
    DatafriendBytes bytes;
    if (!datafriend_record_decode(s, id, datafriend_span(v.mv_data, v.mv_size), &bytes) ||
        !datafriend_policy_fact(s, &facts, key, datafriend_encoded(bytes.data, bytes.size)))
      break;
  }
  mdb_cursor_close(cursor);
  if (ok) ok = datafriend_project_policy(s, &facts, &s->policies);
  containers_map_free(&facts);
  return ok;
}

#ifndef DF_PROTOCOL_ATTRIBUTE
#define DF_PROTOCOL_ATTRIBUTE(s, a) false
#endif
static bool datafriend_value_fits(DatafriendDatabase *s, uint32_t a, DatafriendBox *box, bool writing) {
  uint32_t bits = datafriend_policy_bits(s, &s->policies, a);
  if (writing && box && s->scoped && !(bits & POLICY_DECLARED) && !datafriend_policy_field(a) &&
      !datafriend_output_field(a) && !DF_PROTOCOL_ATTRIBUTE(s, a) &&
      (!s->wire_keys || containers_map_get(&s->policies, 0)))
    return datafriend_fail(s, "attribute missing from schema");
  if (!box) return true;
  if (box->size > datafriend_attribute_limit(s, a))
    return datafriend_fail(s, "oversized value for attribute distribution");
  uint32_t type = bits & POLICY_TYPE;
  if (!type) return true;
  DatafriendValue value = datafriend_box_ref(box);
  if (datafriend_value_type(value) != type)
    return datafriend_fail(s, "value conflicts with attribute type");
  return (bits & POLICY_MANY) || datafriend_value_count(value) == 1 ||
         datafriend_fail(s, "multiple members on a single-valued attribute");
}

/* Prepare against the final edit, regardless of operation order. Expand an
 * actual policy change into the affected column only. Explicit writes and
 * removals in this same edit always take precedence. */
static bool datafriend_changes_policy(DatafriendDatabase *s, ContainersMap *changes) {
  if (s->scoped) for (size_t i = 0; i < changes->size; ++i) {
    ContainersPair p = changes->items[i];
    if (datafriend_policy_field((uint32_t)p.key) && !datafriend_box_equal(datafriend_current(s, p.key), (DatafriendBox *)p.value))
      return true;
  }
  return false;
}

static bool datafriend_plan_policy(DatafriendDatabase *s, ContainersMap *changes, ContainersMap *previous, bool replay) {
  if (!datafriend_changes_policy(s, changes)) return true;
  ContainersMap next = {0};
  if (!datafriend_index_policy(s, changes, &next, replay)) goto fail;
  for (size_t i = 0; !replay && i < next.size; ++i) {
    uint32_t a = (uint32_t)next.items[i].key;
    if (!a || datafriend_policy_bits(s, &s->policies, a) == next.items[i].value) continue;
    DatafriendColumn *column = datafriend_column_get(s, a);
    if (!column) continue;
    DF_TREE_EACH(&column->entities, fact) {
      uint64_t key = datafriend_pair_key((uint32_t)fact.key, a);
      if (containers_map_get(changes, key)) continue;
      if (!datafriend_memory(s, containers_map_put(changes, key, (uintptr_t)fact.value))) goto fail;
      datafriend_retain(fact.value);
    }
  }
  *previous = s->policies;
  s->policies = next;
  s->prior_policies = previous;
  return true;
fail:
  containers_map_free(&next);
  return false;
}

static void datafriend_finish_policy(DatafriendDatabase *s, bool ok) {
  if (!s->prior_policies) return;
  if (ok) containers_map_free(s->prior_policies);
  else {
    containers_map_free(&s->policies);
    s->policies = *s->prior_policies;
  }
  s->prior_policies = NULL;
}
