#ifndef DRAWDO_UI_TEXT_SELECTION_H
#define DRAWDO_UI_TEXT_SELECTION_H
#include "drawdo_ui_components.h"
#include "drawdo_ui_text_geometry.h"
#include <string.h>
extern void *calloc(size_t,size_t);
extern void free(void *);

// Blocks increase in reading order. Zero means this view has no text focus.
// Keep offsets in the document, independent of wrapping or scrolling.
typedef struct { unsigned block, offset; } DrawdoUiTextPoint;
typedef struct {
  DrawdoUiTextPoint anchor, focus;
  bool dragging;
  unsigned clicks, originStart, originEnd;
  double time, x, y;
} DrawdoUiTextSelection;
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

static inline DrawdoUiTextSelection drawdo_ui_get_text_selection(DatafriendDatabase *s, unsigned row) {
  DrawdoUiTextSelection v = {0};
  v.anchor.block = drawdo_ui_button_number(s,row,UI_ANCHOR_BLOCK);
  if (!v.anchor.block) return v;
  v.anchor.offset = drawdo_ui_button_number(s,row,UI_ANCHOR_OFFSET);
  v.focus.block = drawdo_ui_button_number(s,row,UI_FOCUS_BLOCK);
  v.focus.offset = drawdo_ui_button_number(s,row,UI_FOCUS_OFFSET);
  v.dragging = drawdo_ui_button_number(s,row,UI_SELECTING) != 0;
  v.clicks = drawdo_ui_button_number(s,row,UI_TEXT_CLICKS);
  v.originStart = drawdo_ui_button_number(s,row,UI_TEXT_ORIGIN_START);
  v.originEnd = drawdo_ui_button_number(s,row,UI_TEXT_ORIGIN_END);
  DatafriendValue b;
  if (datafriend_get(s,row,UI_TEXT_TIME,&b)==DF_OK) datafriend_value_real(b,&v.time);
  if (datafriend_get(s,row,UI_TEXT_X,&b)==DF_OK) datafriend_value_real(b,&v.x);
  if (datafriend_get(s,row,UI_TEXT_Y,&b)==DF_OK) datafriend_value_real(b,&v.y);
  return v;
}
static inline void drawdo_ui_set_text_selection(DatafriendEdit *e, unsigned row, DrawdoUiTextSelection v) {
  datafriend_set(e,row,UI_ANCHOR_BLOCK,datafriend_int(v.anchor.block));
  datafriend_set(e,row,UI_ANCHOR_OFFSET,datafriend_int(v.anchor.offset));
  datafriend_set(e,row,UI_FOCUS_BLOCK,datafriend_int(v.focus.block));
  datafriend_set(e,row,UI_FOCUS_OFFSET,datafriend_int(v.focus.offset));
  datafriend_set(e,row,UI_SELECTING,datafriend_int(v.dragging));
  datafriend_set(e,row,UI_TEXT_CLICKS,datafriend_int(v.clicks));
  datafriend_set(e,row,UI_TEXT_ORIGIN_START,datafriend_int(v.originStart));
  datafriend_set(e,row,UI_TEXT_ORIGIN_END,datafriend_int(v.originEnd));
  datafriend_set(e,row,UI_TEXT_TIME,datafriend_real(v.time));
  datafriend_set(e,row,UI_TEXT_X,datafriend_real(v.x));
  datafriend_set(e,row,UI_TEXT_Y,datafriend_real(v.y));
}
static inline bool drawdo_ui_text_before(DrawdoUiTextPoint a, DrawdoUiTextPoint b) {
  return a.block < b.block || (a.block == b.block && a.offset < b.offset);
}
static inline DrawdoUiTextRange drawdo_ui_get_selected_range(DrawdoUiTextSelection v, unsigned block, unsigned length) {
  DrawdoUiTextPoint a=v.anchor, b=v.focus;
  if (drawdo_ui_text_before(b,a)) { a=v.focus; b=v.anchor; }
  if (!a.block || block<a.block || block>b.block) return (DrawdoUiTextRange){0};
  unsigned start=block==a.block?a.offset:0;
  unsigned end=block==b.block && b.offset<length?b.offset:length;
  return start<end?(DrawdoUiTextRange){start,end}:(DrawdoUiTextRange){0};
}

// Pure gesture calculation. The caller chooses the document, owns focus,
// and commits the resulting selection to its presentation row.
static inline DrawdoUiTextSelection drawdo_ui_get_text_gesture(DrawdoUiTextSelection v, DrawdoUiPointerEvent ev,
                                                         unsigned block, DrawdoUiTextHit hit) {
  bool press = ev.phase==UI_POINTER_DOWN;
  if (press) {
    bool again=block==v.anchor.block && ev.time>v.time && ev.time-v.time<=.45 &&
               fabs(ev.point.x-v.x)<=4 && fabs(ev.point.y-v.y)<=4;
    v.clicks=again && v.clicks<3?v.clicks+1:1;
    v.time=ev.time;
    v.x=ev.point.x;
    v.y=ev.point.y;
  }
  DrawdoUiTextRange r=v.clicks==3?hit.paragraph:v.clicks==2?hit.word:(DrawdoUiTextRange){hit.offset,hit.offset};
  if (press) {
    v.anchor.block=block;
    v.originStart=r.start;
    v.originEnd=r.end;
  }
  bool reverse=drawdo_ui_text_before((DrawdoUiTextPoint){block,r.start},(DrawdoUiTextPoint){v.anchor.block,v.originStart});
  v.anchor.offset=reverse?v.originEnd:v.originStart;
  v.focus=(DrawdoUiTextPoint){block,reverse?r.start:r.end};
  v.dragging=ev.phase!=UI_POINTER_UP;
  return v;
}

