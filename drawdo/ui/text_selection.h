#ifndef DRAWDO_UI_TEXT_SELECTION_H
#define DRAWDO_UI_TEXT_SELECTION_H
#include "ui/components.h"
#include "ui/text_geometry.h"
#include <string.h>
extern void *calloc(size_t,size_t);
extern void free(void *);

// Blocks increase in reading order. Zero means this view has no text focus.
// Keep offsets in the document, independent of wrapping or scrolling.
typedef struct { unsigned block, offset; } ui_text_point;
typedef struct {
  ui_text_point anchor, focus;
  bool dragging;
  unsigned clicks, originStart, originEnd;
  double time, x, y;
} ui_text_selection;
#define UI_ANCHOR_BLOCK (DF_TRANSIENT | 4300u)
#define UI_ANCHOR_OFFSET (DF_TRANSIENT | 4301u)
#define UI_FOCUS_BLOCK (DF_TRANSIENT | 4302u)
#define UI_FOCUS_OFFSET (DF_TRANSIENT | 4303u)
#define UI_SELECTING (DF_TRANSIENT | 4304u)
#define UI_TEXT_CLICKS (DF_TRANSIENT | 4305u)
#define UI_TEXT_ORIGIN_START (DF_TRANSIENT | 4306u)
#define UI_TEXT_ORIGIN_END (DF_TRANSIENT | 4307u)
#define UI_TEXT_TIME (DF_TRANSIENT | 4308u)
#define UI_TEXT_X (DF_TRANSIENT | 4309u)
#define UI_TEXT_Y (DF_TRANSIENT | 4310u)

static inline ui_text_selection drawdo_get_text_selection(df_store *s, unsigned row) {
  ui_text_selection v = {0};
  v.anchor.block = drawdo_button_number(s,row,UI_ANCHOR_BLOCK);
  if (!v.anchor.block) return v;
  v.anchor.offset = drawdo_button_number(s,row,UI_ANCHOR_OFFSET);
  v.focus.block = drawdo_button_number(s,row,UI_FOCUS_BLOCK);
  v.focus.offset = drawdo_button_number(s,row,UI_FOCUS_OFFSET);
  v.dragging = drawdo_button_number(s,row,UI_SELECTING) != 0;
  v.clicks = drawdo_button_number(s,row,UI_TEXT_CLICKS);
  v.originStart = drawdo_button_number(s,row,UI_TEXT_ORIGIN_START);
  v.originEnd = drawdo_button_number(s,row,UI_TEXT_ORIGIN_END);
  df_value b;
  if (df_store_get(s,row,UI_TEXT_TIME,&b)==DF_OK) df_value_real(b,&v.time);
  if (df_store_get(s,row,UI_TEXT_X,&b)==DF_OK) df_value_real(b,&v.x);
  if (df_store_get(s,row,UI_TEXT_Y,&b)==DF_OK) df_value_real(b,&v.y);
  return v;
}
static inline void drawdo_set_text_selection(df_edit *e, unsigned row, ui_text_selection v) {
  df_set(e,row,UI_ANCHOR_BLOCK,df_int(v.anchor.block));
  df_set(e,row,UI_ANCHOR_OFFSET,df_int(v.anchor.offset));
  df_set(e,row,UI_FOCUS_BLOCK,df_int(v.focus.block));
  df_set(e,row,UI_FOCUS_OFFSET,df_int(v.focus.offset));
  df_set(e,row,UI_SELECTING,df_int(v.dragging));
  df_set(e,row,UI_TEXT_CLICKS,df_int(v.clicks));
  df_set(e,row,UI_TEXT_ORIGIN_START,df_int(v.originStart));
  df_set(e,row,UI_TEXT_ORIGIN_END,df_int(v.originEnd));
  df_set(e,row,UI_TEXT_TIME,df_real(v.time));
  df_set(e,row,UI_TEXT_X,df_real(v.x));
  df_set(e,row,UI_TEXT_Y,df_real(v.y));
}
static inline bool drawdo_text_before(ui_text_point a, ui_text_point b) {
  return a.block < b.block || (a.block == b.block && a.offset < b.offset);
}
static inline ui_text_range drawdo_get_selected_range(ui_text_selection v, unsigned block, unsigned length) {
  ui_text_point a=v.anchor, b=v.focus;
  if (drawdo_text_before(b,a)) { a=v.focus; b=v.anchor; }
  if (!a.block || block<a.block || block>b.block) return (ui_text_range){0};
  unsigned start=block==a.block?a.offset:0;
  unsigned end=block==b.block && b.offset<length?b.offset:length;
  return start<end?(ui_text_range){start,end}:(ui_text_range){0};
}

// Pure gesture calculation. The caller chooses the document, owns focus,
// and commits the resulting selection to its presentation row.
static inline ui_text_selection drawdo_get_text_gesture(ui_text_selection v, ui_pointer_event ev,
                                                         unsigned block, ui_text_hit hit) {
  bool press = ev.phase==UI_POINTER_DOWN;
  if (press) {
    bool again=block==v.anchor.block && ev.time>v.time && ev.time-v.time<=.45 &&
               fabs(ev.point.x-v.x)<=4 && fabs(ev.point.y-v.y)<=4;
    v.clicks=again && v.clicks<3?v.clicks+1:1;
    v.time=ev.time;
    v.x=ev.point.x;
    v.y=ev.point.y;
  }
  ui_text_range r=v.clicks==3?hit.paragraph:v.clicks==2?hit.word:(ui_text_range){hit.offset,hit.offset};
  if (press) {
    v.anchor.block=block;
    v.originStart=r.start;
    v.originEnd=r.end;
  }
  bool reverse=drawdo_text_before((ui_text_point){block,r.start},(ui_text_point){v.anchor.block,v.originStart});
  v.anchor.offset=reverse?v.originEnd:v.originStart;
  v.focus=(ui_text_point){block,reverse?r.start:r.end};
  v.dragging=ev.phase!=UI_POINTER_UP;
  return v;
}

