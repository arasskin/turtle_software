#include "datafriend_namespace.h"
DatafriendView *datafriend_view_new(DatafriendDatabaseInfo *scope) {
  DatafriendView *v = DATAFRIEND_CALLOC(1, sizeof(*v));
  if (v) {
    v->refs = 1;
    v->scope = scope;
    ++scope->refs;
    v->reset = true;
  }
  return v;
}
void datafriend_view_retain(DatafriendView *v) {
  if (v)
    ++v->refs;
}
void datafriend_view_release(DatafriendView *v) {
  if (!v || --v->refs)
    return;
  if (v->ordered) {
    datafriend_entities_free(v->ordered);
    free(v->ordered);
  }
  datafriend_boxes_free(&v->facts);
  containers_map_free(&v->entities);
  containers_map_free(&v->attributes);
  datafriend_database_info_release(v->scope);
  free(v);
}
bool datafriend_view_encode(DatafriendDatabase *s, DatafriendView *v, DatafriendWriter *w) {
  datafriend_u32(w, (uint32_t)v->facts.size);
  for (size_t i = 0; i < v->facts.size; ++i) {
    ContainersPair p = v->facts.items[i];
    datafriend_u64(w, p.key >> 32);
    datafriend_u32(w, (uint32_t)p.key);
    datafriend_blob(w, datafriend_box_bytes((DatafriendBox *)p.value));
  }
  return datafriend_memory(s, !w->failed);
}
#include "datafriend_radix_edit.h"
void datafriend_indexes_free(DatafriendDatabase *s) {
  datafriend_directory_release(&s->columns);
}
DatafriendValues *datafriend_values_find(DatafriendColumn *c, DatafriendBytes bytes, uint64_t hash) {
  for (DatafriendValues *v = datafriend_tree_get(&c->values, hash); v; v = v->next)
    if (datafriend_equal(datafriend_box_bytes(v->value), bytes))
      return v;
  return NULL;
}
/* The forward and reverse indexes each own one reference to a box.
 * A mapped host also owns the corresponding arena descriptor. */
static bool datafriend_group_init(DatafriendValues *v, DatafriendMapping *m, DatafriendBox *box) {
  v->refs = 1;
  v->ids.mapping = m;
  if (m) {
    DatafriendIndexGroup *g = datafriend_record_new(m, sizeof(*g), v, &v->offset);
    if (!g) return false;
    g->value = m->writer->value(m, box, true);
    if (!g->value) {
      m->writer->release(m, g);
      return false;
    }
  }
  v->value = datafriend_retain(box);
  return true;
}
static void datafriend_group_link(DatafriendMapping *m, DatafriendSlot *bucket, DatafriendValues *prev, DatafriendValues *v) {
  if (prev) {
    prev->next = v;
    datafriend_values_update(prev);
  } else {
    bucket->link = datafriend_leaf_link(m, DF_VALUES_TREE, v);
  }
}
/* Equal hashes still require full box equality. Clone only the visited
 * prefix of a shared collision chain, retaining the untouched suffix. */
static bool datafriend_update_group(DatafriendColumn *c, uint32_t id, DatafriendBox *box, bool add) {
  DatafriendMapping *m = c->values.mapping;
  DatafriendSlot *bucket = datafriend_tree_write(&c->values, box->hash, NULL, DF_VALUES_TREE);
  if (!bucket)
    return false;
  DatafriendValues *first = datafriend_leaf(&c->values, bucket);
  DatafriendValues *prev = NULL, *v = first;
  while (v) {
    if (v->refs > 1) {
      DatafriendValues *copy = DATAFRIEND_MALLOC(sizeof(*copy));
      if (!copy)
        return false;
      *copy = *v;
      if (!datafriend_group_init(copy, m, v->value)) {
        free(copy);
        return false;
      }
      datafriend_node_hold(m, copy->ids.root);
      if (copy->next)
        ++copy->next->refs;
      --v->refs;
      v = copy;
      datafriend_values_update(v);
      datafriend_group_link(m, bucket, prev, v);
      if (!prev) first = v;
    }
    if (datafriend_box_equal(v->value, box))
      break;
    prev = v;
    v = v->next;
  }
  if (!v) {
    if (!add || !(v = DATAFRIEND_CALLOC(1, sizeof(*v))) || !datafriend_group_init(v, m, box)) {
      free(v);
      if (!bucket->link)
        datafriend_tree_erase(&c->values, box->hash);
      return false;
    }
    v->single = id;
    v->next = first;
    datafriend_group_link(m, bucket, NULL, v);
  } else if (add) {
    static char member;
    if (!v->ids.size && !datafriend_tree_write(&v->ids, v->single, &member, DF_IDS_TREE))
      return false;
    if (!datafriend_tree_write(&v->ids, id, &member, DF_IDS_TREE))
      return false;
  } else if (v->ids.size) {
    if (!datafriend_tree_write(&v->ids, id, NULL, DF_IDS_TREE))
      return false;
    datafriend_tree_erase(&v->ids, id);
    if (v->ids.size == 1) {
      DatafriendCursor it = {0};
      datafriend_tree_next(&v->ids, &it);
      v->single = (uint32_t)it.key;
      datafriend_node_drop(m, v->ids.root, DF_IDS_TREE);
      v->ids = (DatafriendTree){.mapping = m};
    }
  } else {
    datafriend_group_link(m, bucket, prev, v->next);
    v->next = NULL;
    datafriend_values_drop(v);
    if (!bucket->link)
      datafriend_tree_erase(&c->values, box->hash);
    return true;
  }
  datafriend_values_update(v);
  return true;
}
/* Packed members use the same scalar bytes as standalone facts, including
 * the original sign of integers. The span lives until the next advance. */
typedef struct {
  DatafriendIterator it;
  uint8_t bytes[9];
} DatafriendMemberCursor;
static bool datafriend_member_next(DatafriendMemberCursor *m, DatafriendBytes *out) {
  DatafriendValue member;
  int64_t bits;
  if (!datafriend_next(&m->it, &member) || datafriend_value_int(member, &bits) != DF_OK) return false;
  m->bytes[0] = datafriend_value_type(member);
  datafriend_store64(m->bytes + 1, (uint64_t)bits);
  *out = datafriend_span(m->bytes, 9);
  return true;
}

/* The forward index keeps one packed value. Keep its exact reverse lookup
 * and add scalar postings for the members. Reuse existing group boxes and
 * touch only the symmetric difference when replacing two sets. */
static bool datafriend_index_members(DatafriendDatabase *s, DatafriendColumn *c, uint32_t id,
                          DatafriendValue before, DatafriendValue after) {
  DatafriendMemberDiff diff = datafriend_diff_members(before, after);
  uint64_t key;
  bool add;
  while (datafriend_next_member_change(&diff, &key, &add)) {
    uint8_t data[9];
    datafriend_scalar_bytes(data, datafriend_value_type(add ? after : before), key);
    DatafriendBytes bytes = datafriend_span(data, sizeof(data));
    DatafriendValues *group = datafriend_values_find(c, bytes, datafriend_hash(bytes));
    DatafriendBox *box = group ? datafriend_retain(group->value) :
                  c->values.mapping ? datafriend_fact_box(s, bytes) : datafriend_box_new(bytes);
    if (!box) return false;
    bool ok = datafriend_update_group(c, id, box, add);
    datafriend_release(box);
    if (!ok) return false;
  }
  return true;
}
static bool datafriend_index_groups(DatafriendDatabase *s, DatafriendColumn *c, uint32_t id, DatafriendBox *old, DatafriendBox *next) {
  /* Short encoded scalars cannot contain multiple members. */
  if ((!old || old->size <= 9) && (!next || next->size <= 9))
    return (!old || datafriend_update_group(c, id, old, false)) &&
           (!next || datafriend_update_group(c, id, next, true));
  DatafriendValue before = old ? datafriend_box_ref(old) : datafriend_empty();
  DatafriendValue after = next ? datafriend_box_ref(next) : datafriend_empty();
  if (datafriend_value_count(before) < 2) before = datafriend_empty();
  if (datafriend_value_count(after) < 2) after = datafriend_empty();
  return (!old || datafriend_update_group(c, id, old, false)) &&
         datafriend_index_members(s, c, id, before, after) &&
         (!next || datafriend_update_group(c, id, next, true));
}
/* Install the forward leaf last. Even if a reverse path allocation fails,
 * the forward index remains an exact source for a private retry. */
