#include "collaboration_versions.h"
#include "collaboration_internal.h"
#include <stdlib.h>
#include <string.h>

CollaborationVersion collaboration_versions_head(const Collaboration *d) {
  uint32_t root = collaboration_root(d);
  return root ? collaboration_ref(collaboration_database(d), root, COLLABORATION_HEAD) : 0;
}
char *collaboration_versions_text(DatafriendDatabase *db, CollaborationVersion id) {
  if (!db || !id) return NULL;
  uint32_t first = collaboration_ref(db, id, COLLABORATION_VERSION_TEXT);
  if (!first) return NULL;
  size_t n;
  char *text = (char *)collaboration_read_blob(db, id, first, &n);
  if (text && (memchr(text, 0, n) || !fugue_valid_text(text))) {
    free(text);
    return NULL;
  }
  return text;
}
static uint32_t collaboration_versions_write(DatafriendDatabase *db, DatafriendEdit *edit,
                                             const char *text, uint32_t parent, uint32_t second) {
  uint32_t id = datafriend_edit_create_entity(edit, db);
  if (!id) return 0;
  uint32_t first = collaboration_blob(db, edit, id, 0, (const uint8_t *)text, strlen(text));
  if (!first || !datafriend_set(edit, id, COLLABORATION_VERSION_TEXT, datafriend_entity(first)) ||
      (parent && !datafriend_set(edit, id, COLLABORATION_PARENT, datafriend_entity(parent))) ||
      (second && !datafriend_set(edit, id, COLLABORATION_SECOND_PARENT, datafriend_entity(second))))
    return 0;
  return id;
}

CollaborationVersion collaboration_versions_snapshot(Collaboration *d) {
  uint32_t root = collaboration_root(d);
  if (!root) return 0;
  DatafriendDatabase *db = collaboration_database(d);
  uint32_t head = collaboration_versions_head(d);
  char *text = collaboration_text(d);
  if (!text) return 0;
  DatafriendEdit edit = {0};
  uint32_t id = collaboration_versions_write(db, &edit, text, head, 0);
  if (!id || !datafriend_set(&edit, root, COLLABORATION_HEAD, datafriend_entity(id)) ||
      datafriend_edit_apply(db, &edit) != DF_OK)
    id = 0;
  datafriend_edit_free(&edit);
  free(text);
  return id;
}
static bool collaboration_versions_bind(DatafriendDatabase *db, DatafriendEdit *edit, uint32_t root,
                                        void *from) {
  (void)db;
  return datafriend_set(edit, root, COLLABORATION_HEAD, datafriend_entity(*(uint32_t *)from));
}
Collaboration *collaboration_versions_fork(DatafriendDatabase *db, CollaborationVersion from,
                                           const char *name, uint64_t actor, const char *generation) {
  char *seed = collaboration_versions_text(db, from);
  if (!seed) return NULL;
  Collaboration *doc =
      collaboration_create_with(db, name, actor, generation, seed, collaboration_versions_bind, &from);
  free(seed);
  return doc;
}

