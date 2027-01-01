#ifndef DRAWDO_UI_PHYSICS_H
#define DRAWDO_UI_PHYSICS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct DrawdoUiPhysicsConfig {
  double repulsion, radius, damping, friction, stiffness, wall_damping;
  double obstacle_radius, sleep_speed, sleep_steps, max_speed;
} DrawdoUiPhysicsConfig;
typedef struct DrawdoUiBody {
  uint32_t id;
  double x, y, vx, vy;
  unsigned still;
  bool sleeping, dragging, changed;
} DrawdoUiBody;
typedef struct DrawdoUiSegment {
  double x1, y1, x2, y2;
} DrawdoUiSegment;
typedef struct DrawdoUiWorld {
  DrawdoUiBody *bodies, *scratch;
  size_t count, capacity, scratch_capacity;
  DrawdoUiSegment *segments;
  size_t segment_count, segment_capacity;
  double left, top, right, bottom, remainder;
  DrawdoUiPhysicsConfig config;
} DrawdoUiWorld;
DrawdoUiPhysicsConfig drawdo_ui_physics_defaults(void);
DrawdoUiBody *drawdo_ui_physics_find(DrawdoUiWorld *, uint32_t);
bool drawdo_ui_physics_add(DrawdoUiWorld *, uint32_t, double, double, bool);
void drawdo_ui_physics_remove(DrawdoUiWorld *, uint32_t);
void drawdo_ui_physics_wake(DrawdoUiWorld *);
void drawdo_ui_physics_drag(DrawdoUiWorld *, uint32_t, bool, double, double);
bool drawdo_ui_physics_awake(const DrawdoUiWorld *);
bool drawdo_ui_physics_step(DrawdoUiWorld *, double);
void drawdo_ui_physics_free(DrawdoUiWorld *);
#endif
