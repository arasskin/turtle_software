#ifndef DRAWDO_UI_COMPONENTS_H
#define DRAWDO_UI_COMPONENTS_H
#include "drawdo_ui_gpu.h"
#include "drawdo_ui_visibility.h"
#include <math.h>

/* Pure geometry. Split fractions are measured after reserving the gap. */
static inline DrawdoUiRect drawdo_ui_inset(DrawdoUiRect r, float pad) {
  float x = fminf(pad, r.w * .5f), y = fminf(pad, r.h * .5f);
  return (DrawdoUiRect){r.x+x, r.y+y, r.w-2*x, r.h-2*y};
}

static inline DrawdoUiRect drawdo_ui_align(DrawdoUiRect r, float w, float h, float x, float y) {
  return (DrawdoUiRect){r.x+(r.w-w)*x, r.y+(r.h-h)*y, w, h};
}

static inline DrawdoUiRect drawdo_ui_center(DrawdoUiRect r, float w, float h) {
  return drawdo_ui_align(r, w, h, .5f, .5f);
}

/* Indices start at zero. An invalid index returns an empty rectangle. */
static inline DrawdoUiRect drawdo_ui_split(DrawdoUiRect r, float fraction, float gap, unsigned index) {
  if (index >= 2) return (DrawdoUiRect){0};
  gap = fminf(r.w, fmaxf(0, gap));
  float w = (r.w-gap)*fminf(1, fmaxf(0, fraction));
  if (index == 0) return (DrawdoUiRect){r.x, r.y, w, r.h};
  return (DrawdoUiRect){r.x+w+gap, r.y, r.w-gap-w, r.h};
}

static inline DrawdoUiRect drawdo_ui_row(DrawdoUiRect r, float gap, unsigned count, unsigned index) {
  if (index >= count) return (DrawdoUiRect){0};
  gap = count>1 ? fminf(r.w/(count-1), fmaxf(0, gap)) : 0;
  float w = fmaxf(0, r.w-gap*(count-1))/count;
  return (DrawdoUiRect){r.x+index*(w+gap), r.y, w, r.h};
}

static inline DrawdoUiRect drawdo_ui_column(DrawdoUiRect r, float gap, unsigned count, unsigned index) {
  DrawdoUiRect cell = drawdo_ui_row((DrawdoUiRect){r.y,r.x,r.h,r.w}, gap, count, index);
  return (DrawdoUiRect){cell.y, cell.x, cell.h, cell.w};
}

/* App-owned attribute IDs. A visible component joins all nine fields.
 * A null label leaves that field to a separate presentation callback.
 * Removing x hides the component without discarding its other state. */
typedef struct {
  uint32_t draw, z, hit, subject, label, x, y, width, height;
} DrawdoUiComponentFields;

static inline void drawdo_ui_place_component(DatafriendEdit *edit, const DrawdoUiComponentFields *f, uint32_t id,
                                      DrawdoUiRect r, bool hit, const char *label) {
  if (r.w <= 0 || r.h <= 0) {
    datafriend_unset(edit, id, f->x);
    return;
  }
  if (f->draw) datafriend_set(edit, id, f->draw, datafriend_int(id));
  datafriend_set(edit, id, f->z, datafriend_int(id));
  datafriend_set(edit, id, f->hit, datafriend_bool(hit));
  datafriend_set(edit, id, f->subject, datafriend_int(id));
  if (label) datafriend_set(edit, id, f->label, datafriend_string_z(label));
  datafriend_set(edit, id, f->x, datafriend_real(r.x));
  datafriend_set(edit, id, f->y, datafriend_real(r.y));
  datafriend_set(edit, id, f->width, datafriend_real(r.w));
  datafriend_set(edit, id, f->height, datafriend_real(r.h));
}

/* One pointer, one capture. The caller owns the capture and supplies the
 * current hit, with zero for no hit. Only a matching release activates. */
static inline uint32_t drawdo_ui_component_press(uint32_t *capture, DrawdoUiPointerPhase phase, uint32_t hit) {
  if (phase == UI_POINTER_DOWN) *capture = hit;
  uint32_t activated = phase == UI_POINTER_UP && *capture == hit ? hit : 0;
  if (phase == UI_POINTER_UP || phase == UI_POINTER_CANCEL) *capture = 0;
  return activated;
}

/* Describe a button independently of layout and painting. The target and
 * revision distinguish e.g. two chats and two runs of the same chat.
 * Supply a distinct input row for each interactive presentation. */
typedef struct {
  uint32_t label, enabled, action, target, revision;
  uint32_t hover, capture, pressed_action, pressed_target, pressed_revision;
} DrawdoUiButtonFields;

