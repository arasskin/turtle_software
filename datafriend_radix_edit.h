/* Private writer for the four index levels. Included by datafriend_query.c. */
typedef enum { DF_COLUMNS_TREE, DF_ENTITIES_TREE, DF_VALUES_TREE, DF_IDS_TREE } DatafriendLeafKind;

static void datafriend_node_drop(DatafriendMapping *, DatafriendNode *, DatafriendLeafKind);
static uint32_t *datafriend_node_count(DatafriendMapping *m, DatafriendNode *n) {
  return m ? m->writer->references(m, n) : &n->refs;
}
static void datafriend_node_hold(DatafriendMapping *m, DatafriendNode *n) {
  if (n) ++*datafriend_node_count(m, n);
}
static void datafriend_node_free(DatafriendMapping *m, DatafriendNode *n) {
  if (m) m->writer->release(m, n);
  else free(n);
}
static uintptr_t datafriend_node_link(DatafriendMapping *m, DatafriendNode *n) {
  return m ? (uintptr_t)((uint8_t *)n - m->base) : (uintptr_t)n;
}
static DatafriendNode *datafriend_node_follow(DatafriendMapping *m, uintptr_t link) {
  return m ? (DatafriendNode *)(m->base + link) : (DatafriendNode *)link;
}
static uintptr_t datafriend_leaf_link(DatafriendMapping *m, DatafriendLeafKind kind, void *v) {
  if (!m || !v) return (uintptr_t)v;
  if (kind == DF_IDS_TREE) return DF_INDEX_MEMBER;
  if (kind == DF_COLUMNS_TREE)
    return ((DatafriendColumn *)v)->offset | DF_INDEX_COLUMN;
  return ((DatafriendValues *)v)->offset | DF_INDEX_GROUP;
}
static void *datafriend_record_new(DatafriendMapping *m, size_t size, void *handle, uint32_t *offset) {
  void *record = m->writer->allocate(m, size, handle);
  if (record) *offset = (uint32_t)((uint8_t *)record - m->base);
  return record;
}
static void datafriend_column_update(DatafriendColumn *c) {
  DatafriendMapping *m = c->entities.mapping;
  if (m) {
    DatafriendIndexColumn *record = (DatafriendIndexColumn *)(m->base + c->offset);
    record->entities = datafriend_tree_location(c->entities);
    record->values = datafriend_tree_location(c->values);
  }
}
static void datafriend_values_update(DatafriendValues *v) {
  DatafriendMapping *m = v->ids.mapping;
  if (m) {
    DatafriendIndexGroup *record = (DatafriendIndexGroup *)(m->base + v->offset);
    record->ids = datafriend_tree_location(v->ids);
    record->single = v->single;
    record->next = v->next ? v->next->offset : 0;
  }
}
static void datafriend_values_drop(DatafriendValues *v) {
  while (v && !--v->refs) {
    DatafriendValues *next = v->next;
    DatafriendMapping *m = v->ids.mapping;
    datafriend_node_drop(m, v->ids.root, DF_IDS_TREE);
    if (m) {
      m->writer->release(m, (void *)(m->base + v->offset));
      m->writer->value(m, v->value, false);
    }
    datafriend_release(v->value);
    free(v);
    v = next;
  }
}
static void datafriend_mapping_drop(DatafriendMapping *m) {
  if (!--m->refs) m->destroy(m);
}
static bool datafriend_read_only(DatafriendMapping *m) {
  return m && !m->writer;
}
/* A scratch join owns a reference to the column. A worker's cached
 * descriptor lives as long as the whole reader mapping. */
static void datafriend_column_hold(DatafriendColumn *c) {
  if (datafriend_read_only(c->entities.mapping)) ++c->entities.mapping->refs;
  else ++c->refs;
}
static void datafriend_column_drop(DatafriendColumn *c) {
  if (!c) return;
  DatafriendMapping *m = c->entities.mapping;
  if (datafriend_read_only(m)) {
    datafriend_mapping_drop(m);
    return;
  }
  if (!--c->refs) {
    datafriend_node_drop(m, c->entities.root, DF_ENTITIES_TREE);
    datafriend_node_drop(m, c->values.root, DF_VALUES_TREE);
    if (m) m->writer->release(m, (void *)(m->base + c->offset));
    free(c);
  }
}
static void datafriend_node_refs(DatafriendMapping *m, DatafriendNode *n, DatafriendLeafKind kind, bool hold) {
  for (uint32_t bits = n->mask; bits; bits &= bits - 1) {
    uint32_t bit = bits & (0u - bits);
    unsigned at = datafriend_rank((n->capacity == 32 ? UINT32_MAX : n->mask) & (bit - 1));
    uintptr_t link = n->slots[at].link;
    if (n->children & bit) {
      DatafriendNode *child = datafriend_node_follow(m, link);
      if (hold) datafriend_node_hold(m, child);
      else datafriend_node_drop(m, child, kind);
      continue;
    }
    if (kind == DF_IDS_TREE || !link) continue;
    void *v = m ? m->resolve(m, link) : (void *)link;
    if (kind == DF_COLUMNS_TREE) {
      if (hold) datafriend_column_hold(v);
      else datafriend_column_drop(v);
    } else if (kind == DF_ENTITIES_TREE) {
      if (m) m->writer->value(m, v, hold);
      if (hold) datafriend_retain(v);
      else datafriend_release(v);
    } else {
      if (hold) ++((DatafriendValues *)v)->refs;
      else datafriend_values_drop(v);
    }
  }
}
static void datafriend_node_drop(DatafriendMapping *m, DatafriendNode *n, DatafriendLeafKind kind) {
  if (n && !--*datafriend_node_count(m, n)) {
    datafriend_node_refs(m, n, kind, false);
    datafriend_node_free(m, n);
  }
}
static DatafriendNode *datafriend_node_new(DatafriendMapping *m, unsigned capacity) {
  size_t bytes = sizeof(DatafriendNode) + capacity * sizeof(DatafriendSlot);
  DatafriendNode *n = m ? m->writer->allocate(m, bytes, NULL) : DATAFRIEND_MALLOC(bytes);
  if (n) {
    *n = (DatafriendNode){.refs = m ? 0 : 1, .capacity = capacity};
    if (m) *datafriend_node_count(m, n) = 1;
  }
  return n;
}
/* Expansion transfers references from a unique node. A shared node
 * retains its original references, so its copy must acquire its own. */
