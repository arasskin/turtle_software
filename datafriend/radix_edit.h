/* Private writer for the four index levels. Included by query.c. */
typedef enum { DF_COLUMNS_TREE, DF_ENTITIES_TREE, DF_VALUES_TREE, DF_IDS_TREE } df_leaf_kind;

static void node_drop(df_mapping *, df_node *, df_leaf_kind);
static uint32_t *node_count(df_mapping *m, df_node *n) {
  return m ? m->writer->references(m, n) : &n->refs;
}
static void node_hold(df_mapping *m, df_node *n) {
  if (n) ++*node_count(m, n);
}
static void node_free(df_mapping *m, df_node *n) {
  if (m) m->writer->release(m, n);
  else free(n);
}
static uintptr_t node_link(df_mapping *m, df_node *n) {
  return m ? (uintptr_t)((uint8_t *)n - m->base) : (uintptr_t)n;
}
static df_node *node_follow(df_mapping *m, uintptr_t link) {
  return m ? (df_node *)(m->base + link) : (df_node *)link;
}
static uintptr_t leaf_link(df_mapping *m, df_leaf_kind kind, void *v) {
  if (!m || !v) return (uintptr_t)v;
  if (kind == DF_IDS_TREE) return DF_INDEX_MEMBER;
  if (kind == DF_COLUMNS_TREE)
    return ((df_column *)v)->offset | DF_INDEX_COLUMN;
  return ((df_values *)v)->offset | DF_INDEX_GROUP;
}
static void *record_new(df_mapping *m, size_t size, void *handle, uint32_t *offset) {
  void *record = m->writer->allocate(m, size, handle);
  if (record) *offset = (uint32_t)((uint8_t *)record - m->base);
  return record;
}
static void column_update(df_column *c) {
  df_mapping *m = c->entities.mapping;
  if (m) {
    df_index_column *record = (df_index_column *)(m->base + c->offset);
    record->entities = df_tree_location(c->entities);
    record->values = df_tree_location(c->values);
  }
}
static void values_update(df_values *v) {
  df_mapping *m = v->ids.mapping;
  if (m) {
    df_index_group *record = (df_index_group *)(m->base + v->offset);
    record->ids = df_tree_location(v->ids);
    record->single = v->single;
    record->next = v->next ? v->next->offset : 0;
  }
}
static void values_drop(df_values *v) {
  while (v && !--v->refs) {
    df_values *next = v->next;
    df_mapping *m = v->ids.mapping;
    node_drop(m, v->ids.root, DF_IDS_TREE);
    if (m) {
      m->writer->release(m, (void *)(m->base + v->offset));
      m->writer->value(m, v->value, false);
    }
    df_release(v->value);
    free(v);
    v = next;
  }
}
static void mapping_drop(df_mapping *m) {
  if (!--m->refs) m->destroy(m);
}
static bool read_only(df_mapping *m) {
  return m && !m->writer;
}
/* A scratch join owns a reference to the column. A worker's cached
 * descriptor lives as long as the whole reader mapping. */
static void column_hold(df_column *c) {
  if (read_only(c->entities.mapping)) ++c->entities.mapping->refs;
  else ++c->refs;
}
static void column_drop(df_column *c) {
  if (!c) return;
  df_mapping *m = c->entities.mapping;
  if (read_only(m)) {
    mapping_drop(m);
    return;
  }
  if (!--c->refs) {
    node_drop(m, c->entities.root, DF_ENTITIES_TREE);
    node_drop(m, c->values.root, DF_VALUES_TREE);
    if (m) m->writer->release(m, (void *)(m->base + c->offset));
    free(c);
  }
}
static void node_refs(df_mapping *m, df_node *n, df_leaf_kind kind, bool hold) {
  for (uint32_t bits = n->mask; bits; bits &= bits - 1) {
    uint32_t bit = bits & (0u - bits);
    unsigned at = df_rank((n->capacity == 32 ? UINT32_MAX : n->mask) & (bit - 1));
    uintptr_t link = n->slots[at].link;
    if (n->children & bit) {
      df_node *child = node_follow(m, link);
      if (hold) node_hold(m, child);
      else node_drop(m, child, kind);
      continue;
    }
    if (kind == DF_IDS_TREE || !link) continue;
    void *v = m ? m->resolve(m, link) : (void *)link;
    if (kind == DF_COLUMNS_TREE) {
      if (hold) column_hold(v);
      else column_drop(v);
    } else if (kind == DF_ENTITIES_TREE) {
      if (m) m->writer->value(m, v, hold);
      if (hold) df_retain(v);
      else df_release(v);
    } else {
      if (hold) ++((df_values *)v)->refs;
      else values_drop(v);
    }
  }
}
static void node_drop(df_mapping *m, df_node *n, df_leaf_kind kind) {
  if (n && !--*node_count(m, n)) {
    node_refs(m, n, kind, false);
    node_free(m, n);
  }
}
static df_node *node_new(df_mapping *m, unsigned capacity) {
  size_t bytes = sizeof(df_node) + capacity * sizeof(df_slot);
  df_node *n = m ? m->writer->allocate(m, bytes, NULL) : malloc(bytes);
  if (n) {
    *n = (df_node){.refs = m ? 0 : 1, .capacity = capacity};
    if (m) *node_count(m, n) = 1;
  }
  return n;
}
/* Expansion transfers references from a unique node. A shared node
 * retains its original references, so its copy must acquire its own. */
