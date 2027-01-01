#ifndef DATAFRIEND_RADIX_H
#define DATAFRIEND_RADIX_H
/* Persistent low-digit-first radix index. A retained root protects its
 * descendants. Writers copy shared paths and edit unique nodes in place.
 * References, like DatafriendBox refs, are confined to the namespace's owning thread. */
typedef struct DatafriendNode DatafriendNode;
/* A mapped directory has one local owner. Child links are arena offsets,
 * leaves resolve to local handles. The arena never contains process addresses
 * or mutable reference counts. Ordinary trees use direct pointers. */
/* Published records contain offsets only. The low two bits of a leaf
 * identify its type. A zero child offset denotes the empty tree. */
typedef struct { uint32_t offset, size; } DatafriendIndexTree;
typedef struct { DatafriendIndexTree scope[4]; } DatafriendIndexRoot;
typedef struct { DatafriendIndexTree entities, values; } DatafriendIndexColumn;
typedef struct { uint32_t offset, size; uint64_t hash; } DatafriendIndexValue;
typedef struct { DatafriendIndexTree ids; uint32_t value, single, next, reserved; } DatafriendIndexGroup;
enum { DF_INDEX_VALUE, DF_INDEX_COLUMN, DF_INDEX_GROUP, DF_INDEX_MEMBER };

struct DatafriendMapping;
typedef struct DatafriendArenaOps {
  void *(*allocate)(struct DatafriendMapping *, size_t, void *handle);
  void (*release)(struct DatafriendMapping *, void *);
  uint32_t *(*references)(struct DatafriendMapping *, DatafriendNode *);
  uint32_t (*value)(struct DatafriendMapping *, DatafriendBox *, bool hold);
} DatafriendArenaOps;
typedef struct DatafriendMapping {
  size_t refs;
  const uint8_t *base;
  void *(*resolve)(struct DatafriendMapping *, uintptr_t);
  void (*destroy)(struct DatafriendMapping *);
  const DatafriendArenaOps *writer; /* NULL in a read-only process. */
} DatafriendMapping;
typedef struct DatafriendTree {
  DatafriendNode *root;
  DatafriendMapping *mapping;
  size_t size;
} DatafriendTree;
static inline DatafriendIndexTree datafriend_tree_location(DatafriendTree tree) {
  return (DatafriendIndexTree){tree.root ? (uint32_t)((const uint8_t *)tree.root - tree.mapping->base) : 0,
                      (uint32_t)tree.size};
}
typedef struct DatafriendDirectory {
  DatafriendTree scope[4];
  size_t size;
} DatafriendDirectory;
typedef struct DatafriendSlot {
  uint64_t key;
  uintptr_t link; /* A local pointer, or an offset for arena-backed trees. */
} DatafriendSlot;
struct DatafriendNode {
  uint32_t refs, mask, children, capacity;
  DatafriendSlot slots[];
};
static inline unsigned datafriend_rank(uint32_t bits) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned)__builtin_popcount(bits);
#else
  unsigned n = 0;
  for (; bits; bits &= bits - 1) ++n;
  return n;
#endif
}
static inline unsigned datafriend_position(const DatafriendNode *n, unsigned digit) {
  return n->capacity == 32 ? digit : datafriend_rank(n->mask & ((UINT32_C(1) << digit) - 1));
}
static inline const DatafriendNode *datafriend_child(const DatafriendTree *tree, const DatafriendSlot *p) {
  return tree->mapping ? (const DatafriendNode *)(tree->mapping->base + p->link) : (const DatafriendNode *)p->link;
}
static inline void *datafriend_leaf(const DatafriendTree *tree, const DatafriendSlot *p) {
  return tree->mapping && p->link ? tree->mapping->resolve(tree->mapping, p->link) : (void *)p->link;
}
static inline void *datafriend_tree_get(const DatafriendTree *tree, uint64_t key) {
  const DatafriendNode *n = tree->root;
  for (uint64_t path = key; n; path >>= 5) {
    unsigned digit = path & 31;
    uint32_t bit = UINT32_C(1) << digit;
    if (!(n->mask & bit))
      return NULL;
    const DatafriendSlot *p = n->slots + datafriend_position(n, digit);
    if (!(n->children & bit))
      return p->key == key ? datafriend_leaf(tree, p) : NULL;
    n = datafriend_child(tree, p);
  }
  return NULL;
}

/* Up to thirteen digits for a full 64-bit reverse hash. */
typedef struct DatafriendCursor {
  const DatafriendNode *nodes[13];
  uint32_t pending[13];
  unsigned depth, scope;
  uint64_t key;
  void *value;
} DatafriendCursor;
static inline bool datafriend_tree_next(const DatafriendTree *tree, DatafriendCursor *it) {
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
    const DatafriendNode *n = it->nodes[d];
    uint32_t bit = bits & (0u - bits);
    it->pending[d] = bits ^ bit;
    unsigned pos = datafriend_rank((n->capacity == 32 ? UINT32_MAX : n->mask) & (bit - 1));
    const DatafriendSlot *p = n->slots + pos;
    if (n->children & bit) {
      const DatafriendNode *child = datafriend_child(tree, p);
      it->nodes[it->depth] = child;
      it->pending[it->depth++] = child->mask;
    } else {
      it->key = p->key;
      it->value = datafriend_leaf(tree, p);
      if (!it->value) {
        it->depth = 0;
        return false;
      }
      return true;
    }
  }
  return false;
}
static inline bool datafriend_directory_next(const DatafriendDirectory *dir, DatafriendCursor *it) {
  while (it->scope < 4) {
    if (datafriend_tree_next(dir->scope + it->scope, it)) {
      it->key |= (uint64_t)it->scope << 30;
      return true;
    }
    ++it->scope;
  }
  return false;
}
#define DF_TREE_EACH(tree, it) for (DatafriendCursor it = {0}; datafriend_tree_next((tree), &(it)); )
#define DF_COLUMNS(ns, it) for (DatafriendCursor it = {0}; datafriend_directory_next(&(ns)->columns, &(it)); )
#endif
