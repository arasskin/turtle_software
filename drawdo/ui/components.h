#ifndef DRAWDO_UI_COMPONENTS_H
#define DRAWDO_UI_COMPONENTS_H
#include "ui/gpu.h"
#include "ui/visibility.h"
#include <math.h>

/* Pure geometry. Split fractions are measured after reserving the gap. */
static inline ui_rect ui_inset(ui_rect r, float pad) {
  float x = fminf(pad, r.w * .5f), y = fminf(pad, r.h * .5f);
  return (ui_rect){r.x+x, r.y+y, r.w-2*x, r.h-2*y};
}

static inline ui_rect ui_align(ui_rect r, float w, float h, float x, float y) {
  return (ui_rect){r.x+(r.w-w)*x, r.y+(r.h-h)*y, w, h};
}

static inline ui_rect ui_center(ui_rect r, float w, float h) {
  return ui_align(r, w, h, .5f, .5f);
}

/* Indices start at zero. An invalid index returns an empty rectangle. */
static inline ui_rect ui_split(ui_rect r, float fraction, float gap, unsigned index) {
  if (index >= 2) return (ui_rect){0};
  gap = fminf(r.w, fmaxf(0, gap));
  float w = (r.w-gap)*fminf(1, fmaxf(0, fraction));
  if (index == 0) return (ui_rect){r.x, r.y, w, r.h};
  return (ui_rect){r.x+w+gap, r.y, r.w-gap-w, r.h};
}

static inline ui_rect ui_row(ui_rect r, float gap, unsigned count, unsigned index) {
  if (index >= count) return (ui_rect){0};
  gap = count>1 ? fminf(r.w/(count-1), fmaxf(0, gap)) : 0;
  float w = fmaxf(0, r.w-gap*(count-1))/count;
  return (ui_rect){r.x+index*(w+gap), r.y, w, r.h};
}

static inline ui_rect ui_column(ui_rect r, float gap, unsigned count, unsigned index) {
  ui_rect cell = ui_row((ui_rect){r.y,r.x,r.h,r.w}, gap, count, index);
  return (ui_rect){cell.y, cell.x, cell.h, cell.w};
}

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
  if (f->draw) df_edit_set(edit, id, f->draw, df_int(id));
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

/* Describe a button independently of layout and painting. The target and
 * revision distinguish e.g. two chats and two runs of the same chat.
 * Supply a distinct input row for each interactive presentation. */
typedef struct {
  uint32_t label, enabled, action, target, revision;
  uint32_t hover, capture, pressed_action, pressed_target, pressed_revision;
} ui_button_fields;

typedef struct {
  const char *label;
  uint32_t action;
  int64_t target, revision;
  bool enabled;
} ui_button_spec;

static inline void ui_set_button_spec(df_edit *e, const ui_button_fields *f, uint32_t id, ui_button_spec b) {
  if (b.label) df_edit_set(e, id, f->label, df_string_z(b.label));
  df_edit_set(e, id, f->enabled, df_bool(b.enabled));
  df_edit_set(e, id, f->action, df_int(b.action));
  df_edit_set(e, id, f->target, df_int(b.target));
  df_edit_set(e, id, f->revision, df_int(b.revision));
}

static inline int64_t ui_button_number(df_store *s, uint32_t id, uint32_t attr) {
  df_value raw;
  int64_t n = 0;
  return df_store_get(s, id, attr, &raw) == DF_OK && df_value_int(raw, &n) == DF_OK ? n : 0;
}

/* Ordinary hit regions can share capture with buttons. Their action is
 * their component ID. A disabled or incomplete button cannot activate. */
static inline uint32_t ui_button_action(df_store *s, const ui_button_fields *f, uint32_t id) {
  if (!id) return 0;
  df_value raw;
  bool enabled = false;
  int64_t op;
  df_status status = df_store_get(s, id, f->action, &raw);
  if (status == DF_ABSENT) return id;
  if (status != DF_OK || df_value_int(raw, &op) != DF_OK || op <= 0 || op > UINT32_MAX) return 0;
  if (df_store_get(s, id, f->enabled, &raw) != DF_OK ||
      df_value_bool(raw, &enabled) != DF_OK || !enabled) return 0;
  return (uint32_t)op;
}