static bool datafriend_index_write(DatafriendDatabase *s, uint64_t key, DatafriendBox *next) {
  uint32_t a = (uint32_t)key, id = (uint32_t)(key >> 32);
  if (!next && !datafriend_current(s, key))
    return true;
  DatafriendColumn *c = datafriend_column_write(s, a);
  if (!c) return false;
  DatafriendMapping *m = c->entities.mapping;
  DatafriendSlot *p = datafriend_tree_write(&c->entities, id, NULL, DF_ENTITIES_TREE);
  if (!p) return false;
  DatafriendBox *old = datafriend_leaf(&c->entities, p);
  uintptr_t link = m && next ? m->writer->value(m, next, true) : (uintptr_t)next;
  if ((next && !link) || !datafriend_index_groups(s, c, id, old, next)) {
    if (m && link) m->writer->value(m, next, false);
    if (!old) datafriend_tree_erase(&c->entities, id);
    return false;
  }
  if (next) {
    datafriend_retain(next);
    p->link = link;
  } else {
    datafriend_tree_erase(&c->entities, id);
  }
  if (m && old) m->writer->value(m, old, false);
  datafriend_release(old);
  datafriend_column_update(c);
  return true;
}
bool datafriend_index_fact(DatafriendDatabase *s, uint64_t key, DatafriendBox *next) {
  if (datafriend_index_write(s, key, next)) return true;
  DatafriendMapping *m = s->columns.scope[0].mapping;
  if (!m || !m->writer) return datafriend_fail(s, "out of memory");

  /* The arena is bounded. Move only this namespace to private storage.
   * Already published roots stay immutable until the last loan returns. */
  DatafriendDatabase local = {0};
  DF_COLUMNS(s, col) {
    DatafriendColumn *c = col.value;
    if (!c->entities.size && !datafriend_column_ensure(&local, (uint32_t)col.key)) goto failed;
    DF_TREE_EACH(&c->entities, fact) {
      uint64_t current = datafriend_pair_key((uint32_t)fact.key, (uint32_t)col.key);
      if (!datafriend_index_write(&local, current, fact.value)) goto failed;
    }
  }
  if (!datafriend_index_write(&local, key, next)) goto failed;
  datafriend_directory_release(&s->columns);
  s->columns = local.columns;
  return true;
failed:
  datafriend_directory_release(&local.columns);
  return datafriend_fail(s, "out of memory");
}
static bool datafriend_term_equal(DatafriendTerm a, DatafriendTerm b) {
  return a.variable == b.variable && (a.variable >= 0 || datafriend_equal(a.constant, b.constant));
}
static DatafriendTerm datafriend_read_term(DatafriendReader *r) {
  DatafriendTerm t = {-1, {0}};
  unsigned tag = datafriend_read8(r);
  if (!tag)
    t.constant = datafriend_read_blob(r);
  else if (tag == 1) {
    t.variable = datafriend_read8(r);
    if (t.variable >= 64)
      r->failed = true;
  } else
    r->failed = true;
  return t;
}
static bool datafriend_reference(DatafriendBytes b, uint32_t *id) {
  if (b.size != 9 || b.data[0] != 6)
    return false;
  uint64_t n = datafriend_integer(datafriend_span(b.data + 1, 8));
  if (n > UINT32_MAX)
    return false;
  *id = (uint32_t)n;
  return true;
}
static unsigned datafriend_priority(DatafriendClause *c) {
  return c->value.variable < 0 ? 0 : c->bind_value ? 1 : !c->projected ? 2 : 3;
}
static bool datafriend_plan(DatafriendDatabase *s, DatafriendQuery *q) {
  uint32_t n = q->count;
  unsigned uses[64] = {0};
  uint32_t pulls = 0;
  q->predicate = -1;
  q->entities = DATAFRIEND_CALLOC(n ? n : 1, sizeof(*q->entities));
  if (!q->entities)
    return datafriend_fail(s, "out of memory");
  for (uint32_t i = 0; i < n; ++i) {
    DatafriendClause *c = q->clauses + i;
    if (c->entity.variable < 0) {
      uint32_t id;
      if (!datafriend_reference(c->entity.constant, &id))
        return datafriend_fail(s, "entity constant must be a uint32 reference");
    }
    if (c->projected == DF_PULL) {
      pulls |= UINT32_C(1) << i;
      continue;
    }
    if (c->entity.variable >= 0)
      ++uses[c->entity.variable];
    if (c->value.variable >= 0)
      ++uses[c->value.variable];
    uint32_t g = 0;
    while (g < q->entity_count && !datafriend_term_equal(q->entities[g].entity, c->entity))
      ++g;
    if (g == q->entity_count) {
      q->entities[g].entity = c->entity;
      ++q->entity_count;
    }
    q->entities[g].checks[q->entities[g].count++] = (uint8_t)i;
  }
  /* Compute possible partial coverage before counting optional uses.
   * A pull or independent projection of the same pair proves completeness. */
  for (uint32_t i = 0; i < n; ++i) {
    DatafriendClause *c = q->clauses + i;
    if (c->projected != 1 || (c->value.variable >= 0 && uses[c->value.variable] == 1)) continue;
    uint32_t bit = UINT32_C(1) << i;
    q->partial |= bit;
    for (uint32_t j = 0; j < n; ++j) {
      DatafriendClause *other = q->clauses + j;
      if (other->projected && other->attribute == c->attribute && datafriend_term_equal(c->entity, other->entity) &&
          (other->projected == DF_PULL || (other->value.variable >= 0 && uses[other->value.variable] == 1))) {
        q->partial &= ~bit;
        break;
      }
    }
  }
  /* Pulls read from completed matches. They never seed a scan or
   * constrain a binding. Order paths here so clause order is immaterial. */
  if (pulls && !q->entity_count)
    return datafriend_fail(s, "pull needs a required match");
  while (pulls) {
    uint32_t pending = pulls;
    for (uint32_t i = 0; i < n; ++i) {
      uint32_t bit = UINT32_C(1) << i;
      if (!(pulls & bit))
        continue;
      DatafriendClause *c = q->clauses + i;
      int from = c->entity.variable, to = c->value.variable;
      if (to < 0 || uses[to])
        return datafriend_fail(s, "pull requires a fresh output variable");
      if (from >= 0 && !uses[from])
        continue;
      if (from >= 0)
        ++uses[from];
      ++uses[to];
      q->pulls[q->pull_count++] = (uint8_t)i;
      pulls &= ~bit;
    }
    if (pending == pulls)
      return datafriend_fail(s, "unbound or cyclic pull path");
  }
  for (uint32_t i = 0; i < n; ++i) {
    DatafriendClause *c = q->clauses + i;
    c->bind_value = c->value.variable >= 0 && uses[c->value.variable] > 1;
  }
  for (uint32_t i = 0; i < q->entity_count; ++i) {
    DatafriendEntityGroup *g = q->entities + i;
    for (unsigned j = 1; j < g->count; ++j) {
      uint8_t at = g->checks[j];
      unsigned k = j;
      while (k && datafriend_priority(q->clauses + at) < datafriend_priority(q->clauses + g->checks[k - 1])) {
        g->checks[k] = g->checks[k - 1];
        --k;
      }
      g->checks[k] = at;
    }
  }
  /* Choose one path to each subject reachable from a fixed entity.
   * At evaluation time singleton edges can bind exact routes. A branching
   * edge leaves its descendants to the ordinary join and attribute routes. */
  uint64_t subjects = 0;
  for (uint32_t i = 0; i < n; ++i)
    if (q->clauses[i].projected != DF_PULL && q->clauses[i].entity.variable >= 0)
      subjects |= UINT64_C(1) << q->clauses[i].entity.variable;
  uint64_t before;
  do {
    before = q->resolved;
    for (uint32_t i = 0; i < n; ++i) {
      DatafriendClause *c = q->clauses + i;
      int from = c->entity.variable, to = c->value.variable;
      if (to < 0 || (from >= 0 && !(q->resolved & (UINT64_C(1) << from))))
        continue;
      uint64_t bit = UINT64_C(1) << to;
      if ((subjects & bit) && !(q->resolved & bit)) {
        q->steps[q->step_count++] = (uint8_t)i;
        q->resolved |= bit;
      }
    }
  } while (before != q->resolved);
  q->local = q->entity_count == 1;
  for (unsigned i = 0; q->local && i < q->pull_count; ++i)
    q->local = datafriend_term_equal(q->entities[0].entity, q->clauses[q->pulls[i]].entity);
  /* A constant also narrows changes on its own subject in a join.
   * Keep fixed and reference-resolved subjects on their exact routes. */
  for (uint32_t i = 0; i < n; ++i) {
    DatafriendClause *c = q->clauses + i;
    int var = c->entity.variable;
    if (c->value.variable < 0 && var >= 0 && !(q->resolved & (UINT64_C(1) << var))) {
      q->predicate = (int)i;
      break;
    }
  }
  return true;
}
static bool datafriend_compile(DatafriendDatabase *s, DatafriendQuery *q) {
  DatafriendReader r = {datafriend_written(&q->key), false};
  unsigned all = datafriend_read8(&r);
  q->all = all != 0;
  uint32_t n = datafriend_count(&r, 7);
  if (all > 1 || n > 32)
    return datafriend_fail(s, "invalid query");
  q->count = n;
  q->clauses = DATAFRIEND_CALLOC(n ? n : 1, sizeof(*q->clauses));
  if (!q->clauses)
    return datafriend_fail(s, "out of memory");
  for (uint32_t i = 0; i < n; ++i) {
    DatafriendClause *c = q->clauses + i;
    c->entity = datafriend_read_term(&r);
    c->attribute = datafriend_read32(&r);
    c->value = datafriend_read_term(&r);
    if (r.failed || !c->attribute)
      return datafriend_fail(s, "invalid query term or attribute");
  }
  uint32_t projections = datafriend_count(&r, 4);
  if ((all && (n || projections)) || (!all && (!n || !projections)))
    return datafriend_fail(s, "invalid query projection");
  for (uint32_t i = 0; i < projections; ++i) {
    uint32_t at = datafriend_read32(&r);
    if (at >= n)
      return datafriend_fail(s, "invalid projection index");
    q->clauses[at].projected = true;
    q->projected |= UINT32_C(1) << at;
  }
  if (!datafriend_end(&r))
    return datafriend_fail(s, "invalid query packet");
  return datafriend_plan(s, q);
}
/* Registration keys only choose buckets. Literal equality below handles hash
 * collisions; query identity likewise compares its complete serialized bytes. */