typedef struct {
  const char *label;
  uint32_t action;
  int64_t target, revision;
  bool enabled;
} DrawdoUiButtonSpec;

static inline void drawdo_ui_set_button_spec(DatafriendEdit *e, const DrawdoUiButtonFields *f, uint32_t id, DrawdoUiButtonSpec b) {
  if (b.label) datafriend_set(e, id, f->label, datafriend_string_z(b.label));
  datafriend_set(e, id, f->enabled, datafriend_bool(b.enabled));
  datafriend_set(e, id, f->action, datafriend_int(b.action));
  datafriend_set(e, id, f->target, datafriend_int(b.target));
  datafriend_set(e, id, f->revision, datafriend_int(b.revision));
}

static inline int64_t drawdo_ui_button_number(DatafriendDatabase *s, uint32_t id, uint32_t attr) {
  DatafriendValue raw;
  int64_t n = 0;
  return datafriend_get(s, id, attr, &raw) == DF_OK && datafriend_value_int(raw, &n) == DF_OK ? n : 0;
}

/* Ordinary hit regions can share capture with buttons. Their action is
 * their component ID. A disabled or incomplete button cannot activate. */
static inline uint32_t drawdo_ui_button_action(DatafriendDatabase *s, const DrawdoUiButtonFields *f, uint32_t id) {
  if (!id) return 0;
  DatafriendValue raw;
  bool enabled = false;
  int64_t op;
  DatafriendStatus status = datafriend_get(s, id, f->action, &raw);
  if (status == DF_ABSENT) return id;
  if (status != DF_OK || datafriend_value_int(raw, &op) != DF_OK || op <= 0 || op > UINT32_MAX) return 0;
  if (datafriend_get(s, id, f->enabled, &raw) != DF_OK ||
      datafriend_value_bool(raw, &enabled) != DF_OK || !enabled) return 0;
  return (uint32_t)op;
}

static inline bool drawdo_ui_button_matches(DatafriendDatabase *s, const DrawdoUiButtonFields *f,
                                     uint32_t row, uint32_t over, uint32_t action) {
  return action && drawdo_ui_button_number(s, row, f->capture) == over &&
         drawdo_ui_button_number(s, row, f->pressed_action) == action &&
         drawdo_ui_button_number(s, row, f->pressed_target) == drawdo_ui_button_number(s, over, f->target) &&
         drawdo_ui_button_number(s, row, f->pressed_revision) == drawdo_ui_button_number(s, over, f->revision);
}

static inline void drawdo_ui_capture_action(DatafriendEdit *e, DatafriendDatabase *s, const DrawdoUiButtonFields *f,
                                     uint32_t row, uint32_t id) {
  uint32_t op=drawdo_ui_button_action(s,f,id);
  datafriend_set(e,row,f->capture,datafriend_int(op ? id : 0));
  datafriend_set(e,row,f->pressed_action,datafriend_int(op));
  datafriend_set(e,row,f->pressed_target,datafriend_int(op ? drawdo_ui_button_number(s,id,f->target) : 0));
  datafriend_set(e,row,f->pressed_revision,datafriend_int(op ? drawdo_ui_button_number(s,id,f->revision) : 0));
}

/* Apply edits between samples. This lower level form supports multiple views of
 * the same entity and ordinary hit regions. Only the row owns interaction state. */
static inline uint32_t drawdo_ui_button_input(DatafriendDatabase *s, DatafriendEdit *e, const DrawdoUiButtonFields *f,
                                       uint32_t row, DrawdoUiPointerPhase phase, uint32_t over) {
  if (phase==UI_POINTER_CANCEL) over=0;
  datafriend_set(e,row,f->hover,datafriend_int(over));
  if (phase==UI_POINTER_DOWN) drawdo_ui_capture_action(e,s,f,row,over);
  if (phase==UI_POINTER_UP || phase==UI_POINTER_CANCEL) drawdo_ui_capture_action(e,s,f,row,0);
  if (phase!=UI_POINTER_UP || !drawdo_ui_button_matches(s,f,row,over,drawdo_ui_button_action(s,f,over))) return 0;
  return over;
}

/* Conventional transient keys match Studio's existing saved queries.
 * A workspace with other keys can still use the mapped helpers above. */
