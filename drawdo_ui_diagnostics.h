// Drawdo callback activity.
// Reserve up to 1000 transient rows per namespace. Override the base before including
// this file if the workspace already uses this range for diagnostics.
#ifndef DRAWDO_UI_DIAGNOSTICS_H
#define DRAWDO_UI_DIAGNOSTICS_H
#include "drawdo_ui_ids.h"
#include "datafriend_subscriptions_report.h"
#ifndef UI_TRACE_FIRST
#define UI_TRACE_FIRST DRAWDO_TRACE_FIRST
#endif
#define UI_TRACE_CAPACITY 64u /* default retention */
#define UI_TRACE_MAX 1000u
#define UI_TRACE_ENABLED (DF_TRANSIENT | 2900u)
#define UI_TRACE_SEQUENCE (DF_TRANSIENT | 2901u)
#define UI_TRACE_BINDING (DF_TRANSIENT | 2902u)
#define UI_TRACE_QUERY (DF_TRANSIENT | 2903u)
#define UI_TRACE_FN (DF_TRANSIENT | 2904u)
#define UI_TRACE_ROUND (DF_TRANSIENT | 2905u)
#define UI_TRACE_MODE (DF_TRANSIENT | 2906u)
#define UI_TRACE_INPUTS (DF_TRANSIENT | 2907u)
#define UI_TRACE_EDITS (DF_TRANSIENT | 2908u)
#define UI_TRACE_ARGS (DF_TRANSIENT | 2909u)
#define UI_TRACE_RESULT (DF_TRANSIENT | 2910u)

#define UI_TRACE_WRITTEN (DF_TRANSIENT | 2911u)
#define UI_TRACE_CAUSES (DF_TRANSIENT | 2912u)
#define UI_TRACE_DELTA (DF_TRANSIENT | 2913u)
#define UI_TRACE_PARTIAL (DF_TRANSIENT | 2914u)
#define UI_TRACE_LIMIT (DF_TRANSIENT | 2915u)
#define UI_TRACE_COUNT (DF_TRANSIENT | 2916u)
typedef struct { uint32_t entity,attribute,removed; } DrawdoUiTraceWrite;
typedef struct { int64_t call; uint64_t key; } DrawdoUiTraceCause;