static uint64_t datafriend_predicate_key(uint32_t a, uint32_t p, uint64_t h) {
  return containers_mix(datafriend_pair_key(a, p)) ^ h;
}
static bool datafriend_resolved_subject(const DatafriendQuery *q, const DatafriendClause *c) {
  int var = c->entity.variable;
  return var >= 0 && (q->resolved & (UINT64_C(1) << var));
}
static void datafriend_prune_predicates(DatafriendDatabase *s, uint32_t attribute, ContainersMap *predicates) {
  if (predicates && !predicates->size) {
    containers_map_erase(&s->predicate_attributes, attribute);
    containers_map_free(predicates);
    free(predicates);
  }
}
enum { ROUTE_VALUE, ROUTE_PRESENCE, ROUTE_PULL };
static bool datafriend_register_route(DatafriendDatabase *s, DatafriendQuery *q, uint32_t i, uint32_t id, bool branching) {
  DatafriendClause *c = q->clauses + i;
  ContainersMap *map;
  uint64_t key;
  uint32_t predicate = 0;
  DatafriendBytes value = {0};
  if (q->predicate >= 0 && c->entity.variable == q->clauses[q->predicate].entity.variable) {
    DatafriendClause *p = q->clauses + q->predicate;
    predicate = p->attribute;
    value = p->value.constant;
    map = &s->predicate_routes;
    key = datafriend_predicate_key(c->attribute, predicate, datafriend_hash(value));
  } else if (c->entity.variable < 0 || (datafriend_resolved_subject(q, c) && !branching)) {
    if (c->entity.variable < 0 && !datafriend_reference(c->entity.constant, &id))
      return datafriend_fail(s, "invalid compiled entity reference");
    map = &s->fixed_routes;
    key = datafriend_pair_key(id, c->attribute);
  } else {
    map = &s->general_routes;
    key = c->attribute;
  }
  ContainersPair *head = containers_map_get(map, key);
  DatafriendRoute *route = head ? (DatafriendRoute *)head->value : NULL;
  while (route && (route->attribute != c->attribute || route->predicate != predicate ||
                   (predicate && !datafriend_equal(datafriend_box_bytes(route->value), value))))
    route = route->next;
  if (!route) {
    route = DATAFRIEND_CALLOC(1, sizeof(*route));
    if (!route)
      return datafriend_fail(s, "out of memory");
    route->general = map == &s->general_routes;
    route->key = key;
    route->attribute = c->attribute;
    route->predicate = predicate;
    if (predicate) {
      route->value = datafriend_box_new(value);
      if (!route->value) {
        free(route);
        return datafriend_fail(s, "out of memory");
      }
    }
    route->next = head ? (DatafriendRoute *)head->value : NULL;
    if (!containers_map_put(map, key, (uintptr_t)route)) {
      datafriend_release(route->value);
      free(route);
      return datafriend_fail(s, "out of memory");
    }
    if (predicate) {
      ContainersPair *entry = containers_map_get(&s->predicate_attributes, c->attribute);
      ContainersMap *predicates = entry ? (ContainersMap *)entry->value : NULL;
      if (!predicates) {
        predicates = DATAFRIEND_CALLOC(1, sizeof(*predicates));
        if (predicates && !containers_map_put(&s->predicate_attributes, c->attribute, (uintptr_t)predicates)) {
          free(predicates);
          predicates = NULL;
        }
      }
      ContainersPair *p = predicates ? containers_map_get(predicates, predicate) : NULL;
      uintptr_t count = p ? p->value : 0;
      if (!datafriend_memory(s, predicates && containers_map_put(predicates, predicate, count + 1))) {
        datafriend_prune_predicates(s, c->attribute, predicates);
        if (route->next)
          containers_map_get(map, key)->value = (uintptr_t)route->next;
        else
          containers_map_erase(map, key);
        datafriend_release(route->value);
        free(route);
        return false;
      }
    }
  }
  q->routes[i] = route;
  /* Shared routes can only skip work if every use agrees. */
  uintptr_t mode = ROUTE_VALUE;
  if (c->projected == DF_PULL)
    mode = ROUTE_PULL;
  else if (!c->projected && c->value.variable >= 0 && !c->bind_value)
    mode = ROUTE_PRESENCE;
  ContainersPair *existing = containers_map_get(&route->groups, (uintptr_t)q);
  if (existing && existing->value != mode)
    mode = ROUTE_VALUE;
  return datafriend_memory(s, containers_map_put(&route->groups, (uintptr_t)q, mode));
}
static void datafriend_query_free(DatafriendQuery *q) {
#ifdef DATAFRIEND_IPC
  if (q->remote_id)
    datafriend_client_unsubscribe(q);
#endif
  datafriend_writer_free(&q->key);
  free(q->clauses);
  free(q->entities);
  if (q->result)
    q->result->source = NULL;
  datafriend_ranges_free(q);
  datafriend_view_release(q->result);
  containers_map_free(&q->extra_views);
  containers_map_free(&q->affected);
  free(q);
}
static void datafriend_unregister_route(DatafriendDatabase *s, DatafriendQuery *q, uint32_t index) {
  DatafriendRoute *r = q->routes[index];
  if (!r)
    return;
  q->routes[index] = NULL;
  for (uint32_t i = 0; i < q->count; ++i)
    if (q->routes[i] == r)
      return;
  containers_map_erase(&r->groups, (uintptr_t)q);
  if (r->groups.size)
    return;
  ContainersMap *map = r->predicate ? &s->predicate_routes :
                r->general ? &s->general_routes : &s->fixed_routes;
  ContainersPair *head = containers_map_get(map, r->key);
  DatafriendRoute *prev = NULL, *at = (DatafriendRoute *)head->value;
  while (at != r) {
    prev = at;
    at = at->next;
  }
  if (prev)
    prev->next = r->next;
  else
    head->value = (uintptr_t)r->next;
  if (!head->value)
    containers_map_erase(map, r->key);
  if (r->predicate) {
    ContainersPair *entry = containers_map_get(&s->predicate_attributes, r->attribute);
    ContainersMap *predicates = entry ? (ContainersMap *)entry->value : NULL;
    ContainersPair *p = predicates ? containers_map_get(predicates, r->predicate) : NULL;
    if (p && !--p->value)
      containers_map_erase(predicates, r->predicate);
    datafriend_prune_predicates(s, r->attribute, predicates);
  }
  datafriend_release(r->value);
  containers_map_free(&r->groups);
  free(r);
}
static void datafriend_unregister_query(DatafriendDatabase *s, DatafriendQuery *q) {
  containers_map_erase(&s->wildcard, (uintptr_t)q);
  containers_map_erase(&s->affected, (uintptr_t)q);
  for (uint32_t i = 0; i < q->count; ++i)
    datafriend_unregister_route(s, q, i);
}
static bool datafriend_query_subscribe(DatafriendDatabase *s, DatafriendBytes packet, const DatafriendClause *clauses, uint32_t count,
                      bool all, uint64_t *id) {
  if (!datafriend_healthy(s))
    return false;
  if (!s->next_view)
    return datafriend_fail(s, "view IDs exhausted");
  uint64_t hash = datafriend_hash(packet);
  ContainersPair *head = containers_map_get(&s->groups, hash);
  DatafriendQuery *q = head ? (DatafriendQuery *)head->value : NULL;
  for (; q; q = q->next)
    if (datafriend_equal(datafriend_written(&q->key), packet)) {
      if (!datafriend_memory(s, containers_map_reserve(&s->views, s->views.size + 1)))
        return false;
      if (!q->view_id)
        q->view_id = s->next_view;
      else if (!datafriend_memory(s, containers_map_put(&q->extra_views, s->next_view, 0)))
        return false;
      containers_map_put(&s->views, s->next_view, (uintptr_t)q);
      ++q->owners;
      *id = s->next_view++;
      return true;
    }
  q = DATAFRIEND_CALLOC(1, sizeof(*q));
  if (!q)
    return datafriend_fail(s, "out of memory");
  datafriend_append(&q->key, packet.data, packet.size);
  if (!datafriend_memory(s, !q->key.failed))
    goto fail;
  if (clauses) {
    q->count = count;
    q->all = all;
    q->clauses = DATAFRIEND_CALLOC(count ? count : 1, sizeof(*q->clauses));
    if (!datafriend_memory(s, q->clauses != NULL))
      goto fail;
    for (uint32_t i = 0; i < count; ++i) {
      q->clauses[i] = clauses[i];
      DatafriendTerm *terms[] = {&q->clauses[i].entity, &q->clauses[i].value};
      for (unsigned j = 0; j < 2; ++j)
        if (terms[j]->variable < 0)
          terms[j]->constant.data = q->key.data + (terms[j]->constant.data - packet.data);
      if (q->clauses[i].projected)
        q->projected |= UINT32_C(1) << i;
    }
    if (!datafriend_plan(s, q))
      goto fail;
  } else if (!datafriend_compile(s, q))
    goto fail;
  q->ns = s;
  q->result = datafriend_view_new(s->scope);
  if (q->result)
    q->result->source = q;
  if (!datafriend_memory(s, q->result != NULL))
    goto fail;
#ifdef DATAFRIEND_IPC
  if (s->client) {
    if (!datafriend_client_subscribe(q))
      goto fail;
  } else
#endif
  {
    if (!datafriend_evaluate(s, q, false, 0, false))
      goto fail;
    if (q->all && !datafriend_memory(s, containers_map_put(&s->wildcard, (uintptr_t)q, 0)))
      goto fail;
    for (uint32_t i = 0; i < q->count; ++i)
      if (!datafriend_resolved_subject(q, &q->clauses[i]) && !datafriend_register_route(s, q, i, 0, false))
        goto fail;
  }
  if (!datafriend_memory(s, containers_map_reserve(&s->views, s->views.size + 1)))
    goto fail;
  head = containers_map_get(&s->groups, hash);
  q->next = head ? (DatafriendQuery *)head->value : NULL;
  if (!datafriend_memory(s, containers_map_put(&s->groups, hash, (uintptr_t)q)))
    goto fail;
  containers_map_put(&s->views, s->next_view, (uintptr_t)q);
  q->owners = 1;
  q->view_id = s->next_view;
  *id = s->next_view++;
  return true;
fail:
  datafriend_unregister_query(s, q);
  datafriend_query_free(q);
  return false;
}
bool datafriend_wire_subscribe(DatafriendDatabase *s, DatafriendBytes packet, uint64_t *id) {
  return datafriend_query_subscribe(s, packet, NULL, 0, false, id);
}
/* A synchronous scan borrows a single stable source. One temporary value
 * per clause keeps bindings alive across nested joins and pull paths. */
