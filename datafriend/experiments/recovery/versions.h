/* Private engine hooks. One isolated namespace and one candidate at a time. */
#include <assert.h>
enum mode { DIRECT, BATCH, INVERSE, RADIX, REBUILD };

/* Immutable 16-way fact tree. An exclusively held node is editable until
 * another version retains it. Group by attribute first for dense entity IDs. */
typedef struct node {
  unsigned refs;
  union {
    struct node *child[16];
    DatafriendBox *value[16];
  };
} node;

static size_t nodes, copies;
static struct {
  DatafriendDatabase *ns;
  enum mode mode;
  bool active, restoring;
  uint64_t counter, revision, publication;
  node *root, *before;
  ContainersMap undo;
} trial;

static node *keep(node *n) {
  if (n)
    ++n->refs;
  return n;
}

static void drop(node *n, unsigned shift) {
  if (!n || --n->refs)
    return;
  for (unsigned i = 0; i < 16; i++)
    if (shift)
      drop(n->child[i], shift - 4);
    else
      datafriend_release(n->value[i]);
  --nodes;
  free(n);
}

static uint64_t swap_words(uint64_t k) { return (k << 32) | (k >> 32); }

static void update(node **link, uint64_t path, DatafriendBox *value) {
  for (unsigned shift = 60;; shift -= 4) {
    node *n = *link;
    if (!n || n->refs > 1) {
      node *fresh = calloc(1, sizeof(*fresh));
      assert(fresh);
      ++nodes;
      ++copies;
      fresh->refs = 1;
      if (n) {
        for (unsigned i = 0; i < 16; ++i)
          if (shift)
            fresh->child[i] = keep(n->child[i]);
          else
            fresh->value[i] = datafriend_retain(n->value[i]);
        --n->refs;
      }
      n = *link = fresh;
    }
    unsigned slot = (path >> shift) & 15;
    if (!shift) {
      datafriend_release(n->value[slot]);
      n->value[slot] = datafriend_retain(value);
      return;
    }
    link = &n->child[slot];
  }
}

static void difference(node *a, node *b, uint64_t prefix, unsigned shift) {
  if (a == b)
    return;
  for (unsigned i = 0; i < 16; ++i) {
    uint64_t path = prefix | ((uint64_t)i << shift);
    if (shift)
      difference(a ? a->child[i] : NULL, b ? b->child[i] : NULL, path, shift - 4);
    else {
      DatafriendBox *old = a ? a->value[i] : NULL, *now = b ? b->value[i] : NULL;
      if (old != now)
        assert(containers_map_put(&trial.undo, swap_words(path), (uintptr_t)datafriend_retain(old)));
    }
  }
}

static void remember(uint64_t key, DatafriendBox *old, DatafriendBox *next) {
  if (trial.mode == RADIX)
    update(&trial.root, swap_words(key), next);
  if (trial.mode == INVERSE && !containers_map_get(&trial.undo, key))
    assert(containers_map_put(&trial.undo, key, (uintptr_t)datafriend_retain(old)));
}
