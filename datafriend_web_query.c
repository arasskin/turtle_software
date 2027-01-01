#include "datafriend_web_namespace.h"
DatafriendWebView *datafriend_web_view_new(DatafriendWebScope *scope) {
  DatafriendWebView *v = DATAFRIEND_WEB_CALLOC(1, sizeof(*v));
  if (v) {
    v->refs = 1;
    v->scope = scope;
    ++scope->refs;
    v->reset = true;
  }
  return v;
}
void datafriend_web_view_retain(DatafriendWebView *v) {
  if (v)
    ++v->refs;
}
void datafriend_web_view_release(DatafriendWebView *v) {
  if (!v || --v->refs)
    return;
  datafriend_web_boxes_free(&v->facts);
  containers_map_free(&v->entities);
  containers_map_free(&v->attributes);
  datafriend_web_scope_release(v->scope);
  free(v);
}
bool datafriend_web_view_encode(DatafriendWebDatabase *s, DatafriendWebView *v, DatafriendWebWriter *w) {
  datafriend_web_u32(w, (uint32_t)v->facts.size);
  for (size_t i = 0; i < v->facts.size; ++i) {
    ContainersPair p = v->facts.items[i];
    datafriend_web_u64(w, p.key >> 32);
    datafriend_web_blob(w, datafriend_web_text(datafriend_web_attribute_name((uint32_t)p.key)));
    datafriend_web_blob(w, datafriend_web_box_bytes((DatafriendWebBox *)p.value));
  }
  return datafriend_web_memory(s, !w->failed);
}
DatafriendWebValues *datafriend_web_values_find(DatafriendWebColumn *c, DatafriendWebBytes bytes, uint64_t hash) {
  ContainersPair *p = containers_map_get(&c->values, hash);
  for (DatafriendWebValues *v = p ? (DatafriendWebValues *)p->value : NULL; v; v = v->next)
    if (datafriend_web_equal(datafriend_web_box_bytes(v->value), bytes))
      return v;
  return NULL;
}
void datafriend_web_indexes_free(DatafriendWebDatabase *s) {
  for (size_t a = 0; a < DF_ATTRIBUTE_COUNT; ++a) {
    DatafriendWebColumn *c = &s->columns[a];
    for (size_t i = 0; i < c->values.size; ++i) {
      DatafriendWebValues *v = (DatafriendWebValues *)c->values.items[i].value;
      while (v) {
        DatafriendWebValues *next = v->next;
        datafriend_web_release(v->value);
        containers_map_free(&v->ids);
        free(v);
        v = next;
      }
    }
    containers_map_free(&c->values);
    datafriend_web_boxes_free(&c->entities);
  }
}
bool datafriend_web_index(DatafriendWebDatabase *s, uint64_t key, DatafriendWebBox *next) {
  uint32_t a = (uint32_t)key, id = (uint32_t)(key >> 32);
  DatafriendWebColumn *c = &s->columns[datafriend_web_attribute_index(a)];
  ContainersPair *p = containers_map_get(&c->entities, id);
  if (p) {
    DatafriendWebBox *old = (DatafriendWebBox *)p->value;
    ContainersPair *head = containers_map_get(&c->values, old->hash);
    DatafriendWebValues *previous = NULL, *v = (DatafriendWebValues *)head->value;
    while (!datafriend_web_box_equal(v->value, old)) {
      previous = v;
      v = v->next;
    }
    containers_map_erase(&v->ids, id);
    if (!v->ids.size) {
      if (previous)
        previous->next = v->next;
      else
        head->value = (uintptr_t)v->next;
      datafriend_web_release(v->value);
      containers_map_free(&v->ids);
      free(v);
      if (!head->value)
        containers_map_erase(&c->values, old->hash);
    }
    containers_map_erase(&c->entities, id);
    datafriend_web_release(old);
  }
  if (!next)
    return true;
  DatafriendWebValues *v = datafriend_web_values_find(c, datafriend_web_box_bytes(next), next->hash);
  if (!v) {
    v = DATAFRIEND_WEB_CALLOC(1, sizeof(*v));
    if (!v)
      return datafriend_web_fail(s, "out of memory");
    v->value = datafriend_web_retain(next);
    ContainersPair *head = containers_map_get(&c->values, next->hash);
    v->next = head ? (DatafriendWebValues *)head->value : NULL;
    if (!containers_map_put(&c->values, next->hash, (uintptr_t)v)) {
      datafriend_web_release(v->value);
      free(v);
      return datafriend_web_fail(s, "out of memory");
    }
  }
  if (!datafriend_web_memory(s, containers_map_put(&v->ids, id, 0)))
    return false;
  if (!datafriend_web_memory(s, containers_map_put(&c->entities, id, (uintptr_t)next)))
    return false;
  datafriend_web_retain(next);
  return true;
}
static bool datafriend_web_term_equal(DatafriendWebTerm a, DatafriendWebTerm b) {
  return a.variable == b.variable && (a.variable >= 0 || datafriend_web_equal(a.constant, b.constant));
}
static DatafriendWebTerm datafriend_web_read_term(DatafriendWebReader *r) {
  DatafriendWebTerm t = {-1, {0}};
  unsigned tag = datafriend_web_read8(r);
  if (!tag)
    t.constant = datafriend_web_read_blob(r);
  else if (tag == 1) {
    t.variable = datafriend_web_read8(r);
    if (t.variable >= 64)
      r->failed = true;
  } else
    r->failed = true;
  return t;
}
static bool datafriend_web_reference(DatafriendWebBytes b, uint32_t *id) {
  if (b.size != 9 || b.data[0] != 6)
    return false;
  uint64_t n = datafriend_web_integer(datafriend_web_span(b.data + 1, 8));
  if (n > UINT32_MAX)
    return false;
  *id = (uint32_t)n;
  return true;
}
static unsigned datafriend_web_priority(DatafriendWebClause *c) {
  return c->value.variable < 0 ? 0 : c->bind_value ? 1 : !c->projected ? 2 : 3;
}
static bool datafriend_web_plan(DatafriendWebDatabase *s, DatafriendWebQuery *q) {
  uint32_t n = q->count;
  unsigned uses[64] = {0};
  q->predicate = -1;
  q->entities = DATAFRIEND_WEB_CALLOC(n ? n : 1, sizeof(*q->entities));
  if (!q->entities)
    return datafriend_web_fail(s, "out of memory");
  for (uint32_t i = 0; i < n; ++i) {
    DatafriendWebClause *c = q->clauses + i;
    if (c->entity.variable < 0) {
      uint32_t id;
      if (!datafriend_web_reference(c->entity.constant, &id))
        return datafriend_web_fail(s, "entity constant must be a uint32 reference");
    } else
      ++uses[c->entity.variable];
    if (c->value.variable >= 0)
      ++uses[c->value.variable];
    uint32_t g = 0;
    while (g < q->entity_count && !datafriend_web_term_equal(q->entities[g].entity, c->entity))
      ++g;
    if (g == q->entity_count) {
      q->entities[g].entity = c->entity;
      ++q->entity_count;
    }
    q->entities[g].checks[q->entities[g].count++] = (uint8_t)i;
  }
  for (uint32_t i = 0; i < n; ++i) {
    DatafriendWebClause *c = q->clauses + i;
    c->bind_value = c->value.variable >= 0 && uses[c->value.variable] > 1;
  }
  for (uint32_t i = 0; i < q->entity_count; ++i) {
    DatafriendWebEntityGroup *g = q->entities + i;
    for (unsigned j = 1; j < g->count; ++j) {
      uint8_t at = g->checks[j];
      unsigned k = j;
      while (k && datafriend_web_priority(q->clauses + at) < datafriend_web_priority(q->clauses + g->checks[k - 1])) {
        g->checks[k] = g->checks[k - 1];
        --k;
      }
      g->checks[k] = at;
    }
  }
  q->local = q->entity_count == 1;
  if (q->local && q->entities[0].entity.variable >= 0)
    for (uint32_t i = 0; i < n; ++i)
      if (q->clauses[i].value.variable < 0) {
        q->predicate = (int)i;
        break;
      }
  return true;
}
static bool datafriend_web_compile(DatafriendWebDatabase *s, DatafriendWebQuery *q) {
  DatafriendWebReader r = {datafriend_web_written(&q->key), false};
  unsigned all = datafriend_web_read8(&r);
  q->all = all != 0;
  uint32_t n = datafriend_web_count(&r, 7);
  if (all > 1 || n > 32)
    return datafriend_web_fail(s, "invalid query");
  q->count = n;
  q->clauses = DATAFRIEND_WEB_CALLOC(n ? n : 1, sizeof(*q->clauses));
  if (!q->clauses)
    return datafriend_web_fail(s, "out of memory");
  for (uint32_t i = 0; i < n; ++i) {
    DatafriendWebClause *c = q->clauses + i;
    c->entity = datafriend_web_read_term(&r);
    DatafriendWebBytes a = datafriend_web_read_blob(&r);
    c->attribute = datafriend_web_attribute_id(a.data, a.size);
    c->value = datafriend_web_read_term(&r);
    if (r.failed || !c->attribute)
      return datafriend_web_fail(s, "invalid query term or attribute");
  }
  uint32_t projections = datafriend_web_count(&r, 4);
  if ((all && (n || projections)) || (!all && (!n || !projections)))
    return datafriend_web_fail(s, "invalid query projection");
  for (uint32_t i = 0; i < projections; ++i) {
    uint32_t at = datafriend_web_read32(&r);
    if (at >= n)
      return datafriend_web_fail(s, "invalid projection index");
    q->clauses[at].projected = true;
    q->projected |= UINT32_C(1) << at;
  }
  if (!datafriend_web_end(&r))
    return datafriend_web_fail(s, "invalid query packet");
  return datafriend_web_plan(s, q);
}
/* Registration keys only choose buckets. Literal equality below handles hash
 * collisions; query identity likewise compares its complete serialized bytes. */