typedef struct DatafriendScan {
  DatafriendRelation rows;
  DatafriendView *out;
  DatafriendWriter bytes;
  DatafriendBox *slots[32];
  bool failed;
} DatafriendScan;
static bool datafriend_scan_query(DatafriendDatabase *, DatafriendQuery *, DatafriendScan *);
static bool datafriend_direct(DatafriendDatabase *s, DatafriendQuerySpec spec, uint64_t *id,
                              DatafriendWriter *saved, DatafriendScan *scan) {
  if (spec.count > 32 || (spec.count && !spec.clauses) ||
      (spec.all ? spec.count != 0 : spec.count == 0))
    return datafriend_fail(s, "invalid query");
  DatafriendClause clauses[32] = {0};
  size_t offsets[32][2] = {{0}};
  DatafriendWriter key = {0};
  /* A normalized numeric key deduplicates native queries; constants are stored
   * here once and referenced by compiled clauses. No request decoder involved. */
  datafriend_u8(&key, 2);
  datafriend_u8(&key, spec.all);
  datafriend_u32(&key, (uint32_t)spec.count);
  bool ok = false, projected = spec.all;
  for (size_t i = 0; i < spec.count; ++i) {
    DatafriendMatch m = spec.clauses[i];
    if (!m.attribute) {
      datafriend_fail(s, "attribute zero is reserved");
      goto done;
    }
    clauses[i].attribute = m.attribute;
    if (m.project > DF_PULL) {
      datafriend_fail(s, "invalid projection mode");
      goto done;
    }
    if (m.project == DF_PULL && !key.failed)
      key.data[0] = 3; /* Older hosts must never interpret pulls as required matches. */
    clauses[i].projected = m.project;
    projected |= m.project != 0;
    datafriend_u32(&key, m.attribute);
    datafriend_u8(&key, m.project);
    DatafriendValue input[] = {m.entity, m.value};
    DatafriendTerm *terms[] = {&clauses[i].entity, &clauses[i].value};
    for (unsigned j = 0; j < 2; ++j) {
      int variable = datafriend_var_index(input[j]);
      if (variable < -1) {
        datafriend_fail(s, "invalid variable");
        goto done;
      }
      terms[j]->variable = variable;
      datafriend_u8(&key, (uint8_t)(variable + 1));
      if (variable < 0) {
        size_t length_at = key.size;
        datafriend_u32(&key, 0);
        offsets[i][j] = key.size;
        if (!datafriend_encode_value(&key, input[j], scan ? DF_LOCAL_VALUE_MAX : datafriend_attribute_limit(s, m.attribute))) {
          datafriend_fail(s, "invalid value or out of memory");
          goto done;
        }
        size_t size = key.size - offsets[i][j];
        terms[j]->constant.size = size;
        for (unsigned k = 0; k < 4; ++k)
          key.data[length_at + k] = (uint8_t)(size >> (24 - 8 * k));
      }
    }
  }
  if (!projected) {
    datafriend_fail(s, "query needs a projection");
    goto done;
  }
  if (!datafriend_memory(s, !key.failed))
    goto done;
  for (size_t i = 0; i < spec.count; ++i) {
    clauses[i].entity.constant.data = key.data + offsets[i][0];
    clauses[i].value.constant.data = key.data + offsets[i][1];
  }
  if (saved || scan) {
    /* Both paths use the native planner without registering watches. */
    DatafriendQuery q = {.clauses = clauses, .count = (uint32_t)spec.count, .all = spec.all};
    ok = datafriend_plan(s, &q);
    if (ok && scan) ok = datafriend_scan_query(s, &q, scan);
    free(q.entities);
    if (ok && saved) {
      *saved = key;
      return true;
    }
  } else
    ok = datafriend_query_subscribe(s, datafriend_written(&key), clauses, (uint32_t)spec.count, spec.all, id);
done:
  datafriend_writer_free(&key);
  return ok;
}
bool datafriend_subscribe_direct(DatafriendDatabase *s, DatafriendQuerySpec spec, uint64_t *id) {
  return datafriend_direct(s, spec, id, NULL, NULL);
}
bool datafriend_query_template(DatafriendDatabase *s, DatafriendQuerySpec spec, DatafriendWriter *saved) {
  return datafriend_direct(s, spec, NULL, saved, NULL);
}
void datafriend_wire_unsubscribe(DatafriendDatabase *s, uint64_t id) {
  ContainersPair *p = containers_map_get(&s->views, id);
  if (!p)
    return;
  DatafriendQuery *q = (DatafriendQuery *)p->value;
  containers_map_erase(&s->views, id);
  if (id == q->view_id)
    q->view_id = 0;
  else
    containers_map_erase(&q->extra_views, id);
  datafriend_query_release(s, q);
}
void datafriend_query_release(DatafriendDatabase *s, DatafriendQuery *q) {
  if (--q->owners)
    return;
  datafriend_unregister_query(s, q);
  uint64_t hash = datafriend_hash(datafriend_written(&q->key));
  ContainersPair *head = containers_map_get(&s->groups, hash);
  DatafriendQuery *prev = NULL, *at = (DatafriendQuery *)head->value;
  while (at != q) {
    prev = at;
    at = at->next;
  }
  if (prev)
    prev->next = q->next;
  else
    head->value = (uintptr_t)q->next;
  if (!head->value)
    containers_map_erase(&s->groups, hash);
  datafriend_query_free(q);
}
void datafriend_queries_free(DatafriendDatabase *s) {
  while (s->views.size)
    datafriend_wire_unsubscribe(s, s->views.items[s->views.size - 1].key);
  containers_map_free(&s->views);
  containers_map_free(&s->groups);
  ContainersMap *maps[] = {&s->general_routes, &s->fixed_routes, &s->predicate_routes};
  for (unsigned j = 0; j < 3; ++j) {
    ContainersMap *m = maps[j];
    for (size_t i = 0; i < m->size; ++i) {
      DatafriendRoute *r = (DatafriendRoute *)m->items[i].value;
      while (r) {
        DatafriendRoute *next = r->next;
        containers_map_free(&r->groups);
        datafriend_release(r->value);
        free(r);
        r = next;
      }
    }
    containers_map_free(m);
  }
  for (size_t a = 0; a < s->predicate_attributes.size; ++a) {
    ContainersMap *predicates = (ContainersMap *)s->predicate_attributes.items[a].value;
    containers_map_free(predicates);
    free(predicates);
  }
  containers_map_free(&s->predicate_attributes);
  containers_map_free(&s->wildcard);
  containers_map_free(&s->affected);
}
static bool datafriend_visit(DatafriendDatabase *s, ContainersMap *groups, uint64_t key, bool replaced) {
  uint32_t entity = (uint32_t)(key >> 32);
  for (size_t i = 0; i < groups->size; ++i) {
    DatafriendQuery *q = (DatafriendQuery *)(uintptr_t)groups->items[i].key;
    /* A replacement preserves presence. An existing fact reachable only
     * through pulls must already be in the result. Insertions still wake
     * missing paths, and a changed parent routes independently. */
    if (replaced && (groups->items[i].value == ROUTE_PRESENCE ||
                     (groups->items[i].value == ROUTE_PULL &&
                      !containers_map_get(&q->result->facts, key))))
      continue;
    if (s->trace && key) {
      DatafriendTraceContext *t = s->trace;
      const ContainersPair *p = containers_map_get(t->changes, key);
      size_t index = (size_t)(p - t->changes->items);
      if (index < t->out->count)
        for (unsigned j = 0; j < t->out->view_count; ++j) {
          DatafriendTraceView *v = &t->out->views[j];
          if (v->view == q->result)
            v->routed[index / 64] |= (uint64_t)1 << (index % 64);
        }
    }
    if (!q->scheduled) {
      if (!datafriend_memory(s, containers_map_put(&s->affected, (uintptr_t)q, 0)))
        return false;
      q->scheduled = true;
    }
    if (q->local && !datafriend_memory(s, containers_map_put(&q->affected, entity, 0)))
      return false;
  }
  return true;
}
void datafriend_routes_reset(DatafriendDatabase *s) {
  for (size_t i = 0; i < s->affected.size; ++i) {
    DatafriendQuery *q = (DatafriendQuery *)(uintptr_t)s->affected.items[i].key;
    q->scheduled = q->updated = false;
    containers_map_clear(&q->affected);
  }
  containers_map_clear(&s->affected);
}
static bool datafriend_visit_predicate(DatafriendDatabase *s, uint64_t key, uint32_t pred, DatafriendBytes bytes, uint64_t hash) {
  uint32_t a = (uint32_t)key;
  ContainersPair *p = containers_map_get(&s->predicate_routes, datafriend_predicate_key(a, pred, hash));
  for (DatafriendRoute *r = p ? (DatafriendRoute *)p->value : NULL; r; r = r->next)
    if (r->attribute == a && r->predicate == pred && datafriend_equal(datafriend_box_bytes(r->value), bytes) &&
        !datafriend_visit(s, &r->groups, key, false)) return false;
  return true;
}
bool datafriend_route_changes(DatafriendDatabase *s, const ContainersMap *changes, bool predicates_only) {
  if (!predicates_only && !datafriend_visit(s, &s->wildcard, 0, false))
    return false;
  for (size_t i = 0; i < changes->size; ++i) {
    uint64_t key = changes->items[i].key;
    uint32_t a = (uint32_t)key, e = (uint32_t)(key >> 32);
    ContainersPair *p;
    if (!predicates_only) {
      p = containers_map_get(&s->general_routes, a);
      if (p && !datafriend_visit(s, &((DatafriendRoute *)p->value)->groups, key,
                      changes->items[i].value && datafriend_current(s, key)))
        return false;
      p = containers_map_get(&s->fixed_routes, key);
      if (p && !datafriend_visit(s, &((DatafriendRoute *)p->value)->groups, key,
                      changes->items[i].value && datafriend_current(s, key)))
        return false;
    }
    ContainersPair *entry = containers_map_get(&s->predicate_attributes, a);
    if (!entry)
      continue;
    ContainersMap *predicates = (ContainersMap *)entry->value;
    for (size_t j = 0; j < predicates->size; ++j) {
      uint32_t pred = (uint32_t)predicates->items[j].key;
      DatafriendBox *value = datafriend_current(s, datafriend_pair_key(e, pred));
      if (!value)
        continue;
      if (!datafriend_visit_predicate(s, key, pred, datafriend_box_bytes(value), value->hash)) return false;
      if (value->size <= 9) continue;
      DatafriendValue set = datafriend_box_ref(value);
      if (datafriend_value_count(set) > 1) {
        DatafriendMemberCursor cursor = {.it = datafriend_each(set)};
        DatafriendBytes bytes;
        while (datafriend_member_next(&cursor, &bytes))
          if (!datafriend_visit_predicate(s, key, pred, bytes, datafriend_hash(bytes))) return false;
      }
    }
  }
  return true;
}
typedef struct DatafriendEvaluator {
  DatafriendScan *scan;
  DatafriendDatabase *ns;
  DatafriendQuery *query;
  DatafriendView *out;
  DatafriendBytes bound[64];
  bool bound_set[64];
  uint64_t matched_keys[32];
  DatafriendBox *matched_values[32];
  DatafriendValue decoded[32]; /* Reuse validated packed sets across join witnesses. */
  DatafriendBytes matched_members[32];
  ContainersMap seen, subsets;
  bool local, track, changed;
  uint32_t entity;
} DatafriendEvaluator;
static DatafriendBox *datafriend_scan_read(DatafriendScan *scan, unsigned slot, uint64_t key) {
  uint32_t id = (uint32_t)(key >> 32);
  if (id >= scan->rows.count || scan->failed) return NULL;
  DatafriendValue value = {0};
  DatafriendStatus rc = scan->rows.get(scan->rows.context, id, (uint32_t)key, &value);
  if (rc == DF_ABSENT) return NULL;
  if (rc == DF_OK && datafriend_is_empty(value)) return NULL;
  scan->bytes.size = 0;
  if (rc != DF_OK || !datafriend_value_type(value) ||
      !datafriend_encode_value(&scan->bytes, value, DF_LOCAL_VALUE_MAX)) {
    scan->failed = true;
    return NULL;
  }
  /* Filters often see long runs of identical values, e.g. unhovered
   * buttons. Reuse an immutable box even if a previous row projected it. */
  DatafriendBytes bytes = datafriend_written(&scan->bytes);
  DatafriendBox *prior = scan->slots[slot];
  if (prior && datafriend_equal(datafriend_box_bytes(prior), bytes)) return prior;
  DatafriendBox *box = datafriend_box_new(bytes);
  if (!box) scan->failed = true;
  datafriend_release(prior);
  scan->slots[slot] = box;
  return box;
}