enum { UI_TEXT_IGNORE, UI_TEXT_CLEAR, UI_TEXT_SELECT, UI_TEXT_ALL, UI_TEXT_COPY };
// The application translates keyboard shortcuts and decides which view has focus.
static inline unsigned drawdo_get_text_action(ui_text_selection v, ui_pointer_phase phase,
                                          bool over, unsigned keyAction) {
  if (phase==UI_POINTER_DOWN) return over?UI_TEXT_SELECT:UI_TEXT_CLEAR;
  if (!v.anchor.block) return UI_TEXT_IGNORE;
  if (phase==UI_POINTER_CANCEL) return UI_TEXT_CLEAR;
  if (v.dragging && (phase==UI_POINTER_MOVE || phase==UI_POINTER_UP)) return UI_TEXT_SELECT;
  return keyAction;
}

// Caller owns the NUL-terminated UTF-8 result. Supply IDs in reading order.
// Return NULL for no selected text or allocation failure.
static inline char *drawdo_get_selected_labels(df_view *view, const unsigned *ids, unsigned count,
                                           ui_text_selection selection) {
  size_t capacity=0, used=0;
  for (unsigned i=0;i<count;i++) {
    const char *s=drawdo_get_label(view,ids[i]);
    ui_text_range r=drawdo_get_selected_range(selection,ids[i],strlen(s));
    size_t n=r.end-r.start;
    if (!n) continue;
    if (n>=SIZE_MAX-capacity) return NULL;
    capacity+=n+1;
  }
  if (!capacity) return NULL;
  char *text=calloc(capacity,1);
  if (!text) return NULL;
  for (unsigned i=0;i<count;i++) {
    const char *s=drawdo_get_label(view,ids[i]);
    ui_text_range r=drawdo_get_selected_range(selection,ids[i],strlen(s));
    if (r.end<=r.start) continue;
    if (used) text[used++]='\n';
    memcpy(text+used,s+r.start,r.end-r.start);
    used+=r.end-r.start;
  }
  return text;
}

// Optional Datafriend handoff for hosts that service clipboard requests.
// The application supplies its own attribute IDs and operation number.
typedef struct {
  uint32_t payload, request, serial, consumed;
  int64_t operation;
} ui_copy_fields;

static inline void drawdo_set_copy_request(df_edit *e, unsigned row, const ui_copy_fields *fields,
                                       int64_t serial, const char *text, size_t length) {
  if (!length || !text) return;
  df_set(e,row,fields->payload,df_bytes_value(text,length));
  df_set(e,row,fields->request,df_int(fields->operation));
  df_set(e,row,fields->serial,df_int(serial));
  df_set(e,row,fields->consumed,df_int(serial));
}

typedef struct { ui_rect local[4], *rects; unsigned count; } ui_text_highlight;
static inline void drawdo_get_text_highlight(ui_text_highlight *h, const ui_text_layout *line,
                                         unsigned start, unsigned end) {
  h->rects=h->local;
  h->count=drawdo_get_text_rects(line,start,end,h->local,4);
  if (h->count>4) {
    unsigned n=h->count;
    h->rects=calloc(n,sizeof(ui_rect));
    h->count=h->rects?drawdo_get_text_rects(line,start,end,h->rects,n):0;
    if (h->count>n) h->count=n;
  }
}
static inline void drawdo_draw_text_highlight(ui_canvas c, const ui_text_highlight *h,
                                           float x, float y, unsigned color) {
  for (unsigned i=0;i<h->count;i++) {
    ui_rect r=h->rects[i];
    r.x+=x; r.y+=y;
    drawdo_draw_rect(c,r,color);
  }
}
static inline void drawdo_free_text_highlight(ui_text_highlight *h) {
  if (h->rects!=h->local) free(h->rects);
}

// A centered label uses the same component facts as other controls. A null
// label lets a separate subscription supply the text.
typedef struct {
  ui_rect bounds;
  ui_point origin;
  ui_text_layout layout;
  ui_label label;
} ui_selectable_text;
static inline void drawdo_set_selectable_text(df_edit *e, unsigned id, ui_rect bounds, const char *label) {
  drawdo_place_component(e,&ui_components,id,bounds,true,label);
}
static inline ui_selectable_text drawdo_get_selectable_text(df_view *v, unsigned id, float font, float scale) {
  ui_rect r=drawdo_bounds(v,id);
  const char *s=drawdo_get_label(v,id);
  ui_selectable_text t={.bounds=r};
  if (s && *s && drawdo_text(&t.label,s,font,scale,r.w,r.h)) {
    t.layout=(ui_text_layout){s,strlen(s),font,scale,r.w,r.h};
    t.origin.x=drawdo_pixel_align(r.x+fmaxf(0,r.w-t.label.content_width)*.5f,scale);
    t.origin.y=drawdo_pixel_align(r.y+(r.h-t.label.h)*.5f,scale);
  }
  return t;
}
static inline void drawdo_draw_selectable_text(ui_canvas c, ui_selectable_text t, ui_text_range range,
                                             unsigned ink, unsigned highlight) {
  if (!t.layout.length) return;
  c=drawdo_clip(c,t.bounds);
  if (range.end>range.start) {
    ui_text_highlight h;
    drawdo_get_text_highlight(&h,&t.layout,range.start,range.end);
    drawdo_draw_text_highlight(c,&h,t.origin.x,t.origin.y,highlight);
    drawdo_free_text_highlight(&h);
  }
  drawdo_draw_label(c,t.label,t.origin.x,t.origin.y,ink);
}
#endif
