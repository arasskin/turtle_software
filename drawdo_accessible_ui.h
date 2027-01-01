#ifndef DRAWDO_ACCESSIBLE_UI_H
#define DRAWDO_ACCESSIBLE_UI_H
#include "containers_bytes.h"
typedef struct DrawdoAccessibleUiRect {
  float x, y, w, h;
} DrawdoAccessibleUiRect;
/* Stable, nonzero IDs. Bounds are physical screen pixels at the platform edge. */
enum DrawdoAccessibleUiFlags {
  ACCESS_BUTTON = 1,
  ACCESS_CHECKBOX = 2,
  ACCESS_CHECKED = 4,
  ACCESS_SELECTED = 8,
  ACCESS_DISABLED = 16,
  ACCESS_HEADER = 32,
  ACCESS_SCROLL = 64
};
enum DrawdoAccessibleUiAction { ACCESS_ACTIVATE = 1, ACCESS_FORWARD = 2, ACCESS_BACKWARD = 3 };
typedef struct DrawdoAccessibleUiNode {
  uint64_t id;
  DrawdoAccessibleUiRect bounds;
  unsigned flags;
  size_t label, value; /* Offsets into the snapshot's NUL-terminated UTF-8 strings. */
} DrawdoAccessibleUiNode;
typedef struct DrawdoAccessibleUiSnapshot {
  DrawdoAccessibleUiNode *nodes;
  size_t count, capacity;
  ContainersBytes strings;
} DrawdoAccessibleUiSnapshot;
typedef struct DrawdoAccessibleUiTree {
  DrawdoAccessibleUiSnapshot current, next;
  bool failed, published;
} DrawdoAccessibleUiTree;
typedef struct DrawdoAccessibleUiEvent {
  uint64_t id;
  unsigned action;
} DrawdoAccessibleUiEvent;
/* App thread only. Reuses storage; unchanged frames do not cross the native bridge.
 * Geometry-only changes move existing native nodes without rebuilding labels. */
void drawdo_accessible_ui_begin(DrawdoAccessibleUiTree *);
bool drawdo_accessible_ui_add(DrawdoAccessibleUiTree *, uint64_t, DrawdoAccessibleUiRect, const char *, const char *, unsigned);
bool drawdo_accessible_ui_end(DrawdoAccessibleUiTree *);
const DrawdoAccessibleUiNode *drawdo_accessible_ui_find(const DrawdoAccessibleUiTree *, uint64_t);
void drawdo_accessible_ui_free(DrawdoAccessibleUiTree *);
/* Discrete actions, delivered on the app thread. Ignore removed/disabled IDs. */
bool drawdo_accessible_ui_poll(DrawdoAccessibleUiEvent *);
/* Producer-thread notification: signal the app loop only. NULL unregisters. */
void drawdo_accessible_ui_notify(void (*wake)(void));
#endif