static bool datafriend_resolve(DatafriendEvaluator *e, DatafriendTerm t, DatafriendBytes *out) {
  if (t.variable < 0) {
    *out = t.constant;
    return true;
  }
  if (!e->bound_set[t.variable])
    return false;
  *out = e->bound[t.variable];
  return true;
}
/* Resolve before the cost-based walk can short-circuit. Register reads
 * of missing attributes too. Recovery repeats this against restored facts. */
static bool datafriend_resolve_references(DatafriendEvaluator *e, bool *eligible) {
  DatafriendQuery *q = e->query;
  uint64_t branching = 0;
  for (unsigned i = 0; i < q->step_count; ++i) {
    DatafriendClause *c = q->clauses + q->steps[i];
    DatafriendBytes subject;
    uint32_t id;
    DatafriendBox *box = NULL;
    uint64_t target = UINT64_C(1) << c->value.variable;
    if (c->entity.variable >= 0 && (branching & (UINT64_C(1) << c->entity.variable))) {
      branching |= target;
      continue;
    }
    if (datafriend_resolve(e, c->entity, &subject) && datafriend_reference(subject, &id))
      box = datafriend_current(e->ns, datafriend_pair_key(id, c->attribute));
    if (box && datafriend_reference(datafriend_box_bytes(box), &id)) {
      e->bound_set[c->value.variable] = true;
      e->bound[c->value.variable] = datafriend_box_bytes(box);
    } else if (box && datafriend_value_type(datafriend_box_ref(box)) == df_reference)
      branching |= target;
    else
      *eligible = false;
  }
  for (uint32_t i = 0; i < q->count; ++i) {
    DatafriendClause *c = q->clauses + i;
    if (!datafriend_resolved_subject(q, c))
      continue;
    DatafriendBytes value;
    uint32_t id = 0;
    bool general = (branching & (UINT64_C(1) << c->entity.variable)) != 0;
    bool known = general || (datafriend_resolve(e, c->entity, &value) && datafriend_reference(value, &id));
    DatafriendRoute *old = q->routes[i];
    if (old && known && old->general == general && old->key == datafriend_pair_key(id, c->attribute))
      continue;
    datafriend_unregister_route(e->ns, q, i);
    if (known && !datafriend_register_route(e->ns, q, i, id, general))
      return false;
  }
  return true;
}
static bool datafriend_mark(DatafriendEvaluator *e, uint64_t key) {
  if (e->track && e->ns->trace) {
    DatafriendEditTrace *t = e->ns->trace->out;
    for (unsigned j = 0; j < t->view_count; ++j) {
      DatafriendTraceView *v = &t->views[j];
      if (v->view != e->out)
        continue;
      v->local = e->local;
      if (v->count < DF_TRACE_RESULTS)
        v->results[v->count++] = key;
      else
        v->truncated = true;
    }
  }
#ifdef DATAFRIEND_IPC
  if (e->track && e->query->subscribers)
    datafriend_host_changed(e->query, key);
#endif
  return !e->track || (datafriend_memory(e->ns, containers_map_put(&e->out->entities, key >> 32, 0)) &&
                       datafriend_memory(e->ns, containers_map_put(&e->out->attributes, (uint32_t)key, 0)));
}
static bool datafriend_apply(DatafriendEvaluator *e, uint64_t key, DatafriendBox *value) {
  if (!datafriend_memory(e->ns, containers_map_put(&e->seen, key, 0)))
    return false;
  ContainersPair *old = containers_map_get(&e->out->facts, key);
  if (old && datafriend_box_equal((DatafriendBox *)old->value, value))
    return true;
  if (!datafriend_mark(e, key) || (e->track && e->query->indexes &&
                        !datafriend_ranges_record(e->query, key, old ? (DatafriendBox *)old->value : NULL)))
    return false;
  if (old) {
    datafriend_release((DatafriendBox *)old->value);
    old->value = (uintptr_t)datafriend_retain(value);
  } else {
    if (!datafriend_memory(e->ns, containers_map_put(&e->out->facts, key, (uintptr_t)value)))
      return false;
    datafriend_retain(value);
  }
  datafriend_union_changed(e->ns, e->out, key);
  e->changed = true;
  return true;
}
typedef struct DatafriendAccessPath {
  const DatafriendTree *ids;
  size_t count;
  bool point;
  uint32_t entity;
} DatafriendAccessPath;
static DatafriendAccessPath datafriend_choose(DatafriendEvaluator *e, DatafriendEntityGroup *g) {
  DatafriendAccessPath path = {NULL, SIZE_MAX, false, 0};
  DatafriendBytes b;
  if (datafriend_resolve(e, g->entity, &b)) {
    path.point = true;
    if (!datafriend_reference(b, &path.entity))
      path.count = 0;
    else
      path.count = 1;
    return path;
  }
  if (e->local) {
    path.point = true;
    path.entity = e->entity;
    path.count = 1;
    return path;
  }
  if (e->scan) {
    path.count = e->scan->rows.count;
    return path;
  }
  for (unsigned j = 0; j < g->count; ++j) {
    DatafriendClause *c = e->query->clauses + g->checks[j];
    DatafriendColumn *column = datafriend_column_get(e->ns, c->attribute);
    if (!column) {
      path.count = 0;
      return path;
    }
    const DatafriendTree *ids = &column->entities;
    if (datafriend_resolve(e, c->value, &b)) {
      DatafriendValues *v = datafriend_values_find(column, b, datafriend_hash(b));
      if (!v) {
        path.count = 0;
        return path;
      }
      if (!v->ids.size)
        return (DatafriendAccessPath){.count = 1, .point = true, .entity = v->single};
      ids = &v->ids;
    }
    if (ids->size < path.count) {
      path.ids = ids;
      path.count = ids->size;
    }
  }
  return path;
}
static bool datafriend_bind(DatafriendEvaluator *e, DatafriendTerm term, DatafriendBytes value, uint8_t added[64], unsigned *count) {
  if (term.variable < 0)
    return datafriend_equal(term.constant, value);
  unsigned at = (unsigned)term.variable;
  if (e->bound_set[at])
    return datafriend_equal(e->bound[at], value);
  e->bound_set[at] = true;
  e->bound[at] = value;
  added[(*count)++] = (uint8_t)at;
  return true;
}
/* A match contributes one member to a projected pair. Accumulate witnesses
 * until the join finishes, then compare the final subset with the live view
 * once. An unconstrained projection or pull already covered the entire pair. */