enum {
  UI_ENABLED = DF_TRANSIENT | 1821u,
  UI_ACTION = DF_TRANSIENT | 1852u, UI_ACTION_TARGET, UI_ACTION_REVISION,
  UI_PRESS_ACTION, UI_PRESS_TARGET, UI_PRESS_REVISION,
  UI_BACKGROUND, UI_HOVERED, UI_PRESSED, UI_ACTIVATED,
  UI_CHECKED, UI_MINIMUM, UI_MAXIMUM, UI_VALUE, UI_INPUT_TEXT
};
static const DrawdoUiComponentFields ui_components = {
#ifdef DRAWDO_LAYOUT_VISIBILITY
  0, // Complete bounds and z place the component. Removing x hides it.
#else
  DF_TRANSIENT|30u,
#endif
  DF_TRANSIENT|31u, DF_TRANSIENT|32u, DF_TRANSIENT|38u, DF_TRANSIENT|37u,
  DF_TRANSIENT|33u, DF_TRANSIENT|34u, DF_TRANSIENT|35u, DF_TRANSIENT|36u
};
static const DrawdoUiButtonFields ui_buttons = {
  DF_TRANSIENT|37u, UI_ENABLED, UI_ACTION, UI_ACTION_TARGET, UI_ACTION_REVISION,
  DF_TRANSIENT|40u, DF_TRANSIENT|41u, UI_PRESS_ACTION, UI_PRESS_TARGET, UI_PRESS_REVISION
};

static inline void drawdo_ui_set_bounds(DatafriendEdit *e, uint32_t id, DrawdoUiRect r) {
  if (r.w<=0 || r.h<=0) { datafriend_unset(e, id, ui_components.x); return; }
  datafriend_set(e, id, ui_components.x, datafriend_real(r.x));
  datafriend_set(e, id, ui_components.y, datafriend_real(r.y));
  datafriend_set(e, id, ui_components.width, datafriend_real(r.w));
  datafriend_set(e, id, ui_components.height, datafriend_real(r.h));
}
static inline void drawdo_ui_set_label(DatafriendEdit *e, uint32_t id, const char *label) {
  datafriend_set(e, id, ui_components.label, datafriend_string_z(label));
}
static inline void drawdo_ui_set_visible(DatafriendEdit *e, uint32_t id, bool visible) {
  if (!ui_components.draw) {
    if (!visible) datafriend_unset(e, id, ui_components.x);
    return;
  }
  if (visible) datafriend_set(e, id, ui_components.draw, datafriend_int(id));
  else datafriend_unset(e, id, ui_components.draw);
}
static inline void drawdo_ui_set_interactive(DatafriendEdit *e, uint32_t id, bool hit) {
  datafriend_set(e, id, ui_components.hit, datafriend_bool(hit));
}
static inline void drawdo_ui_set_background(DatafriendEdit *e, uint32_t id, uint32_t color) {
  datafriend_set(e, id, UI_BACKGROUND, datafriend_int(color));
}
static inline void drawdo_ui_set_enabled(DatafriendEdit *e, uint32_t id, bool enabled) {
  datafriend_set(e, id, UI_ENABLED, datafriend_bool(enabled));
}
static inline void drawdo_ui_set_hovered(DatafriendEdit *e, uint32_t id, bool hovered) {
  datafriend_set(e, id, UI_HOVERED, datafriend_bool(hovered));
}
static inline void drawdo_ui_set_pressed(DatafriendEdit *e, uint32_t id, bool pressed) {
  datafriend_set(e, id, UI_PRESSED, datafriend_bool(pressed));
}
static inline void drawdo_ui_set_activated(DatafriendEdit *e, uint32_t id, int64_t serial) {
  datafriend_set(e, id, UI_ACTIVATED, datafriend_int(serial));
}

