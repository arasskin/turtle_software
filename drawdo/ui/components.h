#ifndef DRAWDO_UI_COMPONENTS_H
#define DRAWDO_UI_COMPONENTS_H
#include "ui/gpu.h"
#include "ui/visibility.h"
#include <math.h>

/* App-owned attribute IDs. A visible component joins all nine fields.
 * A null label leaves that field to a separate presentation callback.
 * Removing x hides the component without discarding its other state. */
typedef struct {
  uint32_t draw, z, hit, subject, label, x, y, width, height;
} ui_component_fields;

static inline void ui_place_component(df_edit *edit, const ui_component_fields *f, uint32_t id,
                                      ui_rect r, bool hit, const char *label) {
  if (r.w <= 0 || r.h <= 0) {
    df_edit_unset(edit, id, f->x);
    return;
  }
  df_edit_set(edit, id, f->draw, df_int(id));
  df_edit_set(edit, id, f->z, df_int(id));
  df_edit_set(edit, id, f->hit, df_bool(hit));
  df_edit_set(edit, id, f->subject, df_int(id));
  if (label) df_edit_set(edit, id, f->label, df_string_z(label));
  df_edit_set(edit, id, f->x, df_real(r.x));
  df_edit_set(edit, id, f->y, df_real(r.y));
  df_edit_set(edit, id, f->width, df_real(r.w));
  df_edit_set(edit, id, f->height, df_real(r.h));
}

/* One pointer, one capture. The caller owns the capture and supplies the
 * current hit, with zero for no hit. Only a matching release activates. */
static inline uint32_t ui_component_press(uint32_t *capture, ui_pointer_phase phase, uint32_t hit) {
  if (phase == UI_POINTER_DOWN) *capture = hit;
  uint32_t activated = phase == UI_POINTER_UP && *capture == hit ? hit : 0;
  if (phase == UI_POINTER_UP || phase == UI_POINTER_CANCEL) *capture = 0;
  return activated;
}

static inline void ui_draw_pill(ui_canvas c, ui_rect r, float radius, uint32_t color) {
  float y = r.y + r.h / 2;
  radius = fminf(radius, fminf(r.w, r.h) / 2);
  if (radius <= 0) return;
  ui_draw_dot(c, (ui_point){r.x + radius, y}, radius, color);
  ui_draw_rect(c, (ui_rect){r.x + radius, y - radius, r.w - 2 * radius, 2 * radius}, color);
  ui_draw_dot(c, (ui_point){r.x + r.w - radius, y}, radius, color);
}
#endif