static bool datafriend_project_match(DatafriendEvaluator *e, unsigned at) {
  uint64_t key = e->matched_keys[at];
  DatafriendBytes bytes = e->matched_members[at];
  if (containers_map_get(&e->seen, key)) return true;
  if (!bytes.size) return datafriend_apply(e, key, e->matched_values[at]);
  ContainersPair *p = containers_map_get(&e->subsets, key);
  DatafriendOwnedValue *set = p ? (DatafriendOwnedValue *)p->value : NULL;
  if (!set) {
    set = DATAFRIEND_MALLOC(sizeof(*set));
    if (!set || !containers_map_put(&e->subsets, key, (uintptr_t)set)) {
      free(set);
      return datafriend_fail(e->ns, "out of memory");
    }
    *set = datafriend_value_retain(datafriend_empty());
  }
  /* Decode to an inline member so a singleton needs no owned byte copy. */
  DatafriendValue member = datafriend_encoded(bytes.data, bytes.size);
  int64_t bits;
  if (datafriend_value_int(member, &bits) != DF_OK) return datafriend_fail(e->ns, "invalid member");
  DatafriendValue key_member = datafriend_value_type(member) == df_reference ? datafriend_entity((uint32_t)bits) : datafriend_int(bits);
  if (!datafriend_insert(set, key_member)) return datafriend_fail(e->ns, "cannot project member");
  return true;
}
static bool datafriend_apply_subsets(DatafriendEvaluator *e) {
  for (size_t i = 0; i < e->subsets.size; ++i) {
    ContainersPair p = e->subsets.items[i];
    if (containers_map_get(&e->seen, p.key)) continue;
    DatafriendValue subset = datafriend_borrow((DatafriendOwnedValue *)p.value);
    DatafriendBox *source = e->scan ? NULL : datafriend_current(e->ns, p.key);
    if (source && datafriend_value_count(subset) == datafriend_value_count(datafriend_box_ref(source))) {
      if (!datafriend_apply(e, p.key, source)) return false;
      continue;
    }
    DatafriendBox *previous = datafriend_view_box(e->out, p.key);
    if (previous && datafriend_equal_values(datafriend_box_ref(previous), subset)) {
      if (!datafriend_apply(e, p.key, previous)) return false;
      continue;
    }
    DatafriendWriter w = {0};
    DatafriendBox *box = datafriend_encode_value(&w, subset, DF_LOCAL_VALUE_MAX)
                      ? datafriend_fact_box(e->ns, datafriend_written(&w)) : NULL;
    datafriend_writer_free(&w);
    if (!box) return datafriend_fail(e->ns, "cannot encode projected members");
    bool ok = datafriend_apply(e, p.key, box);
    datafriend_release(box);
    if (!ok) return false;
  }
  return true;
}
static bool datafriend_walk(DatafriendEvaluator *, uint32_t);
/* Scalar checks and independent projections stay on the straight-line
 * path. Only an unbound variable shared with another clause fans out. */