static df_node *node_write(df_mapping *m, df_node *n, df_leaf_kind kind, bool insert) {
  if (!n)
    return node_new(m, 1);
  bool grow = insert && n->capacity < 32 && df_rank(n->mask) == n->capacity;
  if (!grow && *node_count(m, n) == 1)
    return n;
  df_node *copy = node_new(m, grow ? n->capacity * 2 : n->capacity);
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
    size_t len = n->capacity == 32 ? 32 : df_rank(n->mask);
    memcpy(copy->slots, n->slots, len * sizeof(df_slot));
  }
  if (!--*node_count(m, n))
    node_free(m, n);
  else
    node_refs(m, copy, kind, true);
  return copy;
}
/* Build a collision path without transferring the existing leaf until
 * every allocation succeeds. Distinct uint64 keys diverge by digit 13. */
static df_node *node_split(df_mapping *m, df_slot old, df_slot added, unsigned shift, df_slot **out) {
  unsigned a = (old.key >> shift) & 31, b = (added.key >> shift) & 31;
  df_node *n = node_new(m, a == b ? 1 : 2);
  if (!n)
    return NULL;
  n->mask = (UINT32_C(1) << a) | (UINT32_C(1) << b);
  if (a == b) {
    df_node *child = node_split(m, old, added, shift + 5, out);
    if (!child) {
      node_free(m, n);
      return NULL;
    }
    n->children = n->mask;
    n->slots[0] = (df_slot){0, node_link(m, child)};
  } else {
    n->slots[a > b] = old;
    *out = &n->slots[b > a];
    **out = added;
  }
  return n;
}
/* On insertion the caller transfers one reference to initial. Existing
 * leaves retain their value. Descent returns an exclusively owned slot. */
static df_slot *tree_write(df_tree *tree, uint64_t key, void *initial, df_leaf_kind kind) {
  df_mapping *m = tree->mapping;
  if (read_only(m)) return NULL;
  uintptr_t link = leaf_link(m, kind, initial);
  df_node *n = tree->root;
  df_slot *parent = NULL;
  for (unsigned shift = 0;; shift += 5) {
    unsigned digit = (key >> shift) & 31;
    uint32_t bit = UINT32_C(1) << digit;
    bool insert = !n || !(n->mask & bit);
    df_node *next = node_write(m, n, kind, insert);
    if (!next)
      return NULL;
    if (parent) parent->link = node_link(m, next);
    else tree->root = next;
    n = next;
    unsigned pos = df_position(n, digit);
    df_slot *p = &n->slots[pos];
    if (insert) {
      if (n->capacity != 32)
        memmove(p + 1, p, (df_rank(n->mask) - pos) * sizeof(*p));
      n->mask |= bit;
      *p = (df_slot){key, link};
    } else if (n->children & bit) {
      parent = p;
      n = node_follow(m, p->link);
      continue;
    } else if (p->key == key) {
      return p;
    } else {
      df_slot *out;
      df_node *child = node_split(m, *p, (df_slot){key, link}, shift + 5, &out);
      if (!child)
        return NULL;
      n->children |= bit;
      *p = (df_slot){0, node_link(m, child)};
      p = out;
    }
    ++tree->size;
    return p;
  }
}
/* Called after tree_write obtained the private path. The caller already
 * released or transferred the value, so deletion cannot allocate or fail. */
