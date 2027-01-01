#include "drawdo_accessible_ui_native.h"
#include "drawdo_text_buffers_text.h"
#include <math.h>
void drawdo_accessible_ui_begin(DrawdoAccessibleUiTree *tree) {
  tree->next.count = tree->next.strings.size = 0;
  tree->failed = false;
}
bool drawdo_accessible_ui_add(DrawdoAccessibleUiTree *tree, uint64_t id, DrawdoAccessibleUiRect bounds, const char *label,
                const char *value, unsigned flags) {
  DrawdoAccessibleUiSnapshot *s = &tree->next;
  if (tree->failed)
    return false;
  if (!id || !label || !isfinite(bounds.x) || !isfinite(bounds.y) || !isfinite(bounds.w) ||
      !isfinite(bounds.h) || bounds.w <= 0 || bounds.h <= 0)
    goto fail;
  for (size_t i = 0; i < s->count; i++)
    if (s->nodes[i].id == id)
      goto fail;
  if (!value)
    value = "";
  if (!drawdo_text_buffers_valid(label, strlen(label)) || !drawdo_text_buffers_valid(value, strlen(value)) ||
      !containers_array_reserve(&s->nodes, &s->capacity, s->count + 1, sizeof(*s->nodes)))
    goto fail;
  DrawdoAccessibleUiNode node = {0};
  node.id = id;
  node.bounds = bounds;
  node.flags = flags;
  node.label = s->strings.size;
  if (!containers_bytes_append(&s->strings, label, strlen(label) + 1))
    goto fail;
  node.value = s->strings.size;
  if (!containers_bytes_append(&s->strings, value, strlen(value) + 1))
    goto fail;
  s->nodes[s->count++] = node;
  return true;
fail:
  tree->failed = true;
  return false;
}
static bool drawdo_accessible_ui_same_content(const DrawdoAccessibleUiSnapshot *a, const DrawdoAccessibleUiSnapshot *b) {
  if (a->count != b->count || a->strings.size != b->strings.size)
    return false;
  for (size_t i = 0; i < a->count; i++) {
    const DrawdoAccessibleUiNode *x = &a->nodes[i], *y = &b->nodes[i];
    if (x->id != y->id || x->flags != y->flags || x->label != y->label || x->value != y->value)
      return false;
  }
  return !a->strings.size || !memcmp(a->strings.data, b->strings.data, a->strings.size);
}
static bool drawdo_accessible_ui_same_bounds(const DrawdoAccessibleUiSnapshot *a, const DrawdoAccessibleUiSnapshot *b) {
  for (size_t i = 0; i < a->count; i++) {
    DrawdoAccessibleUiRect x = a->nodes[i].bounds, y = b->nodes[i].bounds;
    if (x.x != y.x || x.y != y.y || x.w != y.w || x.h != y.h)
      return false;
  }
  return true;
}
bool drawdo_accessible_ui_end(DrawdoAccessibleUiTree *tree) {
  if (tree->failed)
    return false;
  bool content = tree->published && drawdo_accessible_ui_same_content(&tree->next, &tree->current);
  if (content) {
    if (drawdo_accessible_ui_same_bounds(&tree->next, &tree->current))
      return true;
    if (!drawdo_accessible_ui_platform_accessibility_bounds(&tree->next))
      return false;
  } else if (!drawdo_accessible_ui_platform_accessibility_set(&tree->next))
    return false;
  DrawdoAccessibleUiSnapshot old = tree->current;
  tree->current = tree->next;
  tree->next = old;
  tree->published = true;
  return true;
}
const DrawdoAccessibleUiNode *drawdo_accessible_ui_find(const DrawdoAccessibleUiTree *tree, uint64_t id) {
  for (size_t i = 0; i < tree->current.count; i++)
    if (tree->current.nodes[i].id == id)
      return &tree->current.nodes[i];
  return NULL;
}
void drawdo_accessible_ui_free(DrawdoAccessibleUiTree *tree) {
  DrawdoAccessibleUiSnapshot empty = {0};
  drawdo_accessible_ui_platform_accessibility_set(&empty);
  free(tree->current.nodes);
  free(tree->next.nodes);
  containers_bytes_free(&tree->current.strings);
  containers_bytes_free(&tree->next.strings);
  memset(tree, 0, sizeof(*tree));
}