static bool datafriend_checks(DatafriendEvaluator *e, DatafriendEntityGroup *g, uint32_t id, unsigned start,
                   uint32_t remaining) {
  uint8_t added[64];
  unsigned count = 0;
  bool ok = true;
  for (unsigned j = start; j < g->count; ++j) {
    unsigned at = g->checks[j];
    DatafriendClause *c = e->query->clauses + at;
    uint64_t key = datafriend_pair_key(id, c->attribute);
    DatafriendBox *box = e->scan ? datafriend_scan_read(e->scan, at, key) : datafriend_current(e->ns, key);
    if (!box) {
      ok = !e->scan || !e->scan->failed;
      goto done;
    }
    bool constrained = c->value.variable < 0 || c->bind_value;
    if (e->scan || e->matched_values[at] != box) {
      e->matched_values[at] = box;
      if (constrained && box->size > 9) e->decoded[at] = datafriend_box_ref(box);
    }
    if (c->projected) {
      e->matched_keys[at] = key;
      e->matched_members[at] = (DatafriendBytes){0};
    }
    if (!constrained) continue;
    DatafriendValue value = e->decoded[at];
    if (box->size <= 9 || datafriend_value_count(value) <= 1) {
      if (!datafriend_bind(e, c->value, datafriend_box_bytes(box), added, &count)) goto done;
      continue;
    }
    DatafriendBytes bound;
    if (datafriend_resolve(e, c->value, &bound)) {
      /* A set literal still requests equality with the complete value. */
      if (datafriend_equal(bound, datafriend_box_bytes(box))) continue;
      if (!datafriend_contains(value, datafriend_encoded(bound.data, bound.size))) goto done;
      e->matched_members[at] = bound;
      continue;
    }
    int var = c->value.variable;
    DatafriendMemberCursor cursor = {.it = datafriend_each(value)};
    e->bound_set[var] = true;
    while (ok && datafriend_member_next(&cursor, &e->bound[var])) {
      e->matched_members[at] = e->bound[var];
      ok = datafriend_checks(e, g, id, j + 1, remaining);
    }
    e->bound_set[var] = false;
    goto done;
  }
  ok = datafriend_walk(e, remaining);
done:
  for (unsigned i = 0; i < count; ++i) e->bound_set[added[i]] = false;
  return ok;
}
static bool datafriend_consider(DatafriendEvaluator *e, DatafriendEntityGroup *g, uint32_t id, uint32_t remaining) {
  uint8_t entity[9] = {df_reference}, added[64];
  unsigned count = 0;
  datafriend_store64(entity + 1, id);
  if (!datafriend_bind(e, g->entity, datafriend_span(entity, 9), added, &count)) return true;
  bool ok = datafriend_checks(e, g, id, 0, remaining);
  if (count) e->bound_set[added[0]] = false;
  return ok;
}

/* A pull never constrains the required match. Walk its descendants for each
 * referenced entity independently, without multiplying sibling branches. */
