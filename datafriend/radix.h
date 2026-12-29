#ifndef DF_RADIX_H
#define DF_RADIX_H
/* Persistent low-digit-first radix index. A retained root protects its
 * descendants. Writers copy shared paths and edit unique nodes in place.
 * References, like df_box refs, are confined to the store's owning thread. */
typedef struct df_node df_node;
/* A mapped directory has one local owner. Child links are arena offsets,
 * leaves resolve to local handles. The arena never contains process addresses
 * or mutable reference counts. Ordinary trees use direct pointers. */
/* Published records contain offsets only. The low two bits of a leaf
 * identify its type. A zero child offset denotes the empty tree. */
typedef struct { uint32_t offset, size; } df_index_tree;
typedef struct { df_index_tree scope[4]; } df_index_root;
typedef struct { df_index_tree entities, values; } df_index_column;
typedef struct { uint32_t offset, size; uint64_t hash; } df_index_value;
typedef struct { df_index_tree ids; uint32_t value, single, next, reserved; } df_index_group;
enum { DF_INDEX_VALUE, DF_INDEX_COLUMN, DF_INDEX_GROUP, DF_INDEX_MEMBER };

struct df_mapping;
typedef struct df_arena_ops {
  void *(*allocate)(struct df_mapping *, size_t, void *handle);
  void (*release)(struct df_mapping *, void *);
  uint32_t *(*references)(struct df_mapping *, df_node *);
  uint32_t (*value)(struct df_mapping *, df_box *, bool hold);
} df_arena_ops;
typedef struct df_mapping {
  size_t refs;
  const uint8_t *base;
  void *(*resolve)(struct df_mapping *, uintptr_t);
  void (*destroy)(struct df_mapping *);
  const df_arena_ops *writer; /* NULL in a read-only process. */
} df_mapping;
typedef struct df_tree {
  df_node *root;
  df_mapping *mapping;
  size_t size;
} df_tree;
static inline df_index_tree df_tree_location(df_tree tree) {
  return (df_index_tree){tree.root ? (uint32_t)((const uint8_t *)tree.root - tree.mapping->base) : 0,
                      (uint32_t)tree.size};
}
typedef struct df_directory {
  df_tree scope[4];
  size_t size;
} df_directory;
typedef struct df_slot {
  uint64_t key;
  uintptr_t link; /* A local pointer, or an offset for arena-backed trees. */
} df_slot;
struct df_node {
  uint32_t refs, mask, children, capacity;
  df_slot slots[];
};
static inline unsigned df_rank(uint32_t bits) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned)__builtin_popcount(bits);
#else
  unsigned n = 0;
  for (; bits; bits &= bits - 1) ++n;
  return n;
#endif
}
static inline unsigned df_position(const df_node *n, unsigned digit) {
  return n->capacity == 32 ? digit : df_rank(n->mask & ((UINT32_C(1) << digit) - 1));
}
static inline const df_node *df_child(const df_tree *tree, const df_slot *p) {
  return tree->mapping ? (const df_node *)(tree->mapping->base + p->link) : (const df_node *)p->link;
}
static inline void *df_leaf(const df_tree *tree, const df_slot *p) {
  return tree->mapping && p->link ? tree->mapping->resolve(tree->mapping, p->link) : (void *)p->link;
}
static inline void *df_tree_get(const df_tree *tree, uint64_t key) {
  const df_node *n = tree->root;
  for (uint64_t path = key; n; path >>= 5) {
    unsigned digit = path & 31;
    uint32_t bit = UINT32_C(1) << digit;
    if (!(n->mask & bit))
      return NULL;
    const df_slot *p = n->slots + df_position(n, digit);
    if (!(n->children & bit))
      return p->key == key ? df_leaf(tree, p) : NULL;
    n = df_child(tree, p);
  }
  return NULL;
}

/* Up to thirteen digits for a full 64-bit reverse hash. */
typedef struct df_cursor {
  const df_node *nodes[13];
  uint32_t pending[13];
  unsigned depth, scope;
  uint64_t key;
  void *value;
} df_cursor;
static inline bool df_tree_next(const df_tree *tree, df_cursor *it) {
  if (!it->depth) {
    if (!tree || !tree->root)
      return false;
    it->nodes[0] = tree->root;
    it->pending[0] = tree->root->mask;
    it->depth = 1;
  }
  while (it->depth) {
    unsigned d = it->depth - 1;
    uint32_t bits = it->pending[d];
    if (!bits) {
      --it->depth;
      continue;
    }
    const df_node *n = it->nodes[d];
    uint32_t bit = bits & (0u - bits);
    it->pending[d] = bits ^ bit;
    unsigned pos = df_rank((n->capacity == 32 ? UINT32_MAX : n->mask) & (bit - 1));
    const df_slot *p = n->slots + pos;
    if (n->children & bit) {
      const df_node *child = df_child(tree, p);
      it->nodes[it->depth] = child;
      it->pending[it->depth++] = child->mask;
    } else {
      it->key = p->key;
      it->value = df_leaf(tree, p);
      if (!it->value) {
        it->depth = 0;
        return false;
      }
      return true;
    }
  }
  return false;
}
static inline bool df_directory_next(const df_directory *dir, df_cursor *it) {
  while (it->scope < 4) {
    if (df_tree_next(dir->scope + it->scope, it)) {
      it->key |= (uint64_t)it->scope << 30;
      return true;
    }
    ++it->scope;
  }
  return false;
}
#define DF_TREE_EACH(tree, it) for (df_cursor it = {0}; df_tree_next((tree), &(it)); )
#define DF_COLUMNS(store, it) for (df_cursor it = {0}; df_directory_next(&(store)->columns, &(it)); )
#endif
