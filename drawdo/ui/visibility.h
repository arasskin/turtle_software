#ifndef DRAWDO_VISIBILITY_H
#define DRAWDO_VISIBILITY_H
#include "ui.h"
#include "datafriend/db.h"

/* One movable subscription per indexed binding. Keep the index and callback
 * fixed until removing the watch. The source query must outlive reuse. */
bool drawdo_window(df_watch **watch, df_index *index, double start, double end, double extent,
               df_closure changed);

typedef enum { UI_FORWARD, UI_REVERSE } ui_direction;
typedef struct {
  const uint32_t *ids;
  size_t remaining;
  ui_direction direction;
} ui_range_cursor;
/* Enumerate one list by entity-valued predecessor, rooted at zero. Detached
 * chains, forks and cycles are visited once in deterministic fallback order.
 * As with df_view_entities, the caller owns and reuses the output storage. */
bool drawdo_linked_entities(df_view *, uint32_t predecessor, df_entities *out);
bool drawdo_range_begin(ui_range_cursor *, df_view *, ui_direction);
bool drawdo_range_next(ui_range_cursor *, uint32_t *id);

typedef enum { UI_BY_X, UI_BY_Y } ui_axis;
/* The caller owns the watch, index and optional sort buffer. */
bool drawdo_project_range(df_watch **, df_index *, ui_canvas, ui_axis, float extent);
bool drawdo_range_sorted(ui_range_cursor *, df_view *, ui_direction, uint32_t z, df_entities *);
bool drawdo_intersects(ui_canvas, ui_rect);

typedef struct {
  uint32_t id, group;
  int height;
} ui_capture;
typedef struct {
  ui_point point;
  ui_capture winner;
  bool tied;
} ui_hit_query;
/* Offer in reverse paint order. Equal heights retain the first match. */
bool drawdo_offer_hit(ui_hit_query *, uint32_t id, uint32_t group, int height);
typedef enum {
  UI_POINTER_IDLE,
  UI_POINTER_DOWN,
  UI_POINTER_MOVE,
  UI_POINTER_UP,
  UI_POINTER_CANCEL
} ui_pointer_phase;
typedef struct {
  ui_pointer_phase phase;
  uintptr_t id;
  ui_point point;
  double time;
} ui_pointer_event;
/* Supply the winning query on down. Later samples only need the pointer. */
bool drawdo_dispatch_pointer(ui_pointer *, ui_pointer_event, float slop, const ui_hit_query *);
#endif