static DatafriendNode *datafriend_node_write(DatafriendMapping *m, DatafriendNode *n, DatafriendLeafKind kind, bool insert) {
  if (!n)
    return datafriend_node_new(m, 1);
  bool grow = insert && n->capacity < 32 && datafriend_rank(n->mask) == n->capacity;
  if (!grow && *datafriend_node_count(m, n) == 1)
    return n;
  DatafriendNode *copy = datafriend_node_new(m, grow ? n->capacity * 2 : n->capacity);
  if (!copy)
    return NULL;
  copy->children = n->children;
  copy->mask = n->mask;
  if (grow && copy->capacity == 32) {
    unsigned from = 0;
    for (unsigned i = 0; i < 32; i++)
      if (n->mask & (UINT32_C(1) << i))
        copy->slots[i] = n->slots[from++];
  } else {
    size_t len = n->capacity == 32 ? 32 : datafriend_rank(n->mask);
    memcpy(copy->slots, n->slots, len * sizeof(DatafriendSlot));
  }
  if (!--*datafriend_node_count(m, n))
    datafriend_node_free(m, n);
  else
    datafriend_node_refs(m, copy, kind, true);
  return copy;
}
/* Build a collision path without transferring the existing leaf until
 * every allocation succeeds. Distinct uint64 keys diverge by digit 13. */
static DatafriendNode *datafriend_node_split(DatafriendMapping *m, DatafriendSlot old, DatafriendSlot added, unsigned shift, DatafriendSlot **out) {
  unsigned a = (old.key >> shift) & 31, b = (added.key >> shift) & 31;
  DatafriendNode *n = datafriend_node_new(m, a == b ? 1 : 2);
  if (!n)
    return NULL;
  n->mask = (UINT32_C(1) << a) | (UINT32_C(1) << b);
  if (a == b) {
    DatafriendNode *child = datafriend_node_split(m, old, added, shift + 5, out);
    if (!child) {
      datafriend_node_free(m, n);
      return NULL;
    }
    n->children = n->mask;
    n->slots[0] = (DatafriendSlot){0, datafriend_node_link(m, child)};
  } else {
    n->slots[a > b] = old;
    *out = &n->slots[b > a];
    **out = added;
  }
  return n;
}
/* On insertion the caller transfers one reference to initial. Existing
 * leaves retain their value. Descent returns an exclusively owned slot. */
static DatafriendSlot *datafriend_tree_write(DatafriendTree *tree, uint64_t key, void *initial, DatafriendLeafKind kind) {
  DatafriendMapping *m = tree->mapping;
  if (datafriend_read_only(m)) return NULL;
  uintptr_t link = datafriend_leaf_link(m, kind, initial);
  DatafriendNode *n = tree->root;
  DatafriendSlot *parent = NULL;
  for (unsigned shift = 0;; shift += 5) {
    unsigned digit = (key >> shift) & 31;
    uint32_t bit = UINT32_C(1) << digit;
    bool insert = !n || !(n->mask & bit);
    DatafriendNode *next = datafriend_node_write(m, n, kind, insert);
    if (!next)
      return NULL;
    if (parent) parent->link = datafriend_node_link(m, next);
    else tree->root = next;
    n = next;
    unsigned pos = datafriend_position(n, digit);
    DatafriendSlot *p = &n->slots[pos];
    if (insert) {
      if (n->capacity != 32)
        memmove(p + 1, p, (datafriend_rank(n->mask) - pos) * sizeof(*p));
      n->mask |= bit;
      *p = (DatafriendSlot){key, link};
    } else if (n->children & bit) {
      parent = p;
      n = datafriend_node_follow(m, p->link);
      continue;
    } else if (p->key == key) {
      return p;
    } else {
      DatafriendSlot *out;
      DatafriendNode *child = datafriend_node_split(m, *p, (DatafriendSlot){key, link}, shift + 5, &out);
      if (!child)
        return NULL;
      n->children |= bit;
      *p = (DatafriendSlot){0, datafriend_node_link(m, child)};
      p = out;
    }
    ++tree->size;
    return p;
  }
}
/* Called after tree_write obtained the private path. The caller already
 * released or transferred the value, so deletion cannot allocate or fail. */
