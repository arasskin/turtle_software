#include <math.h>
#include <string.h>
#include <stdlib.h>
#include "drawdo_ui_physics.h"
#include "containers_array.h"
DrawdoUiPhysicsConfig drawdo_ui_physics_defaults(void) {
  return (DrawdoUiPhysicsConfig){2200, 150, 10, 300, 200, 15, 85, 4, 12, 3000};
}
DrawdoUiBody *drawdo_ui_physics_find(DrawdoUiWorld *w, uint32_t id) {
  for (size_t i = 0; i < w->count; i++)
    if (w->bodies[i].id == id)
      return w->bodies + i;
  return NULL;
}
bool drawdo_ui_physics_add(DrawdoUiWorld *w, uint32_t id, double x, double y, bool asleep) {
  if (!containers_array_reserve(&w->bodies, &w->capacity, w->count + 1, sizeof(DrawdoUiBody)) ||
      !containers_array_reserve(&w->scratch, &w->scratch_capacity, w->count + 1, sizeof(DrawdoUiBody)))
    return false;
  w->bodies[w->count++] = (DrawdoUiBody){.id = id, .x = x, .y = y, .sleeping = asleep};
  return true;
}
void drawdo_ui_physics_remove(DrawdoUiWorld *w, uint32_t id) {
  for (size_t i = 0; i < w->count; i++)
    if (w->bodies[i].id == id) {
      memmove(w->bodies + i, w->bodies + i + 1, (--w->count - i) * sizeof(DrawdoUiBody));
      break;
    }
}
void drawdo_ui_physics_wake(DrawdoUiWorld *w) {
  for (size_t i = 0; i < w->count; i++) {
    w->bodies[i].sleeping = false;
    w->bodies[i].still = 0;
  }
}
void drawdo_ui_physics_drag(DrawdoUiWorld *w, uint32_t id, bool begin, double vx, double vy) {
  DrawdoUiBody *b = drawdo_ui_physics_find(w, id);
  if (!b)
    return;
  b->dragging = begin;
  b->sleeping = false;
  b->still = 0;
  b->vx = begin ? 0 : vx;
  b->vy = begin ? 0 : vy;
  b->changed = true;
}
bool drawdo_ui_physics_awake(const DrawdoUiWorld *w) {
  for (size_t i = 0; i < w->count; i++)
    if (!w->bodies[i].sleeping || w->bodies[i].dragging)
      return true;
  return false;
}
static void drawdo_ui_force(const DrawdoUiWorld *w, const DrawdoUiBody *b, double *fx, double *fy, bool *contact) {
  const DrawdoUiPhysicsConfig *c = &w->config;
  double rx = 0, ry = 0;
  for (size_t i = 0; i < w->count; i++) {
    const DrawdoUiBody *o = w->bodies + i;
    if (o->id == b->id)
      continue;
    double dx = b->x - o->x, dy = b->y - o->y, d2 = dx * dx + dy * dy;
    if (d2 >= c->radius * c->radius)
      continue;
    if (d2 < 1e-6) {
      rx += b->id < o->id ? -c->repulsion : c->repulsion;
      continue;
    }
    double d = sqrt(d2), m = c->repulsion * (1 - d / c->radius) / d;
    rx += dx * m;
    ry += dy * m;
  }
  if (rx * rx + ry * ry < c->friction * c->friction)
    rx = ry = 0;
  *fx = rx + (b->x < w->left    ? c->stiffness * (w->left - b->x)
              : b->x > w->right ? c->stiffness * (w->right - b->x)
                                : 0);
  *fy = ry + (b->y < w->top      ? c->stiffness * (w->top - b->y)
              : b->y > w->bottom ? c->stiffness * (w->bottom - b->y)
                                 : 0);
  *contact = false;
  for (size_t i = 0; i < w->segment_count; i++) {
    DrawdoUiSegment s = w->segments[i];
    double r = c->obstacle_radius;
    if (b->x < fmin(s.x1, s.x2) - r || b->x > fmax(s.x1, s.x2) + r ||
        b->y < fmin(s.y1, s.y2) - r || b->y > fmax(s.y1, s.y2) + r)
      continue;
    double dx = s.x2 - s.x1, dy = s.y2 - s.y1, l = dx * dx + dy * dy;
    double t = l ? fmin(1, fmax(0, ((b->x - s.x1) * dx + (b->y - s.y1) * dy) / l)) : 0;
    double ex = b->x - s.x1 - t * dx, ey = b->y - s.y1 - t * dy, d = hypot(ex, ey);
    if (d >= r)
      continue;
    *contact = true;
    if (d < .001) {
      *fx += c->stiffness;
      continue;
    }
    double m = c->stiffness * (r - d) / d;
    *fx += ex * m;
    *fy += ey * m;
  }
}
bool drawdo_ui_physics_step(DrawdoUiWorld *w, double elapsed) {
  const double dt = 1.0 / 120.0;
  if (!isfinite(elapsed) || elapsed < 0)
    return false;
  if (!drawdo_ui_physics_awake(w)) {
    w->remainder = 0;
    return false;
  }
  w->remainder += fmin(elapsed, .05);
  bool moved = false;
  while (w->remainder + 1e-10 >= dt) {
    w->remainder -= dt;
    for (size_t i = 0; i < w->count; i++) {
      DrawdoUiBody b = w->bodies[i];
      const DrawdoUiPhysicsConfig *c = &w->config;
      if (!b.dragging) {
        double fx, fy;
        bool contact;
        drawdo_ui_force(w, &b, &fx, &fy, &contact);
        if (b.sleeping) {
          if (hypot(fx, fy) > c->friction) {
            b.sleeping = false;
            b.still = 0;
          }
        } else {
          bool wx = contact || b.x < w->left || b.x > w->right,
               wy = contact || b.y < w->top || b.y > w->bottom;
          b.vx = (b.vx + fx * dt) / (1 + (c->damping + (wx ? c->wall_damping : 0)) * dt);
          b.vy = (b.vy + fy * dt) / (1 + (c->damping + (wy ? c->wall_damping : 0)) * dt);
          double speed = hypot(b.vx, b.vy);
          if (speed > c->max_speed) {
            b.vx *= c->max_speed / speed;
            b.vy *= c->max_speed / speed;
          }
          b.x += b.vx * dt;
          b.y += b.vy * dt;
          b.changed = true;
          moved = true;
          b.still = speed < c->sleep_speed ? b.still + 1 : 0;
          if (b.still >= c->sleep_steps) {
            b.sleeping = true;
            b.vx = b.vy = 0;
          }
        }
      }
      w->scratch[i] = b;
    }
    memcpy(w->bodies, w->scratch, w->count * sizeof(DrawdoUiBody));
  }
  return moved;
}
void drawdo_ui_physics_free(DrawdoUiWorld *w) {
  free(w->bodies);
  free(w->scratch);
  free(w->segments);
  memset(w, 0, sizeof(*w));
}
