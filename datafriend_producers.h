/* Included by datafriend_engine.c. A producer owns a set of (entity, attribute) pairs.
 * The edit holds both the pending outputs and their ordinary value writes.
 * A slot survives reallocations and allows interleaved or nested builders. */
static DatafriendProducer datafriend_begin_producer(DatafriendDatabase *s, DatafriendEdit *e, uint32_t entity, uint32_t field) {
  if (!e) return (DatafriendProducer){0};
  if (!s || !s->scoped || (e->ns && e->ns != s) ||
      !datafriend_edit_append(e, entity, field, datafriend_empty(), EDIT_PRODUCER_OPEN)) {
    e->failed = true;
    return (DatafriendProducer){0};
  }
  e->ns = s;
  DatafriendEditItem *item = (DatafriendEditItem *)e->items + e->count - 1;
  item->retained = datafriend_value_retain(datafriend_empty());
  item->deferred = true;
  /* Until sealed the slot has no byte span. Distinguish a reused slot after
   * clear, including a second execution of the same producer entity. */
  item->offset = ++s->producer_token;
  return (DatafriendProducer){s, e, e->count - 1, item->offset};
}
DatafriendProducer datafriend_producer_begin(DatafriendDatabase *s, DatafriendEdit *e, uint32_t entity) {
  return datafriend_begin_producer(s, e, entity, DF_OUTPUTS);
}
DatafriendProducer datafriend_producer_begin_instance(DatafriendDatabase *s, DatafriendEdit *e, uint32_t entity) {
  return datafriend_begin_producer(s, e, entity, DF_INSTANCE_OUTPUTS);
}
static DatafriendEditItem *datafriend_producer_slot(DatafriendProducer p) {
  DatafriendEdit *e = p._edit;
  if (!e || e->failed || e->ns != p._ns || p._slot >= e->count) return NULL;
  DatafriendEditItem *item = (DatafriendEditItem *)e->items + p._slot;
  return item->op == EDIT_PRODUCER_OPEN && item->offset == p._token ? item : NULL;
}
bool datafriend_producer_set(DatafriendProducer p, uint32_t entity, uint32_t attribute, DatafriendValue value) {
  DatafriendEditItem *item = datafriend_producer_slot(p);
  if (!item) return false;
  DatafriendEdit *e = p._edit;
  if (!attribute || datafriend_output_field(attribute) || datafriend_policy_field(attribute)) {
    e->failed = true;
    return false;
  }
  DatafriendValue key = datafriend_output_key(entity, attribute);
  bool add = !datafriend_is_empty(value);
  /* Empty is an omission. Only undo a write if this execution made it. */
  if (!add && !datafriend_contains(datafriend_borrow(&item->retained), key)) return true;
  /* The value may borrow our pending keys. Capture it before mutation,
   * then reacquire the slot in case appending relocated the edit. */
  if (!datafriend_set(e, entity, attribute, value)) return false;
  DatafriendEditItem *items = e->items;
  DatafriendOwnedValue *keys = &items[p._slot].retained;
  if (!(add ? datafriend_insert(keys, key) : datafriend_erase(keys, key))) {
    e->failed = true;
    return false;
  }
  items[e->count - 1].produced = add;
  return true;
}
DatafriendStatus datafriend_producer_pending_outputs(DatafriendProducer p, DatafriendBorrowedValue *keys) {
  if (!keys) return DF_ERROR;
  DatafriendEditItem *item = datafriend_producer_slot(p);
  *keys = item ? datafriend_borrow(&item->retained) : (DatafriendValue){0};
  return item ? DF_OK : DF_ERROR;
}
bool datafriend_producer_apply(DatafriendProducer p) {
  DatafriendEditItem *item = datafriend_producer_slot(p);
  if (!item) return false;
  item->op = EDIT_OUTPUTS;
  item->offset = 0;
  if (datafriend_is_empty(datafriend_borrow(&item->retained))) {
    datafriend_value_release(&item->retained);
    item->deferred = false;
  }
  return true;
}

/* Include cardinality declared in the same edit as the first output. */
static bool datafriend_many_output(DatafriendDatabase *s, const ContainersMap *policies, uint32_t a) {
  return (datafriend_policy_bits(s, policies, a) & POLICY_MANY) != 0;
}

#include "datafriend_instance_outputs.h"

/* Resolve the final owner of every claimed key before touching the namespace.
 * The existing reverse index answers who owns a member now. A producer
 * participating in this edit replaces its entire previous output set. */
