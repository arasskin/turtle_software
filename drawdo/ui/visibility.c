#include "visibility.h"
#include "containers/map.h"
#include <math.h>
#include <assert.h>

bool drawdo_window(df_watch **w, df_index *index, double start, double end, double extent,
               df_closure changed) {
  df_value low = df_real(start - extent), high = df_real(end);
  if (*w)
    return df_range_set(*w, low, high) == DF_OK;
  *w = df_watch_range(index, low, high, changed);
  return *w != NULL;
}

bool drawdo_linked_entities(df_view *view, uint32_t predecessor, df_entities *out) {
  if (df_view_entities(view, 0, 0, out) != DF_OK)
    return false;
  ct_map next = {0}, visited = {0};
  bool ok = ct_map_reserve(&next, out->count) && ct_map_reserve(&visited, out->count);
  if (!ok)
    goto done;
  for (size_t i = 0; i < out->count; i++) {
    uint32_t id = out->data[i], prev;
    df_value link;
    if (!id || df_view_get(view, id, predecessor, &link) != DF_OK ||
        df_value_entity(link, &prev) != DF_OK || ct_map_get(&next, prev))
      continue;
    ct_map_put(&next, prev, id);
  }
  /* Follow the head first, then try each unvisited row as a new root.
   * Dense map entries retain insertion order until the first erase. */
  ct_pair *head = ct_map_get(&next, 0);
  for (size_t i = 0; i <= out->count && visited.size < out->count; i++) {
    uint32_t id = i ? out->data[i - 1] : head ? (uint32_t)head->value : 0;
    while (id && !ct_map_get(&visited, id)) {
      ct_map_put(&visited, id, 1);
      ct_pair *successor = ct_map_get(&next, id);
      id = successor ? (uint32_t)successor->value : 0;
    }
  }
  out->count = visited.size;
  for (size_t i = 0; i < out->count; i++)
    out->data[i] = (uint32_t)visited.items[i].key;
done:
  ct_map_free(&next);
  ct_map_free(&visited);
  return ok;
}

bool drawdo_range_begin(ui_range_cursor *it, df_view *view, ui_direction direction) {
  *it = (ui_range_cursor){.direction = direction};
  return df_range_ids(view, &it->ids, &it->remaining) == DF_OK;
}
bool drawdo_range_next(ui_range_cursor *it, uint32_t *id) {
  if (!it->remaining)
    return false;
  --it->remaining;
  *id = it->direction == UI_REVERSE ? it->ids[it->remaining] : *it->ids++;
  return true;
}

bool drawdo_range_sorted(ui_range_cursor *it, df_view *v, ui_direction order, uint32_t z,
                     df_entities *sorted) {
  if (!drawdo_range_begin(it, v, order))
    return false;
  if (it->remaining < 2)
    return true;
  if (df_view_entities(v, z, 0, sorted) != DF_OK)
    return false;
  it->ids = sorted->data;
  it->remaining = sorted->count;
  return true;
}
bool drawdo_intersects(ui_canvas c, ui_rect box) {
  if (!(box.w > 0 && box.h > 0))
    return false;
  ui_rect r = drawdo_clip(c, box).clip;
  return r.w > 0 && r.h > 0;
}
bool drawdo_project_range(df_watch **watch, df_index *index, ui_canvas c, ui_axis axis, float extent) {
  if (!(c.a || c.b))
    return false;
  /* Project the screen scissor onto the indexed local axis. */
  ui_rect clip = c.clip;
  ui_point center = drawdo_local(c, (ui_point){clip.x + clip.w / 2, clip.y + clip.h / 2});
  bool x = axis == UI_BY_X;
  double middle = x ? center.x : center.y;
  double radius = (fabs(c.a) * (x ? clip.w : clip.h) + fabs(c.b) * (x ? clip.h : clip.w)) /
                  (2.0 * (c.a * c.a + c.b * c.b));
  return drawdo_window(watch, index, middle - radius, middle + radius, extent, (df_closure){0});
}
bool drawdo_offer_hit(ui_hit_query *q, uint32_t id, uint32_t group, int height) {
  if (!group)
    return false;
  if (q->winner.group && height <= q->winner.height) {
    if (height == q->winner.height && group != q->winner.group)
      q->tied = true;
    return false;
  }
  q->winner = (ui_capture){id, group, height};
  q->tied = false;
  return true;
}
bool drawdo_dispatch_pointer(ui_pointer *pointer, ui_pointer_event event, float slop,
                         const ui_hit_query *query) {
  switch (event.phase) {
  case UI_POINTER_DOWN:
    if (pointer->active || !query || !query->winner.group)
      return false;
    assert(!query->tied && "Ambiguous capture at the winning height");
    return drawdo_down(pointer, event.id, event.point, event.time);
  case UI_POINTER_MOVE:
    return drawdo_move(pointer, event.id, event.point, event.time, slop);
  case UI_POINTER_UP:
    return drawdo_up(pointer, event.id, event.time);
  case UI_POINTER_CANCEL:
    if (pointer->active && pointer->id != event.id)
      return false;
    pointer->active = false;
    return true;
  default:
    return false;
  }
}