static inline int64_t drawdo_ui_read_int(DatafriendView *v, uint32_t id, uint32_t field) {
  DatafriendValue raw;
  int64_t n = 0;
  return datafriend_view_get(v,id,field,&raw)==DF_OK && datafriend_value_int(raw,&n)==DF_OK ? n : 0;
}
static inline bool drawdo_ui_read_bool(DatafriendView *v, uint32_t id, uint32_t field) {
  DatafriendValue raw;
  bool b = false;
  return datafriend_view_get(v,id,field,&raw)==DF_OK && datafriend_value_bool(raw,&b)==DF_OK && b;
}
static inline DrawdoUiRect drawdo_ui_bounds(DatafriendView *v, uint32_t id) {
  double a[4];
  for (unsigned i=0; i<4; ++i) {
    DatafriendValue raw;
    if (datafriend_view_get(v,id,ui_components.x+i,&raw)!=DF_OK || datafriend_value_real(raw,&a[i])!=DF_OK)
      return (DrawdoUiRect){0};
  }
  return (DrawdoUiRect){a[0],a[1],a[2],a[3]};
}
static inline const char *drawdo_ui_get_label(DatafriendView *v, uint32_t id) {
  const char *s=datafriend_view_text_z(v,id,ui_components.label);
  return s ? s : "";
}
static inline bool drawdo_ui_visible(DatafriendView *v, uint32_t id) {
  DrawdoUiRect r=drawdo_ui_bounds(v,id);
  return r.w>0 && r.h>0 && (!ui_components.draw || drawdo_ui_read_int(v,id,ui_components.draw)!=0);
}
static inline bool drawdo_ui_interactive(DatafriendView *v, uint32_t id) { return drawdo_ui_read_bool(v,id,ui_components.hit); }
static inline bool drawdo_ui_enabled(DatafriendView *v, uint32_t id) { return drawdo_ui_read_bool(v,id,UI_ENABLED); }
static inline bool drawdo_ui_hovered(DatafriendView *v, uint32_t id) { return drawdo_ui_read_bool(v,id,UI_HOVERED); }
static inline bool drawdo_ui_pressed(DatafriendView *v, uint32_t id) { return drawdo_ui_read_bool(v,id,UI_PRESSED); }
static inline int64_t drawdo_ui_activated(DatafriendView *v, uint32_t id) { return drawdo_ui_read_int(v,id,UI_ACTIVATED); }
static inline uint32_t drawdo_ui_background(DatafriendView *v, uint32_t id) { return drawdo_ui_read_int(v,id,UI_BACKGROUND); }

/* Caller owns the clauses. Append constraints before handing them to Datafriend. */
enum { UI_VISIBLE_FIELDS=9, UI_CONTROL_FIELDS=22, UI_BUTTON_FIELDS=UI_CONTROL_FIELDS };
static inline DatafriendQuerySpec drawdo_ui_query_visible(DatafriendMatch m[UI_VISIBLE_FIELDS]) {
  const DrawdoUiComponentFields *f=&ui_components;
  uint32_t keys[]={f->draw,f->z,f->hit,f->x,f->y,f->width,f->height,f->label,f->subject};
  for (unsigned i=0; i<UI_VISIBLE_FIELDS; ++i)
    m[i]=(DatafriendMatch){datafriend_var(0),keys[i],datafriend_var(i+1),true};
  unsigned skip = !f->draw;
  return (DatafriendQuerySpec){m+skip,UI_VISIBLE_FIELDS-skip,false};
}
static inline DatafriendQuerySpec drawdo_ui_query_interactive(DatafriendMatch m[UI_VISIBLE_FIELDS]) {
  DatafriendQuerySpec q=drawdo_ui_query_visible(m);
  m[2].value=datafriend_bool(true);
  return q;
}
static inline DatafriendQuerySpec drawdo_ui_query_controls(DatafriendMatch m[UI_CONTROL_FIELDS]) {
  DatafriendQuerySpec q=drawdo_ui_query_visible(m);
  uint32_t keys[]={UI_ACTION,UI_ENABLED,UI_ACTION_TARGET,UI_ACTION_REVISION,UI_BACKGROUND,
                   UI_HOVERED,UI_PRESSED,UI_ACTIVATED,
                   UI_CHECKED,UI_MINIMUM,UI_MAXIMUM,UI_VALUE,UI_INPUT_TEXT};
  for (unsigned i=0; i<sizeof keys/sizeof *keys; ++i) {
    m[UI_VISIBLE_FIELDS+i]=(DatafriendMatch){datafriend_var(0),keys[i],datafriend_var(UI_VISIBLE_FIELDS+i+1),DF_PULL};
    ++q.count;
  }
  return q;
}
static inline DatafriendQuerySpec drawdo_ui_query_buttons(DatafriendMatch m[UI_BUTTON_FIELDS]) {
  DatafriendQuerySpec q=drawdo_ui_query_controls(m);
  m[UI_VISIBLE_FIELDS].project=true;
  m[UI_VISIBLE_FIELDS+1].project=true;
  return q;
}
static inline DatafriendQuerySpec drawdo_ui_query_activation(DatafriendMatch m[1], uint32_t id) {
  m[0]=(DatafriendMatch){datafriend_entity(id),UI_ACTIVATED,datafriend_var(0),true};
  return (DatafriendQuerySpec){m,1,false};
}

/* A short-lived description. The label returned by drawdo_ui_get_button belongs to the view.
 * Only the interaction callback writes hovered, pressed and activated. */
typedef struct {
  DrawdoUiRect bounds;
  const char *label;
  uint32_t background;
  bool enabled;
  uint32_t action;
  int64_t target, revision;
  bool hovered, pressed;
  int64_t activated;
} DrawdoUiButton;

