#ifndef DRAWDO_UI_VISIBILITY_H
#define DRAWDO_UI_VISIBILITY_H
#include "drawdo_ui.h"
#include "datafriend_db.h"

/* One movable subscription per indexed binding. Keep the index and callback
 * fixed until removing the watch. The source query must outlive reuse. */
bool drawdo_ui_window(DatafriendWatch **watch, DatafriendIndex *index, double start, double end, double extent,
               DatafriendClosure changed);

typedef enum { UI_FORWARD, UI_REVERSE } DrawdoUiDirection;
typedef struct {
  const uint32_t *ids;
  size_t remaining;
  DrawdoUiDirection direction;
} DrawdoUiRangeCursor;
/* Enumerate one list by entity-valued predecessor, rooted at zero. Detached
 * chains, forks and cycles are visited once in deterministic fallback order.
 * As with datafriend_view_entities, the caller owns and reuses the output storage. */
bool drawdo_ui_linked_entities(DatafriendView *, uint32_t predecessor, DatafriendEntities *out);
bool drawdo_ui_range_begin(DrawdoUiRangeCursor *, DatafriendView *, DrawdoUiDirection);
bool drawdo_ui_range_next(DrawdoUiRangeCursor *, uint32_t *id);

typedef enum { UI_BY_X, UI_BY_Y } DrawdoUiAxis;
/* The caller owns the watch, index and optional sort buffer. */
bool drawdo_ui_project_range(DatafriendWatch **, DatafriendIndex *, DrawdoUiCanvas, DrawdoUiAxis, float extent);
bool drawdo_ui_range_sorted(DrawdoUiRangeCursor *, DatafriendView *, DrawdoUiDirection, uint32_t z, DatafriendEntities *);
bool drawdo_ui_intersects(DrawdoUiCanvas, DrawdoUiRect);

typedef struct {
  uint32_t id, group;
  int height;
} DrawdoUiCapture;
typedef struct {
  DrawdoUiPoint point;
  DrawdoUiCapture winner;
  bool tied;
} DrawdoUiHitQuery;
/* Offer in reverse paint order. Equal heights retain the first match. */
bool drawdo_ui_offer_hit(DrawdoUiHitQuery *, uint32_t id, uint32_t group, int height);
typedef enum {
  UI_POINTER_IDLE,
  UI_POINTER_DOWN,
  UI_POINTER_MOVE,
  UI_POINTER_UP,
  UI_POINTER_CANCEL
} DrawdoUiPointerPhase;
typedef struct {
  DrawdoUiPointerPhase phase;
  uintptr_t id;
  DrawdoUiPoint point;
  double time;
} DrawdoUiPointerEvent;
/* Supply the winning query on down. Later samples only need the pointer. */
bool drawdo_ui_dispatch_pointer(DrawdoUiPointer *, DrawdoUiPointerEvent, float slop, const DrawdoUiHitQuery *);
#endif