enum { UI_TEXT_IGNORE, UI_TEXT_CLEAR, UI_TEXT_SELECT, UI_TEXT_ALL, UI_TEXT_COPY };
// The application translates keyboard shortcuts and decides which view has focus.
static inline unsigned drawdo_ui_get_text_action(DrawdoUiTextSelection v, DrawdoUiPointerPhase phase,
                                          bool over, unsigned keyAction) {
  if (phase==UI_POINTER_DOWN) return over?UI_TEXT_SELECT:UI_TEXT_CLEAR;
  if (!v.anchor.block) return UI_TEXT_IGNORE;
  if (phase==UI_POINTER_CANCEL) return UI_TEXT_CLEAR;
  if (v.dragging && (phase==UI_POINTER_MOVE || phase==UI_POINTER_UP)) return UI_TEXT_SELECT;
  return keyAction;
}

// Caller owns the NUL-terminated UTF-8 result. Supply IDs in reading order.
// Return NULL for no selected text or allocation failure.
static inline char *drawdo_ui_get_selected_labels(DatafriendView *view, const unsigned *ids, unsigned count,
                                           DrawdoUiTextSelection selection) {
  size_t capacity=0, used=0;
  for (unsigned i=0;i<count;i++) {
    const char *s=drawdo_ui_get_label(view,ids[i]);
    DrawdoUiTextRange r=drawdo_ui_get_selected_range(selection,ids[i],strlen(s));
    size_t n=r.end-r.start;
    if (!n) continue;
    if (n>=SIZE_MAX-capacity) return NULL;
    capacity+=n+1;
  }
  if (!capacity) return NULL;
  char *text=calloc(capacity,1);
  if (!text) return NULL;
  for (unsigned i=0;i<count;i++) {
    const char *s=drawdo_ui_get_label(view,ids[i]);
    DrawdoUiTextRange r=drawdo_ui_get_selected_range(selection,ids[i],strlen(s));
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
} DrawdoUiCopyFields;

static inline void drawdo_ui_set_copy_request(DatafriendEdit *e, unsigned row, const DrawdoUiCopyFields *fields,
                                       int64_t serial, const char *text, size_t length) {
  if (!length || !text) return;
  datafriend_set(e,row,fields->payload,datafriend_bytes_value(text,length));
  datafriend_set(e,row,fields->request,datafriend_int(fields->operation));
  datafriend_set(e,row,fields->serial,datafriend_int(serial));
  datafriend_set(e,row,fields->consumed,datafriend_int(serial));
}

typedef struct { DrawdoUiRect local[4], *rects; unsigned count; } DrawdoUiTextHighlight;
static inline void drawdo_ui_get_text_highlight(DrawdoUiTextHighlight *h, const DrawdoUiTextLayout *line,
                                         unsigned start, unsigned end) {
  h->rects=h->local;
  h->count=drawdo_ui_get_text_rects(line,start,end,h->local,4);
  if (h->count>4) {
    unsigned n=h->count;
    h->rects=calloc(n,sizeof(DrawdoUiRect));
    h->count=h->rects?drawdo_ui_get_text_rects(line,start,end,h->rects,n):0;
    if (h->count>n) h->count=n;
  }
}
static inline void drawdo_ui_draw_text_highlight(DrawdoUiCanvas c, const DrawdoUiTextHighlight *h,
                                           float x, float y, unsigned color) {
  for (unsigned i=0;i<h->count;i++) {
    DrawdoUiRect r=h->rects[i];
    r.x+=x; r.y+=y;
    drawdo_ui_draw_rect(c,r,color);
  }
}
static inline void drawdo_ui_free_text_highlight(DrawdoUiTextHighlight *h) {
  if (h->rects!=h->local) free(h->rects);
}

// A centered label uses the same component facts as other controls. A null
// label lets a separate subscription supply the text.
typedef struct {
  DrawdoUiRect bounds;
  DrawdoUiPoint origin;
  DrawdoUiTextLayout layout;
  DrawdoUiLabel label;
} DrawdoUiSelectableText;
static inline void drawdo_ui_set_selectable_text(DatafriendEdit *e, unsigned id, DrawdoUiRect bounds, const char *label) {
  drawdo_ui_place_component(e,&ui_components,id,bounds,true,label);
}
static inline DrawdoUiSelectableText drawdo_ui_get_selectable_text(DatafriendView *v, unsigned id, float font, float scale) {
  DrawdoUiRect r=drawdo_ui_bounds(v,id);
  const char *s=drawdo_ui_get_label(v,id);
  DrawdoUiSelectableText t={.bounds=r};
  if (s && *s && drawdo_ui_text(&t.label,s,font,scale,r.w,r.h)) {
    t.layout=(DrawdoUiTextLayout){s,strlen(s),font,scale,r.w,r.h};
    t.origin.x=drawdo_ui_pixel_align(r.x+fmaxf(0,r.w-t.label.content_width)*.5f,scale);
    t.origin.y=drawdo_ui_pixel_align(r.y+(r.h-t.label.h)*.5f,scale);
  }
  return t;
}
static inline void drawdo_ui_draw_selectable_text(DrawdoUiCanvas c, DrawdoUiSelectableText t, DrawdoUiTextRange range,
                                             unsigned ink, unsigned highlight) {
  if (!t.layout.length) return;
  c=drawdo_ui_clip(c,t.bounds);
  if (range.end>range.start) {
    DrawdoUiTextHighlight h;
    drawdo_ui_get_text_highlight(&h,&t.layout,range.start,range.end);
    drawdo_ui_draw_text_highlight(c,&h,t.origin.x,t.origin.y,highlight);
    drawdo_ui_free_text_highlight(&h);
  }
  drawdo_ui_draw_label(c,t.label,t.origin.x,t.origin.y,ink);
}
#endif