static bool datafriend_node_erase(DatafriendMapping *m, DatafriendNode *n, uint64_t path) {
  unsigned digit = path & 31;
  uint32_t bit = UINT32_C(1) << digit;
  unsigned pos = datafriend_position(n, digit);
  DatafriendSlot *p = &n->slots[pos];
  if (n->children & bit) {
    DatafriendNode *child = datafriend_node_follow(m, p->link);
    if (!datafriend_node_erase(m, child, path >> 5)) {
      if (child->children || datafriend_rank(child->mask) > 1)
        return false;
      *p = child->slots[child->capacity == 32 ? datafriend_rank(child->mask - 1) : 0];
      n->children ^= bit;
      datafriend_node_free(m, child);
      return false;
    }
    n->children ^= bit;
  }
  n->mask ^= bit;
  if (!n->mask) {
    datafriend_node_free(m, n);
    return true;
  }
  if (n->capacity != 32)
    memmove(p, p + 1, (datafriend_rank(n->mask) - pos) * sizeof(*p));
  return false;
}
static void datafriend_tree_erase(DatafriendTree *tree, uint64_t key) {
  if (datafriend_node_erase(tree->mapping, tree->root, key))
    tree->root = NULL;
  --tree->size;
}
DatafriendDirectory datafriend_directory_retain(DatafriendDirectory dir) {
  DatafriendMapping *m = dir.scope[0].mapping;
  if (m) ++m->refs;
  if (!datafriend_read_only(m))
    for (unsigned i = 0; i < 4; ++i)
      datafriend_node_hold(m, dir.scope[i].root);
  return dir;
}
void datafriend_directory_release(DatafriendDirectory *dir) {
  DatafriendMapping *m = dir->scope[0].mapping;
  if (!datafriend_read_only(m))
    for (unsigned i = 0; i < 4; ++i)
      datafriend_node_drop(m, dir->scope[i].root, DF_COLUMNS_TREE);
  if (m) datafriend_mapping_drop(m);
  *dir = (DatafriendDirectory){0};
}
static DatafriendColumn *datafriend_new_column(DatafriendDatabase *s, uint32_t a, DatafriendColumn *c) {
  DatafriendTree *tree = &s->columns.scope[a >> 30];
  if (!datafriend_tree_write(tree, a & ~DF_SCOPE_MASK, c, DF_COLUMNS_TREE)) {
    datafriend_column_drop(c);
    datafriend_fail(s, "out of memory");
    return NULL;
  }
  ++s->columns.size;
  return c;
}
bool datafriend_column_share(DatafriendDatabase *s, uint32_t a, DatafriendColumn *c) {
  DatafriendColumn *old = datafriend_column_get(s, a);
  if (old)
    return old == c;
  if (s->columns.scope[0].mapping) return false;
  datafriend_column_hold(c);
  return datafriend_new_column(s, a, c) != NULL;
}
static DatafriendColumn *datafriend_column_write(DatafriendDatabase *s, uint32_t a) {
  DatafriendTree *tree = &s->columns.scope[a >> 30];
  DatafriendSlot *p = datafriend_tree_write(tree, a & ~DF_SCOPE_MASK, NULL, DF_COLUMNS_TREE);
  if (!p)
    return NULL;
  DatafriendMapping *m = tree->mapping;
  DatafriendColumn *c = datafriend_leaf(tree, p);
  if (!c) {
    c = DATAFRIEND_CALLOC(1, sizeof(*c));
    if (!c || (m && !datafriend_record_new(m, sizeof(DatafriendIndexColumn), c, &c->offset))) {
      free(c);
      datafriend_tree_erase(tree, a & ~DF_SCOPE_MASK);
      return NULL;
    }
    ++s->columns.size;
    c->refs = 1;
    c->entities.mapping = c->values.mapping = m;
    p->link = datafriend_leaf_link(m, DF_COLUMNS_TREE, c);
    return c;
  }
  if (c->entities.mapping != m) return NULL;
  if (c->refs > 1) {
    DatafriendColumn *copy = DATAFRIEND_MALLOC(sizeof(*copy));
    if (!copy)
      return NULL;
    *copy = *c;
    copy->refs = 1;
    if (m && !datafriend_record_new(m, sizeof(DatafriendIndexColumn), copy, &copy->offset)) {
      free(copy);
      return NULL;
    }
    datafriend_node_hold(m, copy->entities.root);
    datafriend_node_hold(m, copy->values.root);
    --c->refs;
    p->link = datafriend_leaf_link(m, DF_COLUMNS_TREE, copy);
    c = copy;
  }
  return c;
}
bool datafriend_column_ensure(DatafriendDatabase *s, uint32_t a) {
  return datafriend_column_get(s, a) || datafriend_memory(s, datafriend_column_write(s, a) != NULL);
}
