#include "drawdo_ui_visibility.h"
#include "containers_map.h"
#include <math.h>
#include <assert.h>

bool drawdo_ui_window(DatafriendWatch **w, DatafriendIndex *index, double start, double end, double extent,
               DatafriendClosure changed) {
  DatafriendValue low = datafriend_real(start - extent), high = datafriend_real(end);
  if (*w)
    return datafriend_range_set(*w, low, high) == DF_OK;
  *w = datafriend_watch_range(index, low, high, changed);
  return *w != NULL;
}

bool drawdo_ui_linked_entities(DatafriendView *view, uint32_t predecessor, DatafriendEntities *out) {
  if (datafriend_view_entities(view, 0, 0, out) != DF_OK)
    return false;
  ContainersMap next = {0}, visited = {0};
  bool ok = containers_map_reserve(&next, out->count) && containers_map_reserve(&visited, out->count);
  if (!ok)
    goto done;
  for (size_t i = 0; i < out->count; i++) {
    uint32_t id = out->data[i], prev;
    DatafriendValue link;
    if (!id || datafriend_view_get(view, id, predecessor, &link) != DF_OK ||
        datafriend_value_entity(link, &prev) != DF_OK || containers_map_get(&next, prev))
      continue;
    containers_map_put(&next, prev, id);
  }
  /* Follow the head first, then try each unvisited row as a new root.
   * Dense map entries retain insertion order until the first erase. */
  ContainersPair *head = containers_map_get(&next, 0);
  for (size_t i = 0; i <= out->count && visited.size < out->count; i++) {
    uint32_t id = i ? out->data[i - 1] : head ? (uint32_t)head->value : 0;
    while (id && !containers_map_get(&visited, id)) {
      containers_map_put(&visited, id, 1);
      ContainersPair *successor = containers_map_get(&next, id);
      id = successor ? (uint32_t)successor->value : 0;
    }
  }
  out->count = visited.size;
  for (size_t i = 0; i < out->count; i++)
    out->data[i] = (uint32_t)visited.items[i].key;
done:
  containers_map_free(&next);
  containers_map_free(&visited);
  return ok;
}

bool drawdo_ui_range_begin(DrawdoUiRangeCursor *it, DatafriendView *view, DrawdoUiDirection direction) {
  *it = (DrawdoUiRangeCursor){.direction = direction};
  return datafriend_range_ids(view, &it->ids, &it->remaining) == DF_OK;
}
bool drawdo_ui_range_next(DrawdoUiRangeCursor *it, uint32_t *id) {
  if (!it->remaining)
    return false;
  --it->remaining;
  *id = it->direction == UI_REVERSE ? it->ids[it->remaining] : *it->ids++;
  return true;
}

bool drawdo_ui_range_sorted(DrawdoUiRangeCursor *it, DatafriendView *v, DrawdoUiDirection order, uint32_t z,
                     DatafriendEntities *sorted) {
  if (!drawdo_ui_range_begin(it, v, order))
    return false;
  if (it->remaining < 2)
    return true;
  if (datafriend_view_entities(v, z, 0, sorted) != DF_OK)
    return false;
  it->ids = sorted->data;
  it->remaining = sorted->count;
  return true;
}
bool drawdo_ui_intersects(DrawdoUiCanvas c, DrawdoUiRect box) {
  if (!(box.w > 0 && box.h > 0))
    return false;
  DrawdoUiRect r = drawdo_ui_clip(c, box).clip;
  return r.w > 0 && r.h > 0;
}
bool drawdo_ui_project_range(DatafriendWatch **watch, DatafriendIndex *index, DrawdoUiCanvas c, DrawdoUiAxis axis, float extent) {
  if (!(c.a || c.b))
    return false;
  /* Project the screen scissor onto the indexed local axis. */
  DrawdoUiRect clip = c.clip;
  DrawdoUiPoint center = drawdo_ui_local(c, (DrawdoUiPoint){clip.x + clip.w / 2, clip.y + clip.h / 2});
  bool x = axis == UI_BY_X;
  double middle = x ? center.x : center.y;
  double radius = (fabs(c.a) * (x ? clip.w : clip.h) + fabs(c.b) * (x ? clip.h : clip.w)) /
                  (2.0 * (c.a * c.a + c.b * c.b));
  return drawdo_ui_window(watch, index, middle - radius, middle + radius, extent, (DatafriendClosure){0});
}
bool drawdo_ui_offer_hit(DrawdoUiHitQuery *q, uint32_t id, uint32_t group, int height) {
  if (!group)
    return false;
  if (q->winner.group && height <= q->winner.height) {
    if (height == q->winner.height && group != q->winner.group)
      q->tied = true;
    return false;
  }
  q->winner = (DrawdoUiCapture){id, group, height};
  q->tied = false;
  return true;
}
bool drawdo_ui_dispatch_pointer(DrawdoUiPointer *pointer, DrawdoUiPointerEvent event, float slop,
                         const DrawdoUiHitQuery *query) {
  switch (event.phase) {
  case UI_POINTER_DOWN:
    if (pointer->active || !query || !query->winner.group)
      return false;
    assert(!query->tied && "Ambiguous capture at the winning height");
    return drawdo_ui_down(pointer, event.id, event.point, event.time);
  case UI_POINTER_MOVE:
    return drawdo_ui_move(pointer, event.id, event.point, event.time, slop);
  case UI_POINTER_UP:
    return drawdo_ui_up(pointer, event.id, event.time);
  case UI_POINTER_CANCEL:
    if (pointer->active && pointer->id != event.id)
      return false;
    pointer->active = false;
    return true;
  default:
    return false;
  }
}