static bool datafriend_pull_one(DatafriendEvaluator *e, const DatafriendClause *c, uint32_t id) {
  uint64_t key = datafriend_pair_key(id, c->attribute);
  DatafriendBox *box = e->scan ? datafriend_scan_read(e->scan, (unsigned)(c - e->query->clauses), key)
                              : datafriend_current(e->ns, key);
  if (!box) return !e->scan || !e->scan->failed;
  if (!datafriend_apply(e, key, box)) return false;
  if (!c->bind_value) return true;
  DatafriendIterator it = datafriend_each(datafriend_box_ref(box));
  DatafriendValue member;
  while (datafriend_next(&it, &member)) {
    uint32_t child;
    if (datafriend_value_entity(member, &child) != DF_OK) continue;
    for (unsigned i = 0; i < e->query->pull_count; ++i) {
      DatafriendClause *next = e->query->clauses + e->query->pulls[i];
      if (next->entity.variable == c->value.variable && !datafriend_pull_one(e, next, child)) return false;
    }
  }
  return true;
}
static bool datafriend_pull(DatafriendEvaluator *e) {
  DatafriendQuery *q = e->query;
  for (unsigned i = 0; i < q->pull_count; ++i) {
    DatafriendClause *c = q->clauses + q->pulls[i];
    DatafriendBytes subject;
    uint32_t id;
    /* Only root pulls have an entity already bound by the required walk. */
    if (datafriend_resolve(e, c->entity, &subject) && datafriend_reference(subject, &id) && !datafriend_pull_one(e, c, id))
      return false;
  }
  return true;
}
static bool datafriend_walk(DatafriendEvaluator *e, uint32_t remaining) {
  if (!remaining) {
    for (uint32_t i = 0; i < e->query->count; ++i)
      if (e->query->clauses[i].projected == 1 &&
          !datafriend_project_match(e, i))
        return false;
    return !e->query->pull_count || datafriend_pull(e);
  }
  unsigned selected = 0;
  DatafriendAccessPath best = {NULL, SIZE_MAX, false, 0};
  for (unsigned i = 0; i < e->query->entity_count; ++i)
    if (remaining & (UINT32_C(1) << i)) {
      DatafriendAccessPath p = datafriend_choose(e, e->query->entities + i);
      if (!p.count)
        return true;
      if (p.count < best.count) {
        best = p;
        selected = i;
      }
    }
  DatafriendEntityGroup *g = e->query->entities + selected;
  remaining &= ~(UINT32_C(1) << selected);
  if (best.point)
    return datafriend_consider(e, g, best.entity, remaining);
  if (e->scan) {
    for (uint32_t i = 0; i < e->scan->rows.count; ++i)
      if (!datafriend_consider(e, g, i, remaining)) return false;
    return true;
  }
  DF_TREE_EACH(best.ids, candidate)
    if (!datafriend_consider(e, g, (uint32_t)candidate.key, remaining))
      return false;
  return true;
}
static bool datafriend_local_present(DatafriendQuery *q, uint32_t id) {
  for (uint32_t i = 0; i < q->count; ++i)
    if (q->clauses[i].projected &&
        containers_map_get(&q->result->facts, datafriend_pair_key(id, q->clauses[i].attribute)))
      return true;
  return false;
}
static bool datafriend_prune(DatafriendEvaluator *e, uint64_t key) {
  if (containers_map_get(&e->seen, key))
    return true;
  ContainersPair *p = containers_map_get(&e->out->facts, key);
  if (!p)
    return true;
  if (!datafriend_mark(e, key) ||
      (e->track && e->query->indexes && !datafriend_ranges_record(e->query, key, (DatafriendBox *)p->value)))
    return false;
  datafriend_release((DatafriendBox *)p->value);
  containers_map_erase(&e->out->facts, key);
  datafriend_union_changed(e->ns, e->out, key);
  e->changed = true;
  return true;
}
static void datafriend_evaluator_free(DatafriendEvaluator *e) {
  for (size_t i = 0; i < e->subsets.size; ++i) {
    DatafriendOwnedValue *set = (DatafriendOwnedValue *)e->subsets.items[i].value;
    datafriend_value_release(set);
    free(set);
  }
  containers_map_free(&e->subsets);
  containers_map_free(&e->seen);
}

static bool datafriend_scan_query(DatafriendDatabase *s, DatafriendQuery *q, DatafriendScan *scan) {
  DatafriendEvaluator e = {.ns = s, .query = q, .out = scan->out, .scan = scan};
  bool ok = true;
  if (q->all) {
    for (size_t i = 0; ok && i < scan->rows.attribute_count; ++i) {
      uint32_t attribute = scan->rows.attributes[i];
      if (!attribute) { ok = false; break; }
      for (uint32_t row = 0; ok && row < scan->rows.count; ++row) {
        uint64_t key = datafriend_pair_key(row, attribute);
        DatafriendBox *box = datafriend_scan_read(scan, 0, key);
        ok = !scan->failed && (!box || datafriend_apply(&e, key, box));
      }
    }
  } else {
    /* Reference routing only serves incremental subscriptions. The normal
     * binding walk also handles references from fixed subjects directly. */
    uint32_t groups = q->entity_count == 32 ? UINT32_MAX : (UINT32_C(1) << q->entity_count) - 1;
    ok = datafriend_walk(&e, groups) && datafriend_apply_subsets(&e);
  }
  datafriend_evaluator_free(&e);
  return ok;
}

DatafriendView *datafriend_relation_query_once(DatafriendRelation rows, DatafriendQuerySpec query) {
  if (!rows.get || (query.all && (!rows.attributes || !rows.attribute_count))) return NULL;
  DatafriendScan scan = {.rows = rows, .out = datafriend_view_empty(NULL, 0)};
  if (!scan.out) return NULL;
  /* The planner uses the namespace for error reporting. No database opens. */
  DatafriendDatabase scratch = {.scope = scan.out->scope};
  bool ok = datafriend_direct(&scratch, query, NULL, NULL, &scan);
  for (unsigned i = 0; i < 32; ++i) datafriend_release(scan.slots[i]);
  datafriend_writer_free(&scan.bytes);
  if (ok) return scan.out;
  datafriend_view_release(scan.out);
  return NULL;
}

bool datafriend_evaluate(DatafriendDatabase *s, DatafriendQuery *q, bool local, uint32_t id, bool track) {
  DatafriendEvaluator e = {0};
  e.ns = s;
  e.query = q;
  e.out = q->result;
  e.local = local;
  e.entity = id;
  e.track = track;
  bool had = local && datafriend_local_present(q, id), ok = false;
  ContainersMap before = {0};
  if (track && !local)
    for (size_t i = 0; i < e.out->facts.size; ++i)
      if (!datafriend_memory(s, containers_map_put(&before, e.out->facts.items[i].key >> 32, 0)))
        goto done;
  if (q->all) {
    DF_COLUMNS(s, column) {
      DatafriendTree *m = &((DatafriendColumn *)column.value)->entities;
      DF_TREE_EACH(m, fact)
        if (!datafriend_apply(&e, datafriend_pair_key((uint32_t)fact.key, (uint32_t)column.key), fact.value))
          goto done;
    }
  } else {
    bool eligible = true;
    if (q->step_count && !datafriend_resolve_references(&e, &eligible))
      goto done;
    if (local && q->entities[0].entity.variable < 0) {
      uint32_t fixed;
      eligible = datafriend_reference(q->entities[0].entity.constant, &fixed) && fixed == id;
    }
    if (eligible &&
        !datafriend_walk(&e, q->entity_count == 32 ? UINT32_MAX : (UINT32_C(1) << q->entity_count) - 1))
      goto done;
  }
  if (!datafriend_apply_subsets(&e)) goto done;
  if (local) {
    for (unsigned i = 0; i < q->count; ++i)
      if (q->clauses[i].projected && !datafriend_prune(&e, datafriend_pair_key(id, q->clauses[i].attribute)))
        goto done;
    if (track)
      e.out->membership |= had != datafriend_local_present(q, id);
  } else {
    for (size_t i = 0; i < e.out->facts.size;) {
      uint64_t key = e.out->facts.items[i].key;
      if (containers_map_get(&e.seen, key)) {
        ++i;
        continue;
      }
      if (!datafriend_prune(&e, key))
        goto done;
    }
    if (track && e.changed) {
      ContainersMap after = {0};
      for (size_t i = 0; i < e.out->facts.size; ++i)
        if (!datafriend_memory(s, containers_map_put(&after, e.out->facts.items[i].key >> 32, 0))) {
          containers_map_free(&after);
          goto done;
        }
      bool same = before.size == after.size;
      for (size_t i = 0; same && i < before.size; ++i)
        same = containers_map_get(&after, before.items[i].key) != NULL;
      e.out->membership |= !same;
      containers_map_free(&after);
    }
  }
  /* Initial population and recovery already deliver a snapshot. Only changes
   * in a tracked transaction should contribute to its notification. */
  q->updated = track && (q->updated || e.changed);
  ok = true;
done:
  datafriend_evaluator_free(&e);
  containers_map_free(&before);
  return ok && (!s->columns.scope[0].mapping || datafriend_healthy(s));
}