static inline void drawdo_ui_set_button(DatafriendEdit *e, uint32_t id, DrawdoUiButton b) {
  drawdo_ui_set_bounds(e,id,b.bounds);
  drawdo_ui_set_visible(e,id,true);
  drawdo_ui_set_interactive(e,id,true);
  datafriend_set(e,id,ui_components.z,datafriend_int(id));
  datafriend_set(e,id,ui_components.subject,datafriend_int(id));
  if (b.label) drawdo_ui_set_label(e,id,b.label);
  drawdo_ui_set_background(e,id,b.background);
  drawdo_ui_set_enabled(e,id,b.enabled);
  datafriend_set(e,id,UI_ACTION,datafriend_int(b.action ? b.action : id));
  datafriend_set(e,id,UI_ACTION_TARGET,datafriend_int(b.target));
  datafriend_set(e,id,UI_ACTION_REVISION,datafriend_int(b.revision));
}
static inline DrawdoUiButton drawdo_ui_get_button(DatafriendView *v, uint32_t id) {
  return (DrawdoUiButton){
    .bounds=drawdo_ui_bounds(v,id), .label=drawdo_ui_get_label(v,id), .background=drawdo_ui_background(v,id),
    .enabled=drawdo_ui_enabled(v,id), .action=drawdo_ui_read_int(v,id,UI_ACTION),
    .target=drawdo_ui_read_int(v,id,UI_ACTION_TARGET), .revision=drawdo_ui_read_int(v,id,UI_ACTION_REVISION),
    .hovered=drawdo_ui_hovered(v,id), .pressed=drawdo_ui_pressed(v,id), .activated=drawdo_ui_activated(v,id)
  };
}

/* Capture is per presentation. Snapshot the operation at press time, including
 * the target and revision, so releasing over a replaced action cannot fire it. */
static inline uint32_t drawdo_ui_captured(DatafriendDatabase *s, uint32_t row) {
  return drawdo_ui_button_number(s,row,ui_buttons.capture);
}
static inline void drawdo_ui_set_capture(DatafriendEdit *e, DatafriendDatabase *s, uint32_t row, uint32_t id) {
  drawdo_ui_capture_action(e,s,&ui_buttons,row,id);
}

/* Supply the topmost hit or zero. Apply the edit between ordered samples.
 * Leaving the button removes pressed feedback but keeps capture until release. */
static inline uint32_t drawdo_ui_interact_button(DatafriendDatabase *s, DatafriendEdit *e, uint32_t row,
                                          DrawdoUiPointerPhase phase, uint32_t over, int64_t serial) {
  uint32_t old=drawdo_ui_button_number(s,row,ui_buttons.hover);
  uint32_t captured=drawdo_ui_captured(s,row);
  if (phase==UI_POINTER_CANCEL || !over || !drawdo_ui_button_number(s,over,UI_ACTION)) over=0;
  uint32_t op=drawdo_ui_button_action(s,&ui_buttons,over);
  bool matches=drawdo_ui_button_matches(s,&ui_buttons,row,over,op);
  datafriend_set(e,row,ui_buttons.hover,datafriend_int(over));
  if (old && old!=over) drawdo_ui_set_hovered(e,old,false);
  if (captured && captured!=over) drawdo_ui_set_pressed(e,captured,false);
  if (over) {
    drawdo_ui_set_hovered(e,over,op!=0);
    drawdo_ui_set_pressed(e,over,op && (phase==UI_POINTER_DOWN || (phase!=UI_POINTER_UP && matches)));
  }
  if (phase==UI_POINTER_DOWN) drawdo_ui_set_capture(e,s,row,over);
  if (phase==UI_POINTER_UP || phase==UI_POINTER_CANCEL) drawdo_ui_set_capture(e,s,row,0);
  if (phase!=UI_POINTER_UP || !matches || serial<=0) return 0;
  drawdo_ui_set_activated(e,over,serial);
  return over;
}

/* Layout owns the control description. Values have separate setters so that
 * layout, input and application callbacks can run in any order. */
typedef struct {
  DrawdoUiRect bounds;
  bool enabled, checked;
  const char *label;
} DrawdoUiToggle;
typedef struct {
  DrawdoUiRect bounds;
  double min, max;
  bool enabled;
  double value;
  const char *label;
} DrawdoUiSlider;
typedef struct {
  DrawdoUiRect bounds;
  const char *placeholder;
  bool enabled;
  const char *text;
} DrawdoUiInput;

