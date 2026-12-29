#ifndef FRIENDS_PHYSICS_H
#define FRIENDS_PHYSICS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct physics_config {
  double repulsion, radius, damping, friction, stiffness, wall_damping;
  double obstacle_radius, sleep_speed, sleep_steps, max_speed;
} physics_config;
typedef struct body {
  uint32_t id;
  double x, y, vx, vy;
  unsigned still;
  bool sleeping, dragging, changed;
} body;
typedef struct segment {
  double x1, y1, x2, y2;
} segment;
typedef struct world {
  body *bodies, *scratch;
  size_t count, capacity, scratch_capacity;
  segment *segments;
  size_t segment_count, segment_capacity;
  double left, top, right, bottom, remainder;
  physics_config config;
} world;
physics_config drawdo_physics_defaults(void);
body *drawdo_physics_find(world *, uint32_t);
bool drawdo_physics_add(world *, uint32_t, double, double, bool);
void drawdo_physics_remove(world *, uint32_t);
void drawdo_physics_wake(world *);
void drawdo_physics_drag(world *, uint32_t, bool, double, double);
bool drawdo_physics_awake(const world *);
bool drawdo_physics_step(world *, double);
void drawdo_physics_free(world *);
#endif