static inline bool ui_button_matches(df_store *s, const ui_button_fields *f,
                                     uint32_t row, uint32_t over, uint32_t action) {
  return action && ui_button_number(s, row, f->capture) == over &&
         ui_button_number(s, row, f->pressed_action) == action &&
         ui_button_number(s, row, f->pressed_target) == ui_button_number(s, over, f->target) &&
         ui_button_number(s, row, f->pressed_revision) == ui_button_number(s, over, f->revision);
}

static inline void ui_capture_action(df_edit *e, df_store *s, const ui_button_fields *f,
                                     uint32_t row, uint32_t id) {
  uint32_t op=ui_button_action(s,f,id);
  df_edit_set(e,row,f->capture,df_int(op ? id : 0));
  df_edit_set(e,row,f->pressed_action,df_int(op));
  df_edit_set(e,row,f->pressed_target,df_int(op ? ui_button_number(s,id,f->target) : 0));
  df_edit_set(e,row,f->pressed_revision,df_int(op ? ui_button_number(s,id,f->revision) : 0));
}

/* Apply edits between samples. This lower level form supports multiple views of
 * the same entity and ordinary hit regions. Only the row owns interaction state. */
static inline uint32_t ui_button_input(df_store *s, df_edit *e, const ui_button_fields *f,
                                       uint32_t row, ui_pointer_phase phase, uint32_t over) {
  if (phase==UI_POINTER_CANCEL) over=0;
  df_edit_set(e,row,f->hover,df_int(over));
  if (phase==UI_POINTER_DOWN) ui_capture_action(e,s,f,row,over);
  if (phase==UI_POINTER_UP || phase==UI_POINTER_CANCEL) ui_capture_action(e,s,f,row,0);
  if (phase!=UI_POINTER_UP || !ui_button_matches(s,f,row,over,ui_button_action(s,f,over))) return 0;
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
static const ui_component_fields ui_components = {
#ifdef DRAWDO_LAYOUT_VISIBILITY
  0, // Complete bounds and z place the component. Removing x hides it.
#else
  DF_TRANSIENT|30u,
#endif
  DF_TRANSIENT|31u, DF_TRANSIENT|32u, DF_TRANSIENT|38u, DF_TRANSIENT|37u,
  DF_TRANSIENT|33u, DF_TRANSIENT|34u, DF_TRANSIENT|35u, DF_TRANSIENT|36u
};
static const ui_button_fields ui_buttons = {
  DF_TRANSIENT|37u, UI_ENABLED, UI_ACTION, UI_ACTION_TARGET, UI_ACTION_REVISION,
  DF_TRANSIENT|40u, DF_TRANSIENT|41u, UI_PRESS_ACTION, UI_PRESS_TARGET, UI_PRESS_REVISION
};

static inline void ui_set_bounds(df_edit *e, uint32_t id, ui_rect r) {
  if (r.w<=0 || r.h<=0) { df_edit_unset(e, id, ui_components.x); return; }
  df_edit_set(e, id, ui_components.x, df_real(r.x));
  df_edit_set(e, id, ui_components.y, df_real(r.y));
  df_edit_set(e, id, ui_components.width, df_real(r.w));
  df_edit_set(e, id, ui_components.height, df_real(r.h));
}
static inline void ui_set_label(df_edit *e, uint32_t id, const char *label) {
  df_edit_set(e, id, ui_components.label, df_string_z(label));
}
static inline void ui_set_visible(df_edit *e, uint32_t id, bool visible) {
  if (!ui_components.draw) {
    if (!visible) df_edit_unset(e, id, ui_components.x);
    return;
  }
  if (visible) df_edit_set(e, id, ui_components.draw, df_int(id));
  else df_edit_unset(e, id, ui_components.draw);
}
static inline void ui_set_interactive(df_edit *e, uint32_t id, bool hit) {
  df_edit_set(e, id, ui_components.hit, df_bool(hit));
}
static inline void ui_set_background(df_edit *e, uint32_t id, uint32_t color) {
  df_edit_set(e, id, UI_BACKGROUND, df_int(color));
}
static inline void ui_set_enabled(df_edit *e, uint32_t id, bool enabled) {
  df_edit_set(e, id, UI_ENABLED, df_bool(enabled));
}
static inline void ui_set_hovered(df_edit *e, uint32_t id, bool hovered) {
  df_edit_set(e, id, UI_HOVERED, df_bool(hovered));
}
static inline void ui_set_pressed(df_edit *e, uint32_t id, bool pressed) {
  df_edit_set(e, id, UI_PRESSED, df_bool(pressed));
}
static inline void ui_set_activated(df_edit *e, uint32_t id, int64_t serial) {
  df_edit_set(e, id, UI_ACTIVATED, df_int(serial));
}

static inline int64_t ui_read_int(df_view *v, uint32_t id, uint32_t field) {
  df_value raw;
  int64_t n = 0;
  return df_view_get(v,id,field,&raw)==DF_OK && df_value_int(raw,&n)==DF_OK ? n : 0;
}
static inline bool ui_read_bool(df_view *v, uint32_t id, uint32_t field) {
  df_value raw;
  bool b = false;
  return df_view_get(v,id,field,&raw)==DF_OK && df_value_bool(raw,&b)==DF_OK && b;
}
static inline ui_rect ui_bounds(df_view *v, uint32_t id) {
  double a[4];
  for (unsigned i=0; i<4; ++i) {
    df_value raw;
    if (df_view_get(v,id,ui_components.x+i,&raw)!=DF_OK || df_value_real(raw,&a[i])!=DF_OK)
      return (ui_rect){0};
  }
  return (ui_rect){a[0],a[1],a[2],a[3]};
}
static inline const char *ui_get_label(df_view *v, uint32_t id) {
  const char *s=df_view_text_z(v,id,ui_components.label);
  return s ? s : "";
}
static inline bool ui_visible(df_view *v, uint32_t id) {
  ui_rect r=ui_bounds(v,id);
  return r.w>0 && r.h>0 && (!ui_components.draw || ui_read_int(v,id,ui_components.draw)!=0);
}
static inline bool ui_interactive(df_view *v, uint32_t id) { return ui_read_bool(v,id,ui_components.hit); }
static inline bool ui_enabled(df_view *v, uint32_t id) { return ui_read_bool(v,id,UI_ENABLED); }
static inline bool ui_hovered(df_view *v, uint32_t id) { return ui_read_bool(v,id,UI_HOVERED); }
static inline bool ui_pressed(df_view *v, uint32_t id) { return ui_read_bool(v,id,UI_PRESSED); }
static inline int64_t ui_activated(df_view *v, uint32_t id) { return ui_read_int(v,id,UI_ACTIVATED); }
static inline uint32_t ui_background(df_view *v, uint32_t id) { return ui_read_int(v,id,UI_BACKGROUND); }

/* Caller owns the clauses. Append constraints before handing them to Datafriend. */
enum { UI_VISIBLE_FIELDS=9, UI_CONTROL_FIELDS=22, UI_BUTTON_FIELDS=UI_CONTROL_FIELDS };
static inline df_query_spec ui_query_visible(df_match m[UI_VISIBLE_FIELDS]) {
  const ui_component_fields *f=&ui_components;
  uint32_t keys[]={f->draw,f->z,f->hit,f->x,f->y,f->width,f->height,f->label,f->subject};
  for (unsigned i=0; i<UI_VISIBLE_FIELDS; ++i)
    m[i]=(df_match){df_var(0),keys[i],df_var(i+1),true};
  unsigned skip = !f->draw;
  return (df_query_spec){m+skip,UI_VISIBLE_FIELDS-skip,false};
}
static inline df_query_spec ui_query_interactive(df_match m[UI_VISIBLE_FIELDS]) {
  df_query_spec q=ui_query_visible(m);
  m[2].value=df_bool(true);
  return q;
}
static inline df_query_spec ui_query_controls(df_match m[UI_CONTROL_FIELDS]) {
  df_query_spec q=ui_query_visible(m);
  uint32_t keys[]={UI_ACTION,UI_ENABLED,UI_ACTION_TARGET,UI_ACTION_REVISION,UI_BACKGROUND,
                   UI_HOVERED,UI_PRESSED,UI_ACTIVATED,
                   UI_CHECKED,UI_MINIMUM,UI_MAXIMUM,UI_VALUE,UI_INPUT_TEXT};
  for (unsigned i=0; i<sizeof keys/sizeof *keys; ++i) {
    m[UI_VISIBLE_FIELDS+i]=(df_match){df_var(0),keys[i],df_var(UI_VISIBLE_FIELDS+i+1),DF_PULL};
    ++q.count;
  }
  return q;
}
static inline df_query_spec ui_query_buttons(df_match m[UI_BUTTON_FIELDS]) {
  df_query_spec q=ui_query_controls(m);
  m[UI_VISIBLE_FIELDS].project=true;
  m[UI_VISIBLE_FIELDS+1].project=true;
  return q;
}
static inline df_query_spec ui_query_activation(df_match m[1], uint32_t id) {
  m[0]=(df_match){df_entity(id),UI_ACTIVATED,df_var(0),true};
  return (df_query_spec){m,1,false};
}

/* A short-lived description. The label returned by ui_get_button belongs to the view.
 * Only the interaction callback writes hovered, pressed and activated. */
typedef struct {
  ui_rect bounds;
  const char *label;
  uint32_t background;
  bool enabled;
  uint32_t action;
  int64_t target, revision;
  bool hovered, pressed;
  int64_t activated;
} ui_button;

static inline void ui_set_button(df_edit *e, uint32_t id, ui_button b) {
  ui_set_bounds(e,id,b.bounds);
  ui_set_visible(e,id,true);
  ui_set_interactive(e,id,true);
  df_edit_set(e,id,ui_components.z,df_int(id));
  df_edit_set(e,id,ui_components.subject,df_int(id));
  if (b.label) ui_set_label(e,id,b.label);
  ui_set_background(e,id,b.background);
  ui_set_enabled(e,id,b.enabled);
  df_edit_set(e,id,UI_ACTION,df_int(b.action ? b.action : id));
  df_edit_set(e,id,UI_ACTION_TARGET,df_int(b.target));
  df_edit_set(e,id,UI_ACTION_REVISION,df_int(b.revision));
}
static inline ui_button ui_get_button(df_view *v, uint32_t id) {
  return (ui_button){
    .bounds=ui_bounds(v,id), .label=ui_get_label(v,id), .background=ui_background(v,id),
    .enabled=ui_enabled(v,id), .action=ui_read_int(v,id,UI_ACTION),
    .target=ui_read_int(v,id,UI_ACTION_TARGET), .revision=ui_read_int(v,id,UI_ACTION_REVISION),
    .hovered=ui_hovered(v,id), .pressed=ui_pressed(v,id), .activated=ui_activated(v,id)
  };
}

/* Capture is per presentation. Snapshot the operation at press time, including
 * the target and revision, so releasing over a replaced action cannot fire it. */
static inline uint32_t ui_captured(df_store *s, uint32_t row) {
  return ui_button_number(s,row,ui_buttons.capture);
}
static inline void ui_set_capture(df_edit *e, df_store *s, uint32_t row, uint32_t id) {
  ui_capture_action(e,s,&ui_buttons,row,id);
}

/* Supply the topmost hit or zero. Apply the edit between ordered samples.
 * Leaving the button removes pressed feedback but keeps capture until release. */
static inline uint32_t ui_interact_button(df_store *s, df_edit *e, uint32_t row,
                                          ui_pointer_phase phase, uint32_t over, int64_t serial) {
  uint32_t old=ui_button_number(s,row,ui_buttons.hover);
  uint32_t captured=ui_captured(s,row);
  if (phase==UI_POINTER_CANCEL || !over || !ui_button_number(s,over,UI_ACTION)) over=0;
  uint32_t op=ui_button_action(s,&ui_buttons,over);
  bool matches=ui_button_matches(s,&ui_buttons,row,over,op);
  df_edit_set(e,row,ui_buttons.hover,df_int(over));
  if (old && old!=over) ui_set_hovered(e,old,false);
  if (captured && captured!=over) ui_set_pressed(e,captured,false);
  if (over) {
    ui_set_hovered(e,over,op!=0);
    ui_set_pressed(e,over,op && (phase==UI_POINTER_DOWN || (phase!=UI_POINTER_UP && matches)));
  }
  if (phase==UI_POINTER_DOWN) ui_set_capture(e,s,row,over);
  if (phase==UI_POINTER_UP || phase==UI_POINTER_CANCEL) ui_set_capture(e,s,row,0);
  if (phase!=UI_POINTER_UP || !matches || serial<=0) return 0;
  ui_set_activated(e,over,serial);
  return over;
}

/* Layout owns the control description. Values have separate setters so that
 * layout, input and application callbacks can run in any order. */
typedef struct {
  ui_rect bounds;
  bool enabled, checked;
  const char *label;
} ui_toggle;
typedef struct {
  ui_rect bounds;
  double min, max;
  bool enabled;
  double value;
  const char *label;
} ui_slider;
typedef struct {
  ui_rect bounds;
  const char *placeholder;
  bool enabled;
  const char *text;
} ui_input;

static inline void ui_set_checked(df_edit *e, uint32_t id, bool checked) {
  df_edit_set(e,id,UI_CHECKED,df_bool(checked));
}
static inline void ui_set_value(df_edit *e, uint32_t id, double value) {
  if (isfinite(value)) df_edit_set(e,id,UI_VALUE,df_real(value));
  else e->failed=true;
}
static inline void ui_set_input_text(df_edit *e, uint32_t id, const char *text) {
  df_edit_set(e,id,UI_INPUT_TEXT,df_string_z(text ? text : ""));
}
static inline double ui_read_real(df_view *v, uint32_t id, uint32_t field) {
  df_value raw;
  double value;
  return df_view_get(v,id,field,&raw)==DF_OK && df_value_real(raw,&value)==DF_OK &&
         isfinite(value) ? value : 0;
}

static inline bool ui_checked(df_view *v, uint32_t id) { return ui_read_bool(v,id,UI_CHECKED); }
static inline double ui_value(df_view *v, uint32_t id) { return ui_read_real(v,id,UI_VALUE); }
static inline const char *ui_input_text(df_view *v, uint32_t id) {
  const char *text=df_view_text_z(v,id,UI_INPUT_TEXT);
  return text ? text : "";
}

/* Reuse button capture without replacing a caller's background, target or revision. */
static inline void ui_place_control(df_edit *e, uint32_t id, ui_rect bounds, bool enabled, const char *label) {
  ui_place_component(e,&ui_components,id,bounds,true,label ? label : "");
  ui_set_enabled(e,id,enabled);
  df_edit_set(e,id,UI_ACTION,df_int(id));
}
static inline void ui_set_toggle(df_edit *e, uint32_t id, ui_toggle t) {
  ui_place_control(e,id,t.bounds,t.enabled,t.label);
}
static inline ui_toggle ui_get_toggle(df_view *v, uint32_t id) {
  return (ui_toggle){ui_bounds(v,id),ui_enabled(v,id),ui_checked(v,id),ui_get_label(v,id)};
}
static inline void ui_set_slider(df_edit *e, uint32_t id, ui_slider s) {
  if (!isfinite(s.min) || !isfinite(s.max) || s.max<=s.min || !isfinite(s.max-s.min)) {
    e->failed=true;
    return;
  }
  ui_place_control(e,id,s.bounds,s.enabled,s.label);
  df_edit_set(e,id,UI_MINIMUM,df_real(s.min));
  df_edit_set(e,id,UI_MAXIMUM,df_real(s.max));
}
static inline ui_slider ui_get_slider(df_view *v, uint32_t id) {
  return (ui_slider){ui_bounds(v,id),ui_read_real(v,id,UI_MINIMUM),ui_read_real(v,id,UI_MAXIMUM),
                     ui_enabled(v,id),ui_value(v,id),ui_get_label(v,id)};
}
static inline void ui_set_input(df_edit *e, uint32_t id, ui_input input) {
  ui_place_control(e,id,input.bounds,input.enabled,input.placeholder);
}
static inline ui_input ui_get_input(df_view *v, uint32_t id) {
  return (ui_input){ui_bounds(v,id),ui_get_label(v,id),ui_enabled(v,id),ui_input_text(v,id)};
}

/* Call ui_interact_button once per sample for the whole surface. Dispatch
 * the returned activation to a toggle, or feed a slider its pointer samples
 * in that same edit. Captured drags keep tracking outside the hit region. */
static inline bool ui_interact_toggle(df_edit *e, df_view *v, uint32_t activated) {
  if (!activated || !ui_visible(v,activated) || !ui_enabled(v,activated)) return false;
  ui_set_checked(e,activated,!ui_checked(v,activated));
  return true;
}
static inline float ui_slider_radius(ui_rect r) {
  return fminf(8.f,fminf(r.h*.5f,r.w*.25f));
}
static inline bool ui_interact_slider(df_store *store, df_edit *e, uint32_t row, df_view *v,
                                      uint32_t id, ui_pointer_phase phase, uint32_t over, float x) {
  if (phase!=UI_POINTER_DOWN && phase!=UI_POINTER_MOVE && phase!=UI_POINTER_UP) return false;
  if (!id || !isfinite(x) || !ui_visible(v,id) || !ui_interactive(v,id)) return false;
  uint32_t op=ui_button_action(store,&ui_buttons,id);
  if (!op || (phase==UI_POINTER_DOWN ? id!=over : !ui_button_matches(store,&ui_buttons,row,id,op)))
    return false;
  ui_slider s=ui_get_slider(v,id);
  if (!s.enabled || s.max<=s.min || !isfinite(s.max-s.min)) return false;
  float r=ui_slider_radius(s.bounds);
  double f=(x-s.bounds.x-r)/(s.bounds.w-2*r);
  ui_set_value(e,id,f<=0 ? s.min : f>=1 ? s.max : s.min+(s.max-s.min)*f);
  return true;
}
/* The caller selects the focused entity. Accept the complete text from an
 * editor, leaving selection, IME composition and undo with that editor. */
static inline bool ui_interact_input(df_edit *e, df_view *v, uint32_t focused, const char *text) {
  if (!focused || !text || !ui_visible(v,focused) || !ui_enabled(v,focused)) return false;
  const char *old=df_view_text_z(v,focused,UI_INPUT_TEXT);
  if (old && !strcmp(old,text)) return false;
  ui_set_input_text(e,focused,text);
  return true;
}

static inline void ui_draw_pill(ui_canvas c, ui_rect r, float radius, uint32_t color) {
  float y = r.y + r.h / 2;
  radius = fminf(radius, fminf(r.w, r.h) / 2);
  if (radius <= 0) return;
  ui_draw_dot(c, (ui_point){r.x + radius, y}, radius, color);
  ui_draw_rect(c, (ui_rect){r.x + radius, y - radius, r.w - 2 * radius, 2 * radius}, color);
  ui_draw_dot(c, (ui_point){r.x + r.w - radius, y}, radius, color);
}

/* Optional paint for a text button. Reserve space for a trailing icon
 * without changing its hit region. Custom controls can skip this step. */
typedef struct {
  uint32_t fill, ink;
  float radius, font, scale, trailing;
} ui_button_style;

static inline void ui_draw_button(ui_canvas c, ui_rect r, const char *label, ui_button_style style) {
  if (r.w <= 0 || r.h <= 0) return;
  float d = fminf(style.radius, fminf(r.w, r.h) * .5f);
  if (d <= 0) ui_draw_rect(c, r, style.fill);
  else if (d == r.h * .5f) ui_draw_pill(c, r, d, style.fill);
  else {
    ui_draw_pill(c, (ui_rect){r.x, r.y, r.w, 2*d}, d, style.fill);
    ui_draw_pill(c, (ui_rect){r.x, r.y+r.h-2*d, r.w, 2*d}, d, style.fill);
    ui_draw_rect(c, (ui_rect){r.x, r.y+d, r.w, r.h-2*d}, style.fill);
  }
  ui_label text;
  float w = r.w - style.trailing;
  if (label && *label && w > 0 && ui_text(&text, label, style.font, style.scale, w, r.h))
    ui_draw_label(ui_clip(c, r), text, r.x + fmaxf(0, w-text.content_width)*.5f, r.y + (r.h-text.h)*.5f, style.ink);
}

/* The workspace resolves color tokens and chooses typography. */
static inline void ui_draw_text_button(ui_canvas c, ui_button b, ui_button_style style) {
  if (b.enabled && b.pressed) b.bounds.y += 1;
  ui_draw_button(c,b.bounds,b.label,style);
}

/* Optional paint. Supply resolved colors, including any disabled/hover
 * variants. Slider drawing and pointer mapping use the same endpoints. */
typedef struct { uint32_t track, fill, thumb; } ui_track_style;

static inline void ui_draw_toggle(ui_canvas c, ui_toggle t, ui_track_style style) {
  ui_rect b=t.bounds;
  if (b.w<=0 || b.h<=0) return;
  float r=fminf(b.h*.5f,b.w*.25f);
  ui_rect track=ui_center(b,b.w,2*r);
  ui_draw_pill(c,track,r,t.checked ? style.fill : style.track);
  ui_draw_dot(c,(ui_point){b.x+(t.checked ? b.w-r : r),b.y+b.h*.5f},r*.8f,style.thumb);
}
static inline void ui_draw_slider(ui_canvas c, ui_slider s, ui_track_style style) {
  ui_rect b=s.bounds;
  if (b.w<=0 || b.h<=0 || s.max<=s.min || !isfinite(s.max-s.min)) return;
  float r=ui_slider_radius(b), h=fminf(4.f,r);
  float f=fminf(1,fmaxf(0,(s.value-s.min)/(s.max-s.min)));
  float x=b.x+r+(b.w-2*r)*f, y=b.y+b.h*.5f;
  ui_rect track={b.x+r-h*.5f,y-h*.5f,b.w-2*r+h,h};
  ui_draw_pill(c,track,h*.5f,style.track);
  track.w=x-track.x+h*.5f;
  ui_draw_pill(c,track,h*.5f,style.fill);
  ui_draw_dot(c,(ui_point){x,y},r,style.thumb);
}
typedef struct {
  uint32_t fill, ink, placeholder;
  float radius, font, scale, padding;
} ui_input_style;
static inline void ui_draw_input(ui_canvas c, ui_input input, ui_input_style style) {
  ui_rect r=input.bounds;
  if (r.w<=0 || r.h<=0) return;
  ui_draw_button(c,r,NULL,(ui_button_style){.fill=style.fill,.radius=style.radius});
  bool empty=!input.text || !*input.text;
  const char *s=empty ? input.placeholder : input.text;
  r.x+=style.padding;
  r.w-=2*style.padding;
  ui_label text;
  if (s && *s && r.w>0 && ui_text(&text,s,style.font,style.scale,r.w,r.h))
    ui_draw_label(ui_clip(c,r),text,r.x,r.y+(r.h-text.h)*.5f,empty ? style.placeholder : style.ink);
}

/* Adjacent buttons, in visual order. The selection belongs to the caller. */
typedef struct {
  uint32_t track, fill, selected, ink, hover;
  float inset, font, scale;
} ui_segment_style;
static inline void ui_draw_segments(ui_canvas c, const ui_button *items, unsigned count,
                                    unsigned selected, ui_segment_style style) {
  if (!count) return;
  ui_rect bar=items[0].bounds;
  for (unsigned i=0;i<count;i++) {
    ui_rect r=items[i].bounds;
    if (r.w<=0 || r.h<=0) return;
    bar.w=r.x+r.w-bar.x;
  }
  ui_draw_pill(c,bar,bar.h*.5f,style.track);
  for (unsigned i=0;i<count;i++) {
    ui_button b=items[i];
    ui_rect r=b.bounds;
    if (i==selected) {
      ui_rect pill=ui_inset(r,style.inset);
      ui_draw_pill(c,pill,pill.h*.5f,style.fill);
    }
    uint32_t ink=i==selected ? style.selected : b.enabled && b.hovered ? style.hover : style.ink;
    ui_label text;
    if (b.label && *b.label && ui_text(&text,b.label,style.font,style.scale,r.w,r.h))
      ui_draw_label(ui_clip(c,r),text,r.x+fmaxf(0,r.w-text.content_width)*.5f,r.y+(r.h-text.h)*.5f,ink);
  }
}
#endif