static inline void drawdo_ui_set_checked(DatafriendEdit *e, uint32_t id, bool checked) {
  datafriend_set(e,id,UI_CHECKED,datafriend_bool(checked));
}
static inline void drawdo_ui_set_value(DatafriendEdit *e, uint32_t id, double value) {
  if (isfinite(value)) datafriend_set(e,id,UI_VALUE,datafriend_real(value));
  else e->failed=true;
}
static inline void drawdo_ui_set_input_text(DatafriendEdit *e, uint32_t id, const char *text) {
  datafriend_set(e,id,UI_INPUT_TEXT,datafriend_string_z(text ? text : ""));
}
static inline double drawdo_ui_read_real(DatafriendView *v, uint32_t id, uint32_t field) {
  DatafriendValue raw;
  double value;
  return datafriend_view_get(v,id,field,&raw)==DF_OK && datafriend_value_real(raw,&value)==DF_OK &&
         isfinite(value) ? value : 0;
}

static inline bool drawdo_ui_checked(DatafriendView *v, uint32_t id) { return drawdo_ui_read_bool(v,id,UI_CHECKED); }
static inline double drawdo_ui_value(DatafriendView *v, uint32_t id) { return drawdo_ui_read_real(v,id,UI_VALUE); }
static inline const char *drawdo_ui_input_text(DatafriendView *v, uint32_t id) {
  const char *text=datafriend_view_text_z(v,id,UI_INPUT_TEXT);
  return text ? text : "";
}

/* Reuse button capture without replacing a caller's background, target or revision. */
static inline void drawdo_ui_place_control(DatafriendEdit *e, uint32_t id, DrawdoUiRect bounds, bool enabled, const char *label) {
  drawdo_ui_place_component(e,&ui_components,id,bounds,true,label ? label : "");
  drawdo_ui_set_enabled(e,id,enabled);
  datafriend_set(e,id,UI_ACTION,datafriend_int(id));
}
static inline void drawdo_ui_set_toggle(DatafriendEdit *e, uint32_t id, DrawdoUiToggle t) {
  drawdo_ui_place_control(e,id,t.bounds,t.enabled,t.label);
}
static inline DrawdoUiToggle drawdo_ui_get_toggle(DatafriendView *v, uint32_t id) {
  return (DrawdoUiToggle){drawdo_ui_bounds(v,id),drawdo_ui_enabled(v,id),drawdo_ui_checked(v,id),drawdo_ui_get_label(v,id)};
}
static inline void drawdo_ui_set_slider(DatafriendEdit *e, uint32_t id, DrawdoUiSlider s) {
  if (!isfinite(s.min) || !isfinite(s.max) || s.max<=s.min || !isfinite(s.max-s.min)) {
    e->failed=true;
    return;
  }
  drawdo_ui_place_control(e,id,s.bounds,s.enabled,s.label);
  datafriend_set(e,id,UI_MINIMUM,datafriend_real(s.min));
  datafriend_set(e,id,UI_MAXIMUM,datafriend_real(s.max));
}
static inline DrawdoUiSlider drawdo_ui_get_slider(DatafriendView *v, uint32_t id) {
  return (DrawdoUiSlider){drawdo_ui_bounds(v,id),drawdo_ui_read_real(v,id,UI_MINIMUM),drawdo_ui_read_real(v,id,UI_MAXIMUM),
                     drawdo_ui_enabled(v,id),drawdo_ui_value(v,id),drawdo_ui_get_label(v,id)};
}
static inline void drawdo_ui_set_input(DatafriendEdit *e, uint32_t id, DrawdoUiInput input) {
  drawdo_ui_place_control(e,id,input.bounds,input.enabled,input.placeholder);
}
static inline DrawdoUiInput drawdo_ui_get_input(DatafriendView *v, uint32_t id) {
  return (DrawdoUiInput){drawdo_ui_bounds(v,id),drawdo_ui_get_label(v,id),drawdo_ui_enabled(v,id),drawdo_ui_input_text(v,id)};
}

/* Call drawdo_ui_interact_button once per sample for the whole surface. Dispatch
 * the returned activation to a toggle, or feed a slider its pointer samples
 * in that same edit. Captured drags keep tracking outside the hit region. */