// Parents are created before their children by the monotonic local allocator.
// Process larger IDs first, combining reachability before visiting an ancestor.
// The frontier is normally one or two nodes, independent of history length.
typedef struct CollaborationAncestor {
  uint32_t id;
  unsigned sides;
} CollaborationAncestor;
static CollaborationResult collaboration_versions_base(DatafriendDatabase *db, uint32_t a, uint32_t b,
                                                       uint32_t *base) {
  size_t count = 2, cap = 8;
  CollaborationAncestor *queue = malloc(cap * sizeof(*queue));
  if (!queue) return COLLABORATION_STORAGE;
  *base = 0;
  queue[0] = (CollaborationAncestor){a < b ? a : b, 1};
  queue[1] = (CollaborationAncestor){a < b ? b : a, 2};
  CollaborationResult status = COLLABORATION_INVALID_LOG;
  while (count) {
    CollaborationAncestor item = queue[--count];
    if (!collaboration_ref(db, item.id, COLLABORATION_VERSION_TEXT)) goto done;
    if (item.sides == 3) {
      // Two incomparable common ancestors require an explicit decision.
      if (*base) {
        status = COLLABORATION_CONFLICT;
        goto done;
      }
      *base = item.id;
      item.sides = 4;
      if (!count) break;
    }
    for (unsigned i = 0; i < 2; i++) {
      DatafriendValue v;
      DatafriendStatus rc =
          datafriend_get_fresh(db, item.id, i ? COLLABORATION_SECOND_PARENT : COLLABORATION_PARENT, &v);
      if (rc == DF_ABSENT) continue;
      uint32_t parent;
      if (rc != DF_OK || datafriend_value_entity(v, &parent) != DF_OK || !parent || parent >= item.id)
        goto done;
      size_t k = count;
      while (k && queue[k - 1].id > parent) k--;
      if (k && queue[k - 1].id == parent) {
        queue[k - 1].sides |= item.sides;
        continue;
      }
      if (count == cap) {
        if (cap > SIZE_MAX / 2 / sizeof(*queue)) goto done;
        CollaborationAncestor *next = realloc(queue, 2 * cap * sizeof(*queue));
        if (!next) {
          status = COLLABORATION_STORAGE;
          goto done;
        }
        queue = next;
        cap *= 2;
      }
      memmove(queue + k + 1, queue + k, (count - k) * sizeof(*queue));
      queue[k] = (CollaborationAncestor){parent, item.sides};
      count++;
    }
  }
  status = *base ? COLLABORATION_OK : COLLABORATION_UNRELATED;
done:
  free(queue);
  return status;
}

static CollaborationResult collaboration_versions_combine(Collaboration *d, uint32_t expected,
                                                          uint32_t source, const char *resolution,
                                                          char **preview) {
  if (preview) *preview = NULL;
  uint32_t root = collaboration_root(d);
  if (!root || expected != collaboration_versions_head(d)) return COLLABORATION_STALE;
  if (!expected || !source) return COLLABORATION_INVALID;
  if (source == expected) return COLLABORATION_OK;
  DatafriendDatabase *db = collaboration_database(d);
  uint32_t base;
  CollaborationResult status = collaboration_versions_base(db, expected, source, &base);
  if (status != COLLABORATION_OK && !(resolution && status == COLLABORATION_CONFLICT)) return status;
  if (base == source) return COLLABORATION_OK;
  char *live = collaboration_text(d), *head = collaboration_versions_text(db, expected);
  char *original = NULL, *incoming = NULL, *merged = NULL;
  DatafriendEdit edit = {0};
  status = COLLABORATION_INVALID_LOG;
  if (!head || !live) goto done;
  if (strcmp(head, live)) {
    status = COLLABORATION_DIRTY;
    goto done;
  }
  const char *next = resolution;
  if (!next) {
    original = collaboration_versions_text(db, base);
    incoming = collaboration_versions_text(db, source);
    if (!original || !incoming) goto done;
    status = collaboration_merge_text(original, live, incoming, &merged, preview);
    if (status != COLLABORATION_OK) goto done;
    next = merged;
  }
  uint32_t id = base == expected && !resolution
                    ? source
                    : collaboration_versions_write(db, &edit, next, expected, source);
  status = COLLABORATION_STORAGE;
  if (id && datafriend_set(&edit, root, COLLABORATION_HEAD, datafriend_entity(id)))
    status = collaboration_patch(d, live, next, &edit);
done:
  datafriend_edit_free(&edit);
  free(live);
  free(head);
  free(original);
  free(incoming);
  free(merged);
  return status;
}
CollaborationResult collaboration_versions_merge(Collaboration *d, CollaborationVersion source,
                                                 char **preview) {
  return collaboration_versions_combine(d, collaboration_versions_head(d), source, NULL, preview);
}
CollaborationResult collaboration_versions_resolve(Collaboration *d, CollaborationVersion expected,
                                                   CollaborationVersion source, const char *resolution) {
  if (!fugue_valid_text(resolution) || collaboration_markers(resolution)) return COLLABORATION_INVALID;
  return collaboration_versions_combine(d, expected, source, resolution, NULL);
}
