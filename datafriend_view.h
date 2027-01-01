/* An opt-in namespace view. Query results own their membership and borrowed
 * values. The union holds one additional reference per distinct visible key.
 * Only public watches participate, never temporary queries or IPC peers. */
static bool datafriend_proves_absence(DatafriendView *v, uint64_t key) {
  DatafriendQuery *q = v->source;
  if (!q || v->ordered)
    return false;
  if (q->all)
    return true;
  if (!q->local)
    return false;
  uint32_t entity = key >> 32, attribute = (uint32_t)key;
  DatafriendEntityGroup *group = q->entities;
  if (group->entity.variable < 0) {
    uint32_t fixed;
    DatafriendBytes b = group->entity.constant;
    if (datafriend_value_entity(datafriend_encoded(b.data, b.size), &fixed) != DF_OK || fixed != entity)
      return false;
  }
  /* A single unconstrained projection covers its entire column or point.
   * A failed filter, self-reference or join proves nothing about a missing key. */
  if (group->count == 1) {
    DatafriendClause *c = &q->clauses[group->checks[0]];
    if (c->projected && c->attribute == attribute && c->value.variable >= 0 &&
        c->value.variable != c->entity.variable)
      return true;
  }
  /* A projected sibling on a single-subject match proves that the optional
   * pull was evaluated, even when that particular value is missing. */
  for (unsigned i = 0; i < q->pull_count; i++)
    if (q->clauses[q->pulls[i]].attribute == attribute) {
      for (unsigned j = 0; j < q->count; j++)
        if (q->clauses[j].projected && datafriend_view_box(v, datafriend_pair_key(entity, q->clauses[j].attribute)))
          return true;
      break;
    }
  return false;
}

static DatafriendStatus datafriend_missing(DatafriendDatabase *s, uint64_t key) {
  bool absent = false;
  for (size_t i = 0; i < s->watches.size; i++) {
    DatafriendView *v = ((DatafriendWatch *)s->watches.items[i].value)->result;
    if (datafriend_view_box(v, key))
      return DF_UNKNOWN; /* Published projections disagree. */
    if (!absent)
      absent = datafriend_proves_absence(v, key);
  }
  return absent ? DF_ABSENT : DF_UNKNOWN;
}

static bool datafriend_remote_watch(const DatafriendQuery *q) {
#ifdef DATAFRIEND_IPC
  return q && q->remote_id;
#else
  (void)q;
  return false;
#endif
}

/* Registering a new remote watch can observe a later commit than an older
 * watch awaiting POLL. Never select a winner by iteration order. */
static DatafriendBox *datafriend_agreed(DatafriendDatabase *s, uint64_t key) {
  DatafriendBox *box = NULL;
  for (size_t i = 0; i < s->watches.size; i++) {
    DatafriendWatch *watch = (DatafriendWatch *)s->watches.items[i].value;
    DatafriendView *v = watch->result;
    DatafriendBox *candidate = datafriend_view_box(v, key);
    if (candidate) {
      /* A filtered singleton can stay unchanged while the stored set grows.
       * Only complete projections can answer a whole-value namespace read. */
      DatafriendQuery *q = v->ordered ? datafriend_range_source(watch) : v->source;
      if (q && q->partial) {
        unsigned type = datafriend_value_type(datafriend_box_ref(candidate));
        if (type == df_integer_value || type == df_reference) {
          uint32_t bits = q->partial;
          while (bits && q->clauses[containers_ctz32(bits)].attribute != (uint32_t)key)
            bits &= bits - 1;
          if (bits) continue;
        }
      }
      if (box && !datafriend_box_equal(candidate, box))
        return NULL;
      box = candidate;
    } else if (datafriend_remote_watch(v->source) && datafriend_proves_absence(v, key))
      return NULL;
  }
  return box;
}

static void datafriend_union_key(DatafriendDatabase *s, uint64_t key) {
  DatafriendView *v = s->view;
  if (v->incomplete)
    return;
  DatafriendBox *next = datafriend_agreed(s, key), *old = datafriend_view_box(v, key);
  if (old == next)
    return;
  if (next) {
    if (!containers_map_put(&v->facts, key, (uintptr_t)next)) {
      /* A cache allocation failure must never roll back a committed edit
       * or expose a partial answer. Explicit fresh reads remain available. */
      v->incomplete = true;
      datafriend_boxes_clear(&v->facts);
      return;
    }
    datafriend_retain(next);
  } else
    containers_map_erase(&v->facts, key);
  datafriend_release(old);
}

void datafriend_union_rebuild(DatafriendDatabase *s) {
  DatafriendView *v = s->view;
  datafriend_boxes_clear(&v->facts);
  v->incomplete = false;
  for (size_t i = 0; i < s->watches.size && !v->incomplete; i++) {
    DatafriendView *source = ((DatafriendWatch *)s->watches.items[i].value)->result;
    for (size_t j = 0; j < source->facts.size && !v->incomplete; j++) {
      uint64_t key = source->facts.items[j].key;
      if (!containers_map_get(&v->facts, key))
        datafriend_union_key(s, key);
    }
  }
}

/* On a remote connection a changed match can also add or withdraw evidence
 * for an absent pull. Reconcile its siblings without walking unrelated rows. */
void datafriend_union_project(DatafriendDatabase *s, DatafriendView *v, uint64_t key) {
  datafriend_union_key(s, key);
  DatafriendQuery *q = v->source;
  if (datafriend_remote_watch(q) && q->local) {
    for (unsigned i = 0; i < q->pull_count; ++i) {
      uint32_t a = q->clauses[q->pulls[i]].attribute;
      if (a != (uint32_t)key)
        datafriend_union_key(s, datafriend_pair_key(key >> 32, a));
    }
  }
}

void datafriend_union_membership(DatafriendDatabase *s, DatafriendView *v) {
  DatafriendQuery *q = v->source;
  if (datafriend_remote_watch(q)) {
    /* A new snapshot can contradict older watches even for keys it omits.
     * Wildcard and unfiltered column coverage can span previously unseen IDs. */
    if (q->all) {
      datafriend_union_rebuild(s);
      return;
    }
    if (q->local && q->entities[0].count == 1) {
      DatafriendClause *c = &q->clauses[q->entities[0].checks[0]];
      if (c->projected && c->value.variable >= 0 && c->value.variable != c->entity.variable) {
        if (c->entity.variable >= 0) {
          datafriend_union_rebuild(s);
          return;
        }
        uint32_t id;
        DatafriendBytes b = c->entity.constant;
        if (datafriend_value_entity(datafriend_encoded(b.data, b.size), &id) == DF_OK)
          datafriend_union_key(s, datafriend_pair_key(id, c->attribute));
      }
    }
  }
  for (size_t i = 0; i < v->facts.size; i++)
    datafriend_union_project(s, v, v->facts.items[i].key);
}

DatafriendView *datafriend_database_view(DatafriendDatabase *s) {
  if (!s || !datafriend_healthy(s))
    return NULL;
  if (!s->view) {
    s->view = datafriend_view_new(s->scope);
    if (!s->view)
      return NULL;
    s->view->aggregate = s;
    datafriend_union_rebuild(s);
  } else if (s->view->incomplete)
    datafriend_union_rebuild(s);
  return s->view->incomplete ? NULL : s->view;
}

DatafriendStatus datafriend_database_prefer_view(DatafriendDatabase *s, bool enable) {
  if (!s || (enable && !datafriend_database_view(s)))
    return DF_ERROR;
  s->prefer_view = enable;
  return DF_OK;
}