static bool datafriend_claim_outputs(DatafriendDatabase *s, ContainersMap *changes, ContainersMap *claims, const ContainersMap *policies,
                          uint32_t producer, DatafriendBox *outputs) {
  DatafriendValue keys = datafriend_box_ref(outputs);
  if (datafriend_value_type(keys) != df_integer_value)
    return datafriend_fail(s, "invalid producer output set");

  DatafriendIterator it = datafriend_each(keys);
  DatafriendValue member;
  while (datafriend_next(&it, &member)) {
    int64_t bits;
    if (datafriend_value_int(member, &bits) != DF_OK)
      return datafriend_fail(s, "invalid producer output key");
    uint64_t key = (uint64_t)bits;
    uint32_t a = (uint32_t)key;
    ContainersPair *write = containers_map_get(changes, key);
    if (!a || datafriend_output_field(a) || datafriend_policy_field(a) || !write || !write->value)
      return datafriend_fail(s, "missing or reserved producer output");
    if (containers_map_get(claims, key))
      return datafriend_fail(s, "two producers claimed the same output");
    uint32_t field = datafriend_ownership_field(s, &s->policies, a);
    DatafriendValues *v = datafriend_integer_rows(datafriend_column_get(s, field), key);
    if (v && (v->ids.size || !containers_map_get(changes, datafriend_pair_key(v->single, field))))
      return datafriend_fail(s, "output belongs to another producer");
    if (!v && datafriend_current(s, key) && datafriend_many_output(s, policies, a))
      return datafriend_fail(s, "cannot claim an ordinary set");
    if (!datafriend_memory(s, containers_map_put(claims, key, producer))) return false;
  }
  return true;
}

/* One logical execution is sent over IPC. Preserve the encoded set when
 * all outputs have the same lifetime, including the usual instance case. */
static bool datafriend_partition_outputs(DatafriendDatabase *s, ContainersMap *changes, const ContainersMap *policies, DatafriendEditItem item) {
  uint64_t key = datafriend_pair_key(item.entity, item.attribute);
  DatafriendBox *box = (DatafriendBox *)containers_map_get(changes, key)->value;
  DatafriendValue keys = box ? datafriend_box_ref(box) : datafriend_empty();
  uint32_t only = 0;
  if (box) {
    DatafriendIterator it = datafriend_each(keys);
    DatafriendValue member;
    while (datafriend_next(&it, &member)) {
      int64_t bits;
      if (datafriend_value_int(member, &bits) != DF_OK) return datafriend_fail(s, "invalid producer key");
      uint32_t field = datafriend_ownership_field(s, policies, (uint32_t)bits);
      if (!field) return datafriend_fail(s, "invalid output lifetime");
      if (item.attribute == DF_INSTANCE_OUTPUTS && field != DF_INSTANCE_OUTPUTS)
        return datafriend_fail(s, "instance producer requires instance attributes");
      only = !only || only == field ? field : UINT32_MAX;
    }
  }
  if (item.attribute == DF_INSTANCE_OUTPUTS) return true;
  if (only != UINT32_MAX) {
    if (only && only != DF_OUTPUTS) {
      if (!datafriend_memory(s, containers_map_put(changes, datafriend_pair_key(item.entity, only), (uintptr_t)box))) return false;
      containers_map_get(changes, key)->value = 0;
    }
    for (uint32_t f = DF_SESSION_OUTPUTS; f <= DF_INSTANCE_OUTPUTS; ++f) {
      uint64_t old = datafriend_pair_key(item.entity, f);
      if (only != f && datafriend_current(s, old) && !datafriend_memory(s, containers_map_put(changes, old, 0))) return false;
    }
    return true;
  }
  DatafriendOwnedValue sets[3];
  for (unsigned i = 0; i < 3; ++i) sets[i] = datafriend_value_retain(datafriend_empty());
  bool ok = false;
  DatafriendIterator it = datafriend_each(keys);
  DatafriendValue member;
  while (datafriend_next(&it, &member)) {
    int64_t bits;
    if (datafriend_value_int(member, &bits) != DF_OK) goto done;
    unsigned i = datafriend_ownership_field(s, policies, (uint32_t)bits) - DF_OUTPUTS;
    if (!datafriend_memory(s, datafriend_insert(&sets[i], member))) goto done;
  }
  for (unsigned i = 0; i < 3; ++i) {
    DatafriendValue set = datafriend_borrow(&sets[i]);
    DatafriendWriter w = {0};
    bool wrote = (datafriend_is_empty(set) || datafriend_memory(s, datafriend_encode_value(&w, set, DF_LOCAL_VALUE_MAX))) &&
                 datafriend_change(s, changes, datafriend_pair_key(item.entity, DF_OUTPUTS+i), datafriend_written(&w), !datafriend_is_empty(set));
    datafriend_writer_free(&w);
    if (!wrote) goto done;
  }
  ok = true;
done:
  for (unsigned i = 0; i < 3; ++i) datafriend_value_release(&sets[i]);
  return ok;
}