static inline unsigned drawdo_ui_trace_row(int64_t sequence) {
  // A resize never remaps a call. Keep the first 63 calls at their old IDs.
  return UI_TRACE_FIRST+(unsigned)(((uint64_t)sequence+UI_TRACE_MAX-64u)%UI_TRACE_MAX);
}
static inline int64_t drawdo_ui_trace_number(DatafriendDatabase *s,unsigned a,int64_t fallback) {
  DatafriendValue b;
  int64_t n;
  return datafriend_get(s,0,a,&b)==DF_OK && datafriend_value_int(b,&n)==DF_OK?n:fallback;
}
static inline unsigned drawdo_ui_trace_bound(int64_t n) {
  return n<1?1:n>UI_TRACE_MAX?UI_TRACE_MAX:(unsigned)n;
}
static inline unsigned drawdo_ui_trace_limit(DatafriendDatabase *s) {
  return drawdo_ui_trace_bound(drawdo_ui_trace_number(s,UI_TRACE_LIMIT,UI_TRACE_CAPACITY));
}
static inline unsigned drawdo_ui_trace_count(int64_t head,int64_t stored,unsigned limit) {
  if (head<=0 || stored<=0) return 0;
  if (stored>head) stored=head;
  return stored>limit?limit:(unsigned)stored;
}
static inline void drawdo_ui_trace_drop(DatafriendEdit *e,int64_t seq) {
  unsigned row=drawdo_ui_trace_row(seq);
  // Other attributes on this entity belong to the workspace.
  for (unsigned a=UI_TRACE_SEQUENCE;a<=UI_TRACE_PARTIAL;a++) datafriend_unset(e,row,a);
}
static inline unsigned drawdo_ui_trace_trim(DatafriendDatabase *s,DatafriendEdit *e,int64_t head,unsigned limit) {
  unsigned count=drawdo_ui_trace_count(head,drawdo_ui_trace_number(s,UI_TRACE_COUNT,UI_TRACE_CAPACITY),UI_TRACE_MAX);
  while (count>limit) {
    count--;
    drawdo_ui_trace_drop(e,head-count);
  }
  return count;
}
// Use this for immediate eviction even when paused. Direct fact writes
// take effect in the reader immediately and trim on the next recording.
static inline void drawdo_ui_trace_set_limit(DatafriendDatabase *s,DatafriendEdit *e,int64_t n) {
  unsigned limit=drawdo_ui_trace_bound(n);
  int64_t head=drawdo_ui_trace_number(s,UI_TRACE_SEQUENCE,0);
  unsigned count=drawdo_ui_trace_trim(s,e,head,limit);
  datafriend_set(e,0,UI_TRACE_LIMIT,datafriend_int(limit));
  if (head>0) datafriend_set(e,0,UI_TRACE_COUNT,datafriend_int(count));
}
static inline bool drawdo_ui_trace_enabled(DatafriendDatabase *s) {
  DatafriendValue b;
  bool on=false;
  return datafriend_get(s,0,UI_TRACE_ENABLED,&b)==DF_OK &&
         datafriend_value_bool(b,&on)==DF_OK && on;
}
#ifdef DF_TRACE_WRITES
// The next round carries the previous commit's keys. The last round only
// flushes diagnostics. No values, view addresses or raw edits are published.
static inline void drawdo_ui_trace_finish(DatafriendEdit *e,const DatafriendSubscriptionsTrace *t) {
  DrawdoUiTraceWrite keys[DF_TRACE_WRITES];
  for (unsigned i=0;i<t->batch.count;i++) {
    const DatafriendSubscriptionsSpan *span=t->batch.calls+i;
    unsigned row=drawdo_ui_trace_row(span->sequence),n=0;
    for (unsigned j=0;j<t->edit.count;j++) {
      const DatafriendTraceWrite *w=t->edit.writes+j;
      if (w->item>=span->begin && w->item<span->end)
        keys[n++]=(DrawdoUiTraceWrite){w->key>>32,(uint32_t)w->key,w->removed};
    }
    if (!t->edit.unavailable)
      datafriend_set(e,row,UI_TRACE_WRITTEN,datafriend_bytes_value(keys,n*sizeof(*keys)));
    if (t->edit.unavailable || t->edit.truncated || t->overflow)
      datafriend_set(e,row,UI_TRACE_PARTIAL,datafriend_bool(true));
  }
}
static inline void drawdo_ui_trace_causes(DatafriendEdit *e,unsigned row,DatafriendSubscriptionsReport *r) {
  const DatafriendSubscriptionsTrace *t=r->previous;
  if (!t || r->initial || r->event) return;
  if (t->edit.unavailable || t->edit.truncated || t->overflow)
    datafriend_set(e,row,UI_TRACE_PARTIAL,datafriend_bool(true));
  for (unsigned i=0;i<t->edit.view_count;i++) {
    const DatafriendTraceView *v=t->edit.views+i;
    if (t->query[i]!=r->query || v->view!=r->view || !v->count) continue;
    if (v->truncated) datafriend_set(e,row,UI_TRACE_PARTIAL,datafriend_bool(true));
    datafriend_set(e,row,UI_TRACE_DELTA,datafriend_bytes_value(v->results,v->count*sizeof(uint64_t)));
    DrawdoUiTraceCause causes[DF_TRACE_WRITES];
    unsigned n=0;
    for (unsigned j=0;j<t->edit.count;j++) {
      if (!(v->routed[j/64]&((uint64_t)1<<(j%64)))) continue;
      const DatafriendTraceWrite *w=t->edit.writes+j;
      // Single-entity queries evaluate independently for each affected
      // subject. A different subject's change cannot explain this delta.
      if (v->local) {
        unsigned k=0;
        while (k<v->count && (v->results[k]>>32)!=(w->key>>32)) k++;
        if (k==v->count) continue;
      }
      for (unsigned k=0;k<t->batch.count;k++) {
        const DatafriendSubscriptionsSpan *span=t->batch.calls+k;
        if (w->item>=span->begin && w->item<span->end) {
          causes[n++]=(DrawdoUiTraceCause){span->sequence,w->key};
          break;
        }
      }
    }
    if (n) datafriend_set(e,row,UI_TRACE_CAUSES,datafriend_bytes_value(causes,n*sizeof(*causes)));
    break;
  }
}
#endif
// Pass to studio_sub_open or call once per report from an existing recorder.
// Only explicit callback summaries are copied. Never serialize the view.
static inline void drawdo_ui_trace_record(DatafriendEdit *e,unsigned id,const char *fn,DatafriendSubscriptionsReport *r) {
  if (!drawdo_ui_trace_enabled(r->ns)) return;
  int64_t head=drawdo_ui_trace_number(r->ns,UI_TRACE_SEQUENCE,0);
  unsigned limit=drawdo_ui_trace_limit(r->ns);
  // All callbacks in this round still see the same committed head.
  if (head<0 || head>INT64_MAX-UINT32_MAX) head=0;
  int64_t seq=head+r->ordinal;
  unsigned kept=r->ordinal==1?drawdo_ui_trace_trim(r->ns,e,head,limit):
    drawdo_ui_trace_count(head,drawdo_ui_trace_number(r->ns,UI_TRACE_COUNT,UI_TRACE_CAPACITY),limit);
  uint64_t total=(uint64_t)kept+r->ordinal;
  // Expire one additional row per delivery, including deliveries sharing
  // the same uncommitted edit. At maximum capacity the slot is reused.
  if (total>limit && limit<UI_TRACE_MAX) drawdo_ui_trace_drop(e,seq-limit);
  datafriend_set(e,0,UI_TRACE_COUNT,datafriend_int(total>limit?limit:total));
  unsigned row=drawdo_ui_trace_row(seq);
  for (unsigned a=UI_TRACE_WRITTEN;a<=UI_TRACE_PARTIAL;a++) datafriend_unset(e,row,a);
#ifdef DF_TRACE_WRITES
  if (r->batch) {
    DatafriendSubscriptionsBatch *b=r->batch;
    // The deferred write summary must not resurrect a call that fell
    // out of the history in the same round.
    unsigned spans=limit<SUB_TRACE_CALLS?limit:SUB_TRACE_CALLS;
    if (b->count<spans) b->count++;
    b->calls[(r->ordinal-1)%spans]=(DatafriendSubscriptionsSpan){seq,r->begin,r->begin+r->edits};
    b->finish=drawdo_ui_trace_finish;
    drawdo_ui_trace_causes(e,row,r);
  }
#endif
  datafriend_set(e,0,UI_TRACE_SEQUENCE,datafriend_int(seq));
  datafriend_set(e,row,UI_TRACE_SEQUENCE,datafriend_int(seq));
  datafriend_set(e,row,UI_TRACE_BINDING,datafriend_entity(id));
  datafriend_set(e,row,UI_TRACE_QUERY,datafriend_entity(r->query));
  datafriend_set(e,row,UI_TRACE_FN,datafriend_string_z(fn));
  datafriend_set(e,row,UI_TRACE_ROUND,datafriend_int(r->round));
  datafriend_set(e,row,UI_TRACE_MODE,datafriend_string_z(r->event?"event":r->initial?"initial":"state"));
  datafriend_set(e,row,UI_TRACE_INPUTS,datafriend_int(r->inputs));
  datafriend_set(e,row,UI_TRACE_EDITS,datafriend_int(r->edits));
  if (*r->args) datafriend_set(e,row,UI_TRACE_ARGS,datafriend_string_z(r->args));
  else datafriend_unset(e,row,UI_TRACE_ARGS);
  if (*r->result) datafriend_set(e,row,UI_TRACE_RESULT,datafriend_string_z(r->result));
  else datafriend_unset(e,row,UI_TRACE_RESULT);
}
// Prefer this on a namespace with a known head. Clear only occupied rows.
static inline void drawdo_ui_trace_clear_namespace(DatafriendDatabase *s,DatafriendEdit *e) {
  drawdo_ui_trace_trim(s,e,drawdo_ui_trace_number(s,UI_TRACE_SEQUENCE,0),0);
  datafriend_unset(e,0,UI_TRACE_SEQUENCE);
  datafriend_unset(e,0,UI_TRACE_COUNT);
}
// Original edit-only API for callers without a namespace handle.
static inline void drawdo_ui_trace_clear(DatafriendEdit *e) {
  datafriend_unset(e,0,UI_TRACE_SEQUENCE);
  datafriend_unset(e,0,UI_TRACE_COUNT);
  for (unsigned i=0;i<UI_TRACE_MAX;i++) drawdo_ui_trace_drop(e,i);
}
#endif