static uint64_t datafriend_web_predicate_key(uint32_t a, uint32_t p, uint64_t h) {
  return containers_mix(datafriend_web_pair_key(a, p)) ^ h;
}
static bool datafriend_web_register_route(DatafriendWebDatabase *s, DatafriendWebQuery *q, DatafriendWebClause *c) {
  ContainersMap *map;
  uint64_t key;
  uint32_t predicate = 0;
  DatafriendWebBytes value = {0};
  uint32_t id;
  if (q->predicate >= 0) {
    DatafriendWebClause *p = q->clauses + q->predicate;
    predicate = p->attribute;
    value = p->value.constant;
    map = &s->predicate_routes;
    key = datafriend_web_predicate_key(c->attribute, predicate, datafriend_web_hash(value));
  } else if (c->entity.variable < 0) {
    if (!datafriend_web_reference(c->entity.constant, &id))
      return datafriend_web_fail(s, "invalid compiled entity reference");
    map = &s->fixed_routes;
    key = datafriend_web_pair_key(id, c->attribute);
  } else {
    map = &s->general_routes;
    key = c->attribute;
  }
  ContainersPair *head = containers_map_get(map, key);
  DatafriendWebRoute *route = head ? (DatafriendWebRoute *)head->value : NULL;
  while (route && (route->attribute != c->attribute || route->predicate != predicate ||
                   (predicate && !datafriend_web_equal(datafriend_web_box_bytes(route->value), value))))
    route = route->next;
  if (!route) {
    route = DATAFRIEND_WEB_CALLOC(1, sizeof(*route));
    if (!route)
      return datafriend_web_fail(s, "out of memory");
    route->key = key;
    route->attribute = c->attribute;
    route->predicate = predicate;
    if (predicate) {
      route->value = datafriend_web_box_new(value);
      if (!route->value) {
        free(route);
        return datafriend_web_fail(s, "out of memory");
      }
    }
    route->next = head ? (DatafriendWebRoute *)head->value : NULL;
    if (!containers_map_put(map, key, (uintptr_t)route)) {
      datafriend_web_release(route->value);
      free(route);
      return datafriend_web_fail(s, "out of memory");
    }
    if (predicate) {
      ContainersPair *p =
          containers_map_get(&s->predicate_attributes[datafriend_web_attribute_index(c->attribute)], predicate);
      uintptr_t count = p ? p->value : 0;
      if (!datafriend_web_memory(s, containers_map_put(&s->predicate_attributes[datafriend_web_attribute_index(c->attribute)],
                                   predicate, count + 1))) {
        if (route->next)
          containers_map_get(map, key)->value = (uintptr_t)route->next;
        else
          containers_map_erase(map, key);
        datafriend_web_release(route->value);
        free(route);
        return false;
      }
    }
  }
  for (uint32_t i = 0; i < q->route_count; ++i)
    if (q->routes[i] == route)
      return true;
  if (!datafriend_web_memory(s, containers_map_put(&route->groups, (uintptr_t)q, 0)))
    return false;
  q->routes[q->route_count++] = route;
  return true;
}
static void datafriend_web_query_free(DatafriendWebQuery *q) {
  datafriend_web_writer_free(&q->key);
  free(q->clauses);
  free(q->entities);
  datafriend_web_view_release(q->result);
  containers_map_free(&q->affected);
  free(q);
}
static void datafriend_web_unregister_query(DatafriendWebDatabase *s, DatafriendWebQuery *q) {
  containers_map_erase(&s->wildcard, (uintptr_t)q);
  containers_map_erase(&s->affected, (uintptr_t)q);
  for (uint32_t i = 0; i < q->route_count; ++i) {
    DatafriendWebRoute *r = q->routes[i];
    containers_map_erase(&r->groups, (uintptr_t)q);
    if (r->groups.size)
      continue;
    ContainersMap *map = r->predicate ? &s->predicate_routes : NULL;
    if (!map) { /* General keys fit attr; fixed entity zero deliberately uses a separate map. */
      map = &s->general_routes;
      ContainersPair *p = containers_map_get(map, r->key);
      if (!p || (DatafriendWebRoute *)p->value != r)
        map = &s->fixed_routes;
    }
    ContainersPair *head = containers_map_get(map, r->key);
    DatafriendWebRoute *prev = NULL, *at = (DatafriendWebRoute *)head->value;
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
      ContainersPair *p =
          containers_map_get(&s->predicate_attributes[datafriend_web_attribute_index(r->attribute)], r->predicate);
      if (p && !--p->value)
        containers_map_erase(&s->predicate_attributes[datafriend_web_attribute_index(r->attribute)], r->predicate);
    }
    datafriend_web_release(r->value);
    containers_map_free(&r->groups);
    free(r);
  }
}
static bool datafriend_web_query_subscribe(DatafriendWebDatabase *s, DatafriendWebBytes packet, const DatafriendWebClause *clauses, uint32_t count,
                      bool all, uint64_t *id) {
  if (!datafriend_web_healthy(s))
    return false;
  if (!s->next_view)
    return datafriend_web_fail(s, "view IDs exhausted");
  uint64_t hash = datafriend_web_hash(packet);
  ContainersPair *head = containers_map_get(&s->groups, hash);
  DatafriendWebQuery *q = head ? (DatafriendWebQuery *)head->value : NULL;
  for (; q; q = q->next)
    if (datafriend_web_equal(datafriend_web_written(&q->key), packet)) {
      if (!datafriend_web_memory(s, containers_map_put(&s->views, s->next_view, (uintptr_t)q)))
        return false;
      ++q->owners;
      *id = s->next_view++;
      return true;
    }
  q = DATAFRIEND_WEB_CALLOC(1, sizeof(*q));
  if (!q)
    return datafriend_web_fail(s, "out of memory");
  datafriend_web_append(&q->key, packet.data, packet.size);
  if (!datafriend_web_memory(s, !q->key.failed))
    goto fail;
  if (clauses) {
    q->count = count;
    q->all = all;
    q->clauses = DATAFRIEND_WEB_CALLOC(count ? count : 1, sizeof(*q->clauses));
    if (!datafriend_web_memory(s, q->clauses != NULL))
      goto fail;
    for (uint32_t i = 0; i < count; ++i) {
      q->clauses[i] = clauses[i];
      DatafriendWebTerm *terms[] = {&q->clauses[i].entity, &q->clauses[i].value};
      for (unsigned j = 0; j < 2; ++j)
        if (terms[j]->variable < 0)
          terms[j]->constant.data = q->key.data + (terms[j]->constant.data - packet.data);
      if (q->clauses[i].projected)
        q->projected |= UINT32_C(1) << i;
    }
    if (!datafriend_web_plan(s, q))
      goto fail;
  } else if (!datafriend_web_compile(s, q))
    goto fail;
  q->result = datafriend_web_view_new(s->scope);
  if (!datafriend_web_memory(s, q->result != NULL) || !datafriend_web_evaluate(s, q, false, 0, false))
    goto fail;
  if (q->all && !datafriend_web_memory(s, containers_map_put(&s->wildcard, (uintptr_t)q, 0)))
    goto fail;
  for (uint32_t i = 0; i < q->count; ++i)
    if (!datafriend_web_register_route(s, q, q->clauses + i))
      goto fail;
  if (!datafriend_web_memory(s, containers_map_reserve(&s->views, s->views.size + 1)))
    goto fail;
  head = containers_map_get(&s->groups, hash);
  q->next = head ? (DatafriendWebQuery *)head->value : NULL;
  if (!datafriend_web_memory(s, containers_map_put(&s->groups, hash, (uintptr_t)q)))
    goto fail;
  containers_map_put(&s->views, s->next_view, (uintptr_t)q);
  q->owners = 1;
  *id = s->next_view++;
  return true;
fail:
  datafriend_web_unregister_query(s, q);
  datafriend_web_query_free(q);
  return false;
}
bool datafriend_web_subscribe(DatafriendWebDatabase *s, DatafriendWebBytes packet, uint64_t *id) {
  return datafriend_web_query_subscribe(s, packet, NULL, 0, false, id);
}
bool datafriend_web_subscribe_direct(DatafriendWebDatabase *s, DatafriendWebQuerySpec spec, uint64_t *id) {
  if (spec.count > 32 || (spec.count && !spec.clauses) ||
      (spec.all ? spec.count != 0 : spec.count == 0))
    return datafriend_web_fail(s, "invalid query");
  DatafriendWebClause clauses[32] = {0};
  size_t offsets[32][2] = {{0}};
  DatafriendWebWriter key = {0};
  /* A normalized numeric key deduplicates native queries; constants are stored
   * here once and referenced by compiled clauses. No request decoder involved. */
  datafriend_web_u8(&key, 2);
  datafriend_web_u8(&key, spec.all);
  datafriend_web_u32(&key, (uint32_t)spec.count);
  bool ok = false, projected = spec.all;
  for (size_t i = 0; i < spec.count; ++i) {
    DatafriendWebMatch m = spec.clauses[i];
    if (!datafriend_web_attribute_name(m.attribute)) {
      datafriend_web_fail(s, "unknown shared attribute");
      goto done;
    }
    clauses[i].attribute = m.attribute;
    clauses[i].projected = m.project;
    projected |= m.project;
    datafriend_web_u32(&key, m.attribute);
    datafriend_web_u8(&key, m.project);
    DatafriendWebValue input[] = {m.entity, m.value};
    DatafriendWebTerm *terms[] = {&clauses[i].entity, &clauses[i].value};
    for (unsigned j = 0; j < 2; ++j) {
      int variable = datafriend_web_var_index(input[j]);
      if (variable < -1) {
        datafriend_web_fail(s, "invalid variable");
        goto done;
      }
      terms[j]->variable = variable;
      datafriend_web_u8(&key, (uint8_t)(variable + 1));
      if (variable < 0) {
        size_t length_at = key.size;
        datafriend_web_u32(&key, 0);
        offsets[i][j] = key.size;
        if (!datafriend_web_encode_value(&key, input[j])) {
          datafriend_web_fail(s, "invalid value or out of memory");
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
    datafriend_web_fail(s, "query needs a projection");
    goto done;
  }
  if (!datafriend_web_memory(s, !key.failed))
    goto done;
  for (size_t i = 0; i < spec.count; ++i) {
    clauses[i].entity.constant.data = key.data + offsets[i][0];
    clauses[i].value.constant.data = key.data + offsets[i][1];
  }
  ok = datafriend_web_query_subscribe(s, datafriend_web_written(&key), clauses, (uint32_t)spec.count, spec.all, id);
done:
  datafriend_web_writer_free(&key);
  return ok;
}
void datafriend_web_unsubscribe(DatafriendWebDatabase *s, uint64_t id) {
  ContainersPair *p = containers_map_get(&s->views, id);
  if (!p)
    return;
  DatafriendWebQuery *q = (DatafriendWebQuery *)p->value;
  containers_map_erase(&s->views, id);
  if (--q->owners)
    return;
  datafriend_web_unregister_query(s, q);
  uint64_t hash = datafriend_web_hash(datafriend_web_written(&q->key));
  ContainersPair *head = containers_map_get(&s->groups, hash);
  DatafriendWebQuery *prev = NULL, *at = (DatafriendWebQuery *)head->value;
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
  datafriend_web_query_free(q);
}
void datafriend_web_queries_free(DatafriendWebDatabase *s) {
  while (s->views.size)
    datafriend_web_unsubscribe(s, s->views.items[s->views.size - 1].key);
  containers_map_free(&s->views);
  containers_map_free(&s->groups);
  ContainersMap *maps[] = {&s->general_routes, &s->fixed_routes, &s->predicate_routes};
  for (unsigned j = 0; j < 3; ++j) {
    ContainersMap *m = maps[j];
    for (size_t i = 0; i < m->size; ++i) {
      DatafriendWebRoute *r = (DatafriendWebRoute *)m->items[i].value;
      while (r) {
        DatafriendWebRoute *next = r->next;
        containers_map_free(&r->groups);
        datafriend_web_release(r->value);
        free(r);
        r = next;
      }
    }
    containers_map_free(m);
  }
  for (unsigned a = 0; a < DF_ATTRIBUTE_COUNT; ++a)
    containers_map_free(&s->predicate_attributes[a]);
  containers_map_free(&s->wildcard);
  containers_map_free(&s->affected);
}
static bool datafriend_web_visit(DatafriendWebDatabase *s, ContainersMap *groups, uint32_t entity) {
  for (size_t i = 0; i < groups->size; ++i) {
    DatafriendWebQuery *q = (DatafriendWebQuery *)(uintptr_t)groups->items[i].key;
    if (!q->scheduled) {
      if (!datafriend_web_memory(s, containers_map_put(&s->affected, (uintptr_t)q, 0)))
        return false;
      q->scheduled = true;
    }
    if (q->local && !datafriend_web_memory(s, containers_map_put(&q->affected, entity, 0)))
      return false;
  }
  return true;
}
void datafriend_web_routes_reset(DatafriendWebDatabase *s) {
  for (size_t i = 0; i < s->affected.size; ++i) {
    DatafriendWebQuery *q = (DatafriendWebQuery *)(uintptr_t)s->affected.items[i].key;
    q->scheduled = q->updated = false;
    containers_map_clear(&q->affected);
  }
  containers_map_clear(&s->affected);
}
bool datafriend_web_route_changes(DatafriendWebDatabase *s, const ContainersMap *changes, bool predicates_only) {
  if (!predicates_only && !datafriend_web_visit(s, &s->wildcard, 0))
    return false;
  for (size_t i = 0; i < changes->size; ++i) {
    uint64_t key = changes->items[i].key;
    uint32_t a = (uint32_t)key, e = (uint32_t)(key >> 32);
    ContainersPair *p;
    if (!predicates_only) {
      p = containers_map_get(&s->general_routes, a);
      if (p && !datafriend_web_visit(s, &((DatafriendWebRoute *)p->value)->groups, e))
        return false;
      p = containers_map_get(&s->fixed_routes, key);
      if (p && !datafriend_web_visit(s, &((DatafriendWebRoute *)p->value)->groups, e))
        return false;
    }
    ContainersMap *predicates = &s->predicate_attributes[datafriend_web_attribute_index(a)];
    for (size_t j = 0; j < predicates->size; ++j) {
      uint32_t pred = (uint32_t)predicates->items[j].key;
      DatafriendWebBox *value = datafriend_web_current(s, datafriend_web_pair_key(e, pred));
      if (!value)
        continue;
      p = containers_map_get(&s->predicate_routes, datafriend_web_predicate_key(a, pred, value->hash));
      for (DatafriendWebRoute *r = p ? (DatafriendWebRoute *)p->value : NULL; r; r = r->next)
        if (r->attribute == a && r->predicate == pred && datafriend_web_box_equal(r->value, value) &&
            !datafriend_web_visit(s, &r->groups, e))
          return false;
    }
  }
  return true;
}
typedef struct DatafriendWebEvaluator {
  DatafriendWebDatabase *ns;
  DatafriendWebQuery *query;
  DatafriendWebView *out;
  DatafriendWebBytes bound[64];
  bool bound_set[64];
  uint64_t matched_keys[32];
  DatafriendWebBox *matched_values[32];
  ContainersMap seen;
  bool local, track, changed;
  uint32_t entity;
} DatafriendWebEvaluator;
static bool datafriend_web_resolve(DatafriendWebEvaluator *e, DatafriendWebTerm t, DatafriendWebBytes *out) {
  if (t.variable < 0) {
    *out = t.constant;
    return true;
  }
  if (!e->bound_set[t.variable])
    return false;
  *out = e->bound[t.variable];
  return true;
}
static bool datafriend_web_mark(DatafriendWebEvaluator *e, uint64_t key) {
  return !e->track || (datafriend_web_memory(e->ns, containers_map_put(&e->out->entities, key >> 32, 0)) &&
                       datafriend_web_memory(e->ns, containers_map_put(&e->out->attributes, (uint32_t)key, 0)));
}
static bool datafriend_web_apply(DatafriendWebEvaluator *e, uint64_t key, DatafriendWebBox *value) {
  if (!datafriend_web_memory(e->ns, containers_map_put(&e->seen, key, 0)))
    return false;
  ContainersPair *old = containers_map_get(&e->out->facts, key);
  if (old && datafriend_web_box_equal((DatafriendWebBox *)old->value, value))
    return true;
  if (!datafriend_web_mark(e, key))
    return false;
  if (old) {
    datafriend_web_release((DatafriendWebBox *)old->value);
    old->value = (uintptr_t)datafriend_web_retain(value);
  } else {
    if (!datafriend_web_memory(e->ns, containers_map_put(&e->out->facts, key, (uintptr_t)value)))
      return false;
    datafriend_web_retain(value);
  }
  e->changed = true;
  return true;
}
typedef struct DatafriendWebAccessPath {
  const ContainersMap *ids;
  size_t count;
  bool point;
  uint32_t entity;
} DatafriendWebAccessPath;
static DatafriendWebAccessPath datafriend_web_choose(DatafriendWebEvaluator *e, DatafriendWebEntityGroup *g) {
  DatafriendWebAccessPath path = {NULL, SIZE_MAX, false, 0};
  DatafriendWebBytes b;
  if (datafriend_web_resolve(e, g->entity, &b)) {
    path.point = true;
    if (!datafriend_web_reference(b, &path.entity))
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
  for (unsigned j = 0; j < g->count; ++j) {
    DatafriendWebClause *c = e->query->clauses + g->checks[j];
    DatafriendWebColumn *column = &e->ns->columns[datafriend_web_attribute_index(c->attribute)];
    const ContainersMap *ids = &column->entities;
    if (datafriend_web_resolve(e, c->value, &b)) {
      DatafriendWebValues *v = datafriend_web_values_find(column, b, datafriend_web_hash(b));
      if (!v) {
        path.count = 0;
        return path;
      }
      ids = &v->ids;
    }
    if (ids->size < path.count) {
      path.ids = ids;
      path.count = ids->size;
    }
  }
  return path;
}
static bool datafriend_web_bind(DatafriendWebEvaluator *e, DatafriendWebTerm term, DatafriendWebBytes value, uint8_t added[64], unsigned *count) {
  if (term.variable < 0)
    return datafriend_web_equal(term.constant, value);
  unsigned at = (unsigned)term.variable;
  if (e->bound_set[at])
    return datafriend_web_equal(e->bound[at], value);
  e->bound_set[at] = true;
  e->bound[at] = value;
  added[(*count)++] = (uint8_t)at;
  return true;
}
static bool datafriend_web_walk(DatafriendWebEvaluator *, uint32_t);
static bool datafriend_web_consider(DatafriendWebEvaluator *e, DatafriendWebEntityGroup *g, uint32_t id, uint32_t remaining) {
  uint8_t entity[9] = {6}, added[64];
  unsigned count = 0;
  datafriend_web_store64(entity + 1, id);
  bool matches = datafriend_web_bind(e, g->entity, datafriend_web_span(entity, 9), added, &count), ok = true;
  for (unsigned j = 0; matches && j < g->count; ++j) {
    unsigned at = g->checks[j];
    DatafriendWebClause *c = e->query->clauses + at;
    uint64_t key = datafriend_web_pair_key(id, c->attribute);
    DatafriendWebBox *value = datafriend_web_current(e->ns, key);
    if (!value) {
      matches = false;
      break;
    }
    if (c->value.variable < 0 || c->bind_value)
      matches = datafriend_web_bind(e, c->value, datafriend_web_box_bytes(value), added, &count);
    if (c->projected) {
      e->matched_keys[at] = key;
      e->matched_values[at] = value;
    }
  }
  if (matches)
    ok = datafriend_web_walk(e, remaining);
  for (unsigned i = 0; i < count; ++i)
    e->bound_set[added[i]] = false;
  return ok;
}
static bool datafriend_web_walk(DatafriendWebEvaluator *e, uint32_t remaining) {
  if (!remaining) {
    for (uint32_t i = 0; i < e->query->count; ++i)
      if (e->query->clauses[i].projected && !datafriend_web_apply(e, e->matched_keys[i], e->matched_values[i]))
        return false;
    return true;
  }
  unsigned selected = 0;
  DatafriendWebAccessPath best = {NULL, SIZE_MAX, false, 0};
  for (unsigned i = 0; i < e->query->entity_count; ++i)
    if (remaining & (UINT32_C(1) << i)) {
      DatafriendWebAccessPath p = datafriend_web_choose(e, e->query->entities + i);
      if (!p.count)
        return true;
      if (p.count < best.count) {
        best = p;
        selected = i;
      }
    }
  DatafriendWebEntityGroup *g = e->query->entities + selected;
  remaining &= ~(UINT32_C(1) << selected);
  if (best.point)
    return datafriend_web_consider(e, g, best.entity, remaining);
  for (size_t i = 0; i < best.ids->size; ++i)
    if (!datafriend_web_consider(e, g, (uint32_t)best.ids->items[i].key, remaining))
      return false;
  return true;
}
static bool datafriend_web_local_present(DatafriendWebQuery *q, uint32_t id) {
  for (uint32_t i = 0; i < q->count; ++i)
    if (q->clauses[i].projected &&
        containers_map_get(&q->result->facts, datafriend_web_pair_key(id, q->clauses[i].attribute)))
      return true;
  return false;
}
static bool datafriend_web_prune(DatafriendWebEvaluator *e, uint64_t key) {
  if (containers_map_get(&e->seen, key))
    return true;
  ContainersPair *p = containers_map_get(&e->out->facts, key);
  if (!p)
    return true;
  if (!datafriend_web_mark(e, key))
    return false;
  datafriend_web_release((DatafriendWebBox *)p->value);
  containers_map_erase(&e->out->facts, key);
  e->changed = true;
  return true;
}
bool datafriend_web_evaluate(DatafriendWebDatabase *s, DatafriendWebQuery *q, bool local, uint32_t id, bool track) {
  DatafriendWebEvaluator e = {0};
  e.ns = s;
  e.query = q;
  e.out = q->result;
  e.local = local;
  e.entity = id;
  e.track = track;
  bool had = local && datafriend_web_local_present(q, id), ok = false;
  ContainersMap before = {0};
  if (track && !local)
    for (size_t i = 0; i < e.out->facts.size; ++i)
      if (!datafriend_web_memory(s, containers_map_put(&before, e.out->facts.items[i].key >> 32, 0)))
        goto done;
  if (q->all) {
    for (unsigned a = 0; a < DF_ATTRIBUTE_COUNT; ++a) {
      ContainersMap *m = &s->columns[a].entities;
      for (size_t i = 0; i < m->size; ++i)
        if (!datafriend_web_apply(&e, datafriend_web_pair_key((uint32_t)m->items[i].key, df_attributes[a].id),
                   (DatafriendWebBox *)m->items[i].value))
          goto done;
    }
  } else {
    bool eligible = true;
    if (local && q->entities[0].entity.variable < 0) {
      uint32_t fixed;
      eligible = datafriend_web_reference(q->entities[0].entity.constant, &fixed) && fixed == id;
    }
    if (eligible &&
        !datafriend_web_walk(&e, q->entity_count == 32 ? UINT32_MAX : (UINT32_C(1) << q->entity_count) - 1))
      goto done;
  }
  if (local) {
    for (unsigned i = 0; i < q->count; ++i)
      if (q->clauses[i].projected && !datafriend_web_prune(&e, datafriend_web_pair_key(id, q->clauses[i].attribute)))
        goto done;
    if (track)
      e.out->membership |= had != datafriend_web_local_present(q, id);
  } else {
    for (size_t i = 0; i < e.out->facts.size;) {
      uint64_t key = e.out->facts.items[i].key;
      if (containers_map_get(&e.seen, key)) {
        ++i;
        continue;
      }
      if (!datafriend_web_prune(&e, key))
        goto done;
    }
    if (track && e.changed) {
      ContainersMap after = {0};
      for (size_t i = 0; i < e.out->facts.size; ++i)
        if (!datafriend_web_memory(s, containers_map_put(&after, e.out->facts.items[i].key >> 32, 0))) {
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
  q->updated |= e.changed;
  ok = true;
done:
  containers_map_free(&e.seen);
  containers_map_free(&before);
  return ok;
}