/* Expand withdrawals against the latest committed facts, on the writer.
 * A replacement in this edit takes precedence regardless of call order.
 * This also covers deleting the producer entity itself. */
static bool datafriend_plan_outputs(DatafriendDatabase *s, ContainersMap *changes, const DatafriendEdit *edit) {
  ContainersMap claims = {0}, next = {0};
  const ContainersMap *policies = &s->policies;
  bool ok = false;
  if (datafriend_changes_policy(s, changes)) {
    if (!datafriend_index_policy(s, changes, &next, false)) goto done;
    policies = &next;
  }
  const DatafriendEditItem *items = edit->items;
  for (size_t i = 0; i < edit->count; ++i)
    if (items[i].op == EDIT_OUTPUTS && !datafriend_partition_outputs(s, changes, policies, items[i])) goto done;
  size_t n = changes->size;
  for (size_t i = 0; i < n; ++i) {
    ContainersPair p = changes->items[i];
    if (datafriend_output_field((uint32_t)p.key) && p.value &&
        !datafriend_claim_outputs(s, changes, &claims, policies, p.key >> 32, (DatafriendBox *)p.value)) goto done;
  }
  /* Normalization keeps only the last write. Check mixed edits against
   * the original operations so an ordinary addition cannot be lost. */
  for (size_t i = 0; claims.size && i < edit->count; ++i) {
    const DatafriendEditItem *item = &items[i];
    if (item->op != EDIT_SET || item->produced) continue;
    if (containers_map_get(&claims, datafriend_pair_key(item->entity, item->attribute)) &&
        datafriend_many_output(s, policies, item->attribute)) {
      datafriend_fail(s, "ordinary and producer writes to the same set");
      goto done;
    }
  }
  for (size_t i = 0; i < n; ++i) {
    uint64_t key = changes->items[i].key;
    if (!datafriend_output_field((uint32_t)key)) continue;
    DatafriendBox *old = datafriend_current(s, key);
    if (!old) continue;
    DatafriendIterator it = datafriend_each(datafriend_box_ref(old));
    DatafriendValue member;
    while (datafriend_next(&it, &member)) {
      int64_t bits;
      if (datafriend_value_int(member, &bits) != DF_OK) {
        datafriend_fail(s, "invalid stored producer output");
        goto done;
      }
      uint64_t output = (uint64_t)bits;
      if (!containers_map_get(changes, output) && !datafriend_memory(s, containers_map_put(changes, output, 0)))
        goto done;
    }
  }
  ok = true;
done:
  containers_map_free(&next);
  containers_map_free(&claims);
  return ok;
}

/* Older namespaces saved every claim in DF_OUTPUTS, even for memory-only
 * values. On cold open only those expired claims are stale. Preserve
 * durable claims even when their producer is no longer in the program. */
static bool datafriend_upgrade_ownership(DatafriendDatabase *s) {
  if (!s->scoped) return true;
  DatafriendColumn *owners = datafriend_column_get(s, DF_OUTPUTS);
  if (!owners) return true;
  ContainersMap changes = {0};
  DatafriendWriter ids = {0};
  bool ok = true;
  DF_TREE_EACH(&owners->entities, row) {
    DatafriendValue keys = datafriend_box_ref(row.value), member;
    DatafriendIterator it = datafriend_each(keys);
    DatafriendOwnedValue keep = datafriend_value_retain(keys);
    bool changed = false;
    while (datafriend_next(&it, &member)) {
      int64_t bits;
      if (datafriend_value_int(member, &bits) != DF_OK) {
        ok = datafriend_fail(s, "invalid stored output");
        break;
      }
      if (datafriend_ownership_field(s, &s->policies, (uint32_t)bits) == DF_OUTPUTS) continue;
      if (!(ok = datafriend_memory(s, datafriend_erase(&keep, member)))) break;
      changed = true;
    }
    if (ok && changed) {
      DatafriendWriter w = {0};
      bool present = !datafriend_is_empty(datafriend_borrow(&keep));
      ok = (!present || datafriend_memory(s, datafriend_encode_value(&w, datafriend_borrow(&keep), DF_LOCAL_VALUE_MAX))) &&
           datafriend_change(s, &changes, datafriend_pair_key(row.key, DF_OUTPUTS), datafriend_written(&w), present);
      datafriend_writer_free(&w);
    }
    datafriend_value_release(&keep);
    if (!ok) break;
  }
  if (ok && changes.size) ok = datafriend_commit(s, &changes, NULL, &ids, NULL);
  datafriend_writer_free(&ids);
  datafriend_boxes_free(&changes);
  return ok;
}