static inline bool drawdo_ui_interact_toggle(DatafriendEdit *e, DatafriendView *v, uint32_t activated) {
  if (!activated || !drawdo_ui_visible(v,activated) || !drawdo_ui_enabled(v,activated)) return false;
  drawdo_ui_set_checked(e,activated,!drawdo_ui_checked(v,activated));
  return true;
}
static inline float drawdo_ui_slider_radius(DrawdoUiRect r) {
  return fminf(8.f,fminf(r.h*.5f,r.w*.25f));
}
static inline bool drawdo_ui_interact_slider(DatafriendDatabase *ns, DatafriendEdit *e, uint32_t row, DatafriendView *v,
                                      uint32_t id, DrawdoUiPointerPhase phase, uint32_t over, float x) {
  if (phase!=UI_POINTER_DOWN && phase!=UI_POINTER_MOVE && phase!=UI_POINTER_UP) return false;
  if (!id || !isfinite(x) || !drawdo_ui_visible(v,id) || !drawdo_ui_interactive(v,id)) return false;
  uint32_t op=drawdo_ui_button_action(ns,&ui_buttons,id);
  if (!op || (phase==UI_POINTER_DOWN ? id!=over : !drawdo_ui_button_matches(ns,&ui_buttons,row,id,op)))
    return false;
  DrawdoUiSlider s=drawdo_ui_get_slider(v,id);
  if (!s.enabled || s.max<=s.min || !isfinite(s.max-s.min)) return false;
  float r=drawdo_ui_slider_radius(s.bounds);
  double f=(x-s.bounds.x-r)/(s.bounds.w-2*r);
  drawdo_ui_set_value(e,id,f<=0 ? s.min : f>=1 ? s.max : s.min+(s.max-s.min)*f);
  return true;
}
/* The caller selects the focused entity. Accept the complete text from an
 * editor, leaving selection, IME composition and undo with that editor. */
static inline bool drawdo_ui_interact_input(DatafriendEdit *e, DatafriendView *v, uint32_t focused, const char *text) {
  if (!focused || !text || !drawdo_ui_visible(v,focused) || !drawdo_ui_enabled(v,focused)) return false;
  const char *old=datafriend_view_text_z(v,focused,UI_INPUT_TEXT);
  if (old && !strcmp(old,text)) return false;
  drawdo_ui_set_input_text(e,focused,text);
  return true;
}

static inline void drawdo_ui_draw_pill(DrawdoUiCanvas c, DrawdoUiRect r, float radius, uint32_t color) {
  float y = r.y + r.h / 2;
  radius = fminf(radius, fminf(r.w, r.h) / 2);
  if (radius <= 0) return;
  drawdo_ui_draw_dot(c, (DrawdoUiPoint){r.x + radius, y}, radius, color);
  drawdo_ui_draw_rect(c, (DrawdoUiRect){r.x + radius, y - radius, r.w - 2 * radius, 2 * radius}, color);
  drawdo_ui_draw_dot(c, (DrawdoUiPoint){r.x + r.w - radius, y}, radius, color);
}

/* Optional paint for a text button. Reserve space for a trailing icon
 * without changing its hit region. Custom controls can skip this step. */
typedef struct {
  uint32_t fill, ink;
  float radius, font, scale, trailing;
} DrawdoUiButtonStyle;

static inline void drawdo_ui_draw_button(DrawdoUiCanvas c, DrawdoUiRect r, const char *label, DrawdoUiButtonStyle style) {
  if (r.w <= 0 || r.h <= 0) return;
  float d = fminf(style.radius, fminf(r.w, r.h) * .5f);
  if (d <= 0) drawdo_ui_draw_rect(c, r, style.fill);
  else if (d == r.h * .5f) drawdo_ui_draw_pill(c, r, d, style.fill);
  else {
    drawdo_ui_draw_pill(c, (DrawdoUiRect){r.x, r.y, r.w, 2*d}, d, style.fill);
    drawdo_ui_draw_pill(c, (DrawdoUiRect){r.x, r.y+r.h-2*d, r.w, 2*d}, d, style.fill);
    drawdo_ui_draw_rect(c, (DrawdoUiRect){r.x, r.y+d, r.w, r.h-2*d}, style.fill);
  }
  DrawdoUiLabel text;
  float w = r.w - style.trailing;
  if (label && *label && w > 0 && drawdo_ui_text(&text, label, style.font, style.scale, w, r.h))
    drawdo_ui_draw_label(drawdo_ui_clip(c, r), text, r.x + fmaxf(0, w-text.content_width)*.5f, r.y + (r.h-text.h)*.5f, style.ink);
}

/* The workspace resolves color tokens and chooses typography. */
static inline void drawdo_ui_draw_text_button(DrawdoUiCanvas c, DrawdoUiButton b, DrawdoUiButtonStyle style) {
  if (b.enabled && b.pressed) b.bounds.y += 1;
  drawdo_ui_draw_button(c,b.bounds,b.label,style);
}

