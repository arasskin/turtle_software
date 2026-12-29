/* An opt-in namespace view. Query results own their membership and borrowed
 * values. The union holds one additional reference per distinct visible key.
 * Only public watches participate, never temporary queries or IPC peers. */
static bool proves_absence(df_view *v, uint64_t key) {
  df_query *q = v->source;
  if (!q || v->ordered)
    return false;
  if (q->all)
    return true;
  if (!q->local)
    return false;
  uint32_t entity = key >> 32, attribute = (uint32_t)key;
  df_entity_group *group = q->entities;
  if (group->entity.variable < 0) {
    uint32_t fixed;
    df_bytes b = group->entity.constant;
    if (df_value_entity(df_encoded(b.data, b.size), &fixed) != DF_OK || fixed != entity)
      return false;
  }
  /* A single unconstrained projection covers its entire column or point.
   * A failed filter, self-reference or join proves nothing about a missing key. */
  if (group->count == 1) {
    df_clause *c = &q->clauses[group->checks[0]];
    if (c->projected && c->attribute == attribute && c->value.variable >= 0 &&
        c->value.variable != c->entity.variable)
      return true;
  }
  /* A projected sibling on a single-subject match proves that the optional
   * pull was evaluated, even when that particular value is missing. */
  for (unsigned i = 0; i < q->pull_count; i++)
    if (q->clauses[q->pulls[i]].attribute == attribute) {
      for (unsigned j = 0; j < q->count; j++)
        if (q->clauses[j].projected && df_view_box(v, df_pair_key(entity, q->clauses[j].attribute)))
          return true;
      break;
    }
  return false;
}

static df_status missing(df_store *s, uint64_t key) {
  bool absent = false;
  for (size_t i = 0; i < s->watches.size; i++) {
    df_view *v = ((df_watch *)s->watches.items[i].value)->result;
    if (df_view_box(v, key))
      return DF_UNKNOWN; /* Published projections disagree. */
    if (!absent)
      absent = proves_absence(v, key);
  }
  return absent ? DF_ABSENT : DF_UNKNOWN;
}

static bool remote_watch(const df_query *q) {
#ifdef DATAFRIEND_IPC
  return q && q->remote_id;
#else
  (void)q;
  return false;
#endif
}

/* Registering a new remote watch can observe a later commit than an older
 * watch awaiting POLL. Never select a winner by iteration order. */
static df_box *agreed(df_store *s, uint64_t key) {
  df_box *box = NULL;
  for (size_t i = 0; i < s->watches.size; i++) {
    df_watch *watch = (df_watch *)s->watches.items[i].value;
    df_view *v = watch->result;
    df_box *candidate = df_view_box(v, key);
    if (candidate) {
      /* A filtered singleton can stay unchanged while the stored set grows.
       * Only complete projections can answer a whole-value store read. */
      df_query *q = v->ordered ? df_range_source(watch) : v->source;
      if (q && q->partial) {
        unsigned type = df_value_type(df_box_ref(candidate));
        if (type == df_integer_value || type == df_reference) {
          uint32_t bits = q->partial;
          while (bits && q->clauses[ct_ctz32(bits)].attribute != (uint32_t)key)
            bits &= bits - 1;
          if (bits) continue;
        }
      }
      if (box && !df_box_equal(candidate, box))
        return NULL;
      box = candidate;
    } else if (remote_watch(v->source) && proves_absence(v, key))
      return NULL;
  }
  return box;
}

static void union_key(df_store *s, uint64_t key) {
  df_view *v = s->view;
  if (v->incomplete)
    return;
  df_box *next = agreed(s, key), *old = df_view_box(v, key);
  if (old == next)
    return;
  if (next) {
    if (!ct_map_put(&v->facts, key, (uintptr_t)next)) {
      /* A cache allocation failure must never roll back a committed edit
       * or expose a partial answer. Explicit fresh reads remain available. */
      v->incomplete = true;
      df_boxes_clear(&v->facts);
      return;
    }
    df_retain(next);
  } else
    ct_map_erase(&v->facts, key);
  df_release(old);
}

void df_union_rebuild(df_store *s) {
  df_view *v = s->view;
  df_boxes_clear(&v->facts);
  v->incomplete = false;
  for (size_t i = 0; i < s->watches.size && !v->incomplete; i++) {
    df_view *source = ((df_watch *)s->watches.items[i].value)->result;
    for (size_t j = 0; j < source->facts.size && !v->incomplete; j++) {
      uint64_t key = source->facts.items[j].key;
      if (!ct_map_get(&v->facts, key))
        union_key(s, key);
    }
  }
}

/* On a remote connection a changed match can also add or withdraw evidence
 * for an absent pull. Reconcile its siblings without walking unrelated rows. */
void df_union_project(df_store *s, df_view *v, uint64_t key) {
  union_key(s, key);
  df_query *q = v->source;
  if (remote_watch(q) && q->local) {
    for (unsigned i = 0; i < q->pull_count; ++i) {
      uint32_t a = q->clauses[q->pulls[i]].attribute;
      if (a != (uint32_t)key)
        union_key(s, df_pair_key(key >> 32, a));
    }
  }
}

void df_union_membership(df_store *s, df_view *v) {
  df_query *q = v->source;
  if (remote_watch(q)) {
    /* A new snapshot can contradict older watches even for keys it omits.
     * Wildcard and unfiltered column coverage can span previously unseen IDs. */
    if (q->all) {
      df_union_rebuild(s);
      return;
    }
    if (q->local && q->entities[0].count == 1) {
      df_clause *c = &q->clauses[q->entities[0].checks[0]];
      if (c->projected && c->value.variable >= 0 && c->value.variable != c->entity.variable) {
        if (c->entity.variable >= 0) {
          df_union_rebuild(s);
          return;
        }
        uint32_t id;
        df_bytes b = c->entity.constant;
        if (df_value_entity(df_encoded(b.data, b.size), &id) == DF_OK)
          union_key(s, df_pair_key(id, c->attribute));
      }
    }
  }
  for (size_t i = 0; i < v->facts.size; i++)
    df_union_project(s, v, v->facts.items[i].key);
}

df_view *df_store_view(df_store *s) {
  if (!s || !df_healthy(s))
    return NULL;
  if (!s->view) {
    s->view = df_view_new(s->scope);
    if (!s->view)
      return NULL;
    s->view->aggregate = s;
    df_union_rebuild(s);
  } else if (s->view->incomplete)
    df_union_rebuild(s);
  return s->view->incomplete ? NULL : s->view;
}

df_status df_store_prefer_view(df_store *s, bool enable) {
  if (!s || (enable && !df_store_view(s)))
    return DF_ERROR;
  s->prefer_view = enable;
  return DF_OK;
}