static bool node_erase(df_mapping *m, df_node *n, uint64_t path) {
  unsigned digit = path & 31;
  uint32_t bit = UINT32_C(1) << digit;
  unsigned pos = df_position(n, digit);
  df_slot *p = &n->slots[pos];
  if (n->children & bit) {
    df_node *child = node_follow(m, p->link);
    if (!node_erase(m, child, path >> 5)) {
      if (child->children || df_rank(child->mask) > 1)
        return false;
      *p = child->slots[child->capacity == 32 ? df_rank(child->mask - 1) : 0];
      n->children ^= bit;
      node_free(m, child);
      return false;
    }
    n->children ^= bit;
  }
  n->mask ^= bit;
  if (!n->mask) {
    node_free(m, n);
    return true;
  }
  if (n->capacity != 32)
    memmove(p, p + 1, (df_rank(n->mask) - pos) * sizeof(*p));
  return false;
}
static void tree_erase(df_tree *tree, uint64_t key) {
  if (node_erase(tree->mapping, tree->root, key))
    tree->root = NULL;
  --tree->size;
}
df_directory df_directory_retain(df_directory dir) {
  df_mapping *m = dir.scope[0].mapping;
  if (m) ++m->refs;
  if (!read_only(m))
    for (unsigned i = 0; i < 4; ++i)
      node_hold(m, dir.scope[i].root);
  return dir;
}
void df_directory_release(df_directory *dir) {
  df_mapping *m = dir->scope[0].mapping;
  if (!read_only(m))
    for (unsigned i = 0; i < 4; ++i)
      node_drop(m, dir->scope[i].root, DF_COLUMNS_TREE);
  if (m) mapping_drop(m);
  *dir = (df_directory){0};
}
static df_column *new_column(df_store *s, uint32_t a, df_column *c) {
  df_tree *tree = &s->columns.scope[a >> 30];
  if (!tree_write(tree, a & ~DF_SCOPE_MASK, c, DF_COLUMNS_TREE)) {
    column_drop(c);
    df_fail(s, "out of memory");
    return NULL;
  }
  ++s->columns.size;
  return c;
}
bool df_column_share(df_store *s, uint32_t a, df_column *c) {
  df_column *old = df_column_get(s, a);
  if (old)
    return old == c;
  if (s->columns.scope[0].mapping) return false;
  column_hold(c);
  return new_column(s, a, c) != NULL;
}
static df_column *column_write(df_store *s, uint32_t a) {
  df_tree *tree = &s->columns.scope[a >> 30];
  df_slot *p = tree_write(tree, a & ~DF_SCOPE_MASK, NULL, DF_COLUMNS_TREE);
  if (!p)
    return NULL;
  df_mapping *m = tree->mapping;
  df_column *c = df_leaf(tree, p);
  if (!c) {
    c = calloc(1, sizeof(*c));
    if (!c || (m && !record_new(m, sizeof(df_index_column), c, &c->offset))) {
      free(c);
      tree_erase(tree, a & ~DF_SCOPE_MASK);
      return NULL;
    }
    ++s->columns.size;
    c->refs = 1;
    c->entities.mapping = c->values.mapping = m;
    p->link = leaf_link(m, DF_COLUMNS_TREE, c);
    return c;
  }
  if (c->entities.mapping != m) return NULL;
  if (c->refs > 1) {
    df_column *copy = malloc(sizeof(*copy));
    if (!copy)
      return NULL;
    *copy = *c;
    copy->refs = 1;
    if (m && !record_new(m, sizeof(df_index_column), copy, &copy->offset)) {
      free(copy);
      return NULL;
    }
    node_hold(m, copy->entities.root);
    node_hold(m, copy->values.root);
    --c->refs;
    p->link = leaf_link(m, DF_COLUMNS_TREE, copy);
    c = copy;
  }
  return c;
}
bool df_column_ensure(df_store *s, uint32_t a) {
  return df_column_get(s, a) || df_memory(s, column_write(s, a) != NULL);
}