/* Optional paint. Supply resolved colors, including any disabled/hover
 * variants. Slider drawing and pointer mapping use the same endpoints. */
typedef struct { uint32_t track, fill, thumb; } DrawdoUiTrackStyle;

static inline void drawdo_ui_draw_toggle(DrawdoUiCanvas c, DrawdoUiToggle t, DrawdoUiTrackStyle style) {
  DrawdoUiRect b=t.bounds;
  if (b.w<=0 || b.h<=0) return;
  float r=fminf(b.h*.5f,b.w*.25f);
  DrawdoUiRect track=drawdo_ui_center(b,b.w,2*r);
  drawdo_ui_draw_pill(c,track,r,t.checked ? style.fill : style.track);
  drawdo_ui_draw_dot(c,(DrawdoUiPoint){b.x+(t.checked ? b.w-r : r),b.y+b.h*.5f},r*.8f,style.thumb);
}
static inline void drawdo_ui_draw_slider(DrawdoUiCanvas c, DrawdoUiSlider s, DrawdoUiTrackStyle style) {
  DrawdoUiRect b=s.bounds;
  if (b.w<=0 || b.h<=0 || s.max<=s.min || !isfinite(s.max-s.min)) return;
  float r=drawdo_ui_slider_radius(b), h=fminf(4.f,r);
  float f=fminf(1,fmaxf(0,(s.value-s.min)/(s.max-s.min)));
  float x=b.x+r+(b.w-2*r)*f, y=b.y+b.h*.5f;
  DrawdoUiRect track={b.x+r-h*.5f,y-h*.5f,b.w-2*r+h,h};
  drawdo_ui_draw_pill(c,track,h*.5f,style.track);
  track.w=x-track.x+h*.5f;
  drawdo_ui_draw_pill(c,track,h*.5f,style.fill);
  drawdo_ui_draw_dot(c,(DrawdoUiPoint){x,y},r,style.thumb);
}
typedef struct {
  uint32_t fill, ink, placeholder;
  float radius, font, scale, padding;
} DrawdoUiInputStyle;
static inline void drawdo_ui_draw_input(DrawdoUiCanvas c, DrawdoUiInput input, DrawdoUiInputStyle style) {
  DrawdoUiRect r=input.bounds;
  if (r.w<=0 || r.h<=0) return;
  drawdo_ui_draw_button(c,r,NULL,(DrawdoUiButtonStyle){.fill=style.fill,.radius=style.radius});
  bool empty=!input.text || !*input.text;
  const char *s=empty ? input.placeholder : input.text;
  r.x+=style.padding;
  r.w-=2*style.padding;
  DrawdoUiLabel text;
  if (s && *s && r.w>0 && drawdo_ui_text(&text,s,style.font,style.scale,r.w,r.h))
    drawdo_ui_draw_label(drawdo_ui_clip(c,r),text,r.x,r.y+(r.h-text.h)*.5f,empty ? style.placeholder : style.ink);
}

/* Adjacent buttons, in visual order. The selection belongs to the caller. */
typedef struct {
  uint32_t track, fill, selected, ink, hover;
  float inset, font, scale;
} DrawdoUiSegmentStyle;
static inline void drawdo_ui_draw_segments(DrawdoUiCanvas c, const DrawdoUiButton *items, unsigned count,
                                    unsigned selected, DrawdoUiSegmentStyle style) {
  if (!count) return;
  DrawdoUiRect bar=items[0].bounds;
  for (unsigned i=0;i<count;i++) {
    DrawdoUiRect r=items[i].bounds;
    if (r.w<=0 || r.h<=0) return;
    bar.w=r.x+r.w-bar.x;
  }
  drawdo_ui_draw_pill(c,bar,bar.h*.5f,style.track);
  for (unsigned i=0;i<count;i++) {
    DrawdoUiButton b=items[i];
    DrawdoUiRect r=b.bounds;
    if (i==selected) {
      DrawdoUiRect pill=drawdo_ui_inset(r,style.inset);
      drawdo_ui_draw_pill(c,pill,pill.h*.5f,style.fill);
    }
    uint32_t ink=i==selected ? style.selected : b.enabled && b.hovered ? style.hover : style.ink;
    DrawdoUiLabel text;
    if (b.label && *b.label && drawdo_ui_text(&text,b.label,style.font,style.scale,r.w,r.h))
      drawdo_ui_draw_label(drawdo_ui_clip(c,r),text,r.x+fmaxf(0,r.w-text.content_width)*.5f,r.y+(r.h-text.h)*.5f,ink);
  }
}
#endif
