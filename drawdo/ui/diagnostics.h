// Drawdo callback activity. Include after Datafriend's subscriptions.h.
// Reserve up to 1000 transient rows per store. Override the base before including
// this file if the workspace already uses this range for diagnostics.
#ifndef DRAWDO_UI_DIAGNOSTICS_H
#define DRAWDO_UI_DIAGNOSTICS_H
#include "ids.h"
#ifndef UI_TRACE_FIRST
#define UI_TRACE_FIRST DRAWDO_VIEW_END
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
typedef struct { uint32_t entity,attribute,removed; } UiTraceWrite;
typedef struct { int64_t call; uint64_t key; } UiTraceCause;

static inline unsigned drawdo_trace_row(int64_t sequence) {
  // A resize never remaps a call. Keep the first 63 calls at their old IDs.
  return UI_TRACE_FIRST+(unsigned)(((uint64_t)sequence+UI_TRACE_MAX-64u)%UI_TRACE_MAX);
}
static inline int64_t drawdo_trace_number(df_store *s,unsigned a,int64_t fallback) {
  df_value b;
  int64_t n;
  return df_store_get(s,0,a,&b)==DF_OK && df_value_int(b,&n)==DF_OK?n:fallback;
}
static inline unsigned drawdo_trace_bound(int64_t n) {
  return n<1?1:n>UI_TRACE_MAX?UI_TRACE_MAX:(unsigned)n;
}
static inline unsigned drawdo_trace_limit(df_store *s) {
  return drawdo_trace_bound(drawdo_trace_number(s,UI_TRACE_LIMIT,UI_TRACE_CAPACITY));
}
static inline unsigned drawdo_trace_count(int64_t head,int64_t stored,unsigned limit) {
  if (head<=0 || stored<=0) return 0;
  if (stored>head) stored=head;
  return stored>limit?limit:(unsigned)stored;
}
static inline void drawdo_trace_drop(df_edit *e,int64_t seq) {
  unsigned row=drawdo_trace_row(seq);
  // Other attributes on this entity belong to the workspace.
  for (unsigned a=UI_TRACE_SEQUENCE;a<=UI_TRACE_PARTIAL;a++) df_unset(e,row,a);
}
static inline unsigned drawdo_trace_trim(df_store *s,df_edit *e,int64_t head,unsigned limit) {
  unsigned count=drawdo_trace_count(head,drawdo_trace_number(s,UI_TRACE_COUNT,UI_TRACE_CAPACITY),UI_TRACE_MAX);
  while (count>limit) {
    count--;
    drawdo_trace_drop(e,head-count);
  }
  return count;
}
// Use this for immediate eviction even when paused. Direct fact writes
// take effect in the reader immediately and trim on the next recording.
static inline void drawdo_trace_set_limit(df_store *s,df_edit *e,int64_t n) {
  unsigned limit=drawdo_trace_bound(n);
  int64_t head=drawdo_trace_number(s,UI_TRACE_SEQUENCE,0);
  unsigned count=drawdo_trace_trim(s,e,head,limit);
  df_set(e,0,UI_TRACE_LIMIT,df_int(limit));
  if (head>0) df_set(e,0,UI_TRACE_COUNT,df_int(count));
}
static inline bool drawdo_trace_enabled(df_store *s) {
  df_value b;
  bool on=false;
  return df_store_get(s,0,UI_TRACE_ENABLED,&b)==DF_OK &&
         df_value_bool(b,&on)==DF_OK && on;
}
#ifdef DF_TRACE_WRITES
// The next round carries the previous commit's keys. The last round only
// flushes diagnostics. No values, view addresses or raw edits are published.
static inline void drawdo_trace_finish(df_edit *e,const SubTrace *t) {
  UiTraceWrite keys[DF_TRACE_WRITES];
  for (unsigned i=0;i<t->batch.count;i++) {
    const SubSpan *span=t->batch.calls+i;
    unsigned row=drawdo_trace_row(span->sequence),n=0;
    for (unsigned j=0;j<t->edit.count;j++) {
      const df_trace_write *w=t->edit.writes+j;
      if (w->item>=span->begin && w->item<span->end)
        keys[n++]=(UiTraceWrite){w->key>>32,(uint32_t)w->key,w->removed};
    }
    if (!t->edit.unavailable)
      df_set(e,row,UI_TRACE_WRITTEN,df_bytes_value(keys,n*sizeof(*keys)));
    if (t->edit.unavailable || t->edit.truncated || t->overflow)
      df_set(e,row,UI_TRACE_PARTIAL,df_bool(true));
  }
}
static inline void drawdo_trace_causes(df_edit *e,unsigned row,Report *r) {
  const SubTrace *t=r->previous;
  if (!t || r->initial || r->event) return;
  if (t->edit.unavailable || t->edit.truncated || t->overflow)
    df_set(e,row,UI_TRACE_PARTIAL,df_bool(true));
  for (unsigned i=0;i<t->edit.view_count;i++) {
    const df_trace_view *v=t->edit.views+i;
    if (t->query[i]!=r->query || v->view!=r->view || !v->count) continue;
    if (v->truncated) df_set(e,row,UI_TRACE_PARTIAL,df_bool(true));
    df_set(e,row,UI_TRACE_DELTA,df_bytes_value(v->results,v->count*sizeof(uint64_t)));
    UiTraceCause causes[DF_TRACE_WRITES];
    unsigned n=0;
    for (unsigned j=0;j<t->edit.count;j++) {
      if (!(v->routed[j/64]&((uint64_t)1<<(j%64)))) continue;
      const df_trace_write *w=t->edit.writes+j;
      // Single-entity queries evaluate independently for each affected
      // subject. A different subject's change cannot explain this delta.
      if (v->local) {
        unsigned k=0;
        while (k<v->count && (v->results[k]>>32)!=(w->key>>32)) k++;
        if (k==v->count) continue;
      }
      for (unsigned k=0;k<t->batch.count;k++) {
        const SubSpan *span=t->batch.calls+k;
        if (w->item>=span->begin && w->item<span->end) {
          causes[n++]=(UiTraceCause){span->sequence,w->key};
          break;
        }
      }
    }
    if (n) df_set(e,row,UI_TRACE_CAUSES,df_bytes_value(causes,n*sizeof(*causes)));
    break;
  }
}
#endif
// Pass to studio_sub_open or call once per report from an existing recorder.
// Only explicit callback summaries are copied. Never serialize the view.
static inline void drawdo_trace_record(df_edit *e,unsigned id,const char *fn,Report *r) {
  if (!drawdo_trace_enabled(r->store)) return;
  int64_t head=drawdo_trace_number(r->store,UI_TRACE_SEQUENCE,0);
  unsigned limit=drawdo_trace_limit(r->store);
  // All callbacks in this round still see the same committed head.
  if (head<0 || head>INT64_MAX-UINT32_MAX) head=0;
  int64_t seq=head+r->ordinal;
  unsigned kept=r->ordinal==1?drawdo_trace_trim(r->store,e,head,limit):
    drawdo_trace_count(head,drawdo_trace_number(r->store,UI_TRACE_COUNT,UI_TRACE_CAPACITY),limit);
  uint64_t total=(uint64_t)kept+r->ordinal;
  // Expire one additional row per delivery, including deliveries sharing
  // the same uncommitted edit. At maximum capacity the slot is reused.
  if (total>limit && limit<UI_TRACE_MAX) drawdo_trace_drop(e,seq-limit);
  df_set(e,0,UI_TRACE_COUNT,df_int(total>limit?limit:total));
  unsigned row=drawdo_trace_row(seq);
  for (unsigned a=UI_TRACE_WRITTEN;a<=UI_TRACE_PARTIAL;a++) df_unset(e,row,a);
#ifdef DF_TRACE_WRITES
  if (r->batch) {
    SubBatch *b=r->batch;
    // The deferred write summary must not resurrect a call that fell
    // out of the history in the same round.
    unsigned spans=limit<SUB_TRACE_CALLS?limit:SUB_TRACE_CALLS;
    if (b->count<spans) b->count++;
    b->calls[(r->ordinal-1)%spans]=(SubSpan){seq,r->begin,r->begin+r->edits};
    b->finish=drawdo_trace_finish;
    drawdo_trace_causes(e,row,r);
  }
#endif
  df_set(e,0,UI_TRACE_SEQUENCE,df_int(seq));
  df_set(e,row,UI_TRACE_SEQUENCE,df_int(seq));
  df_set(e,row,UI_TRACE_BINDING,df_entity(id));
  df_set(e,row,UI_TRACE_QUERY,df_entity(r->query));
  df_set(e,row,UI_TRACE_FN,df_string_z(fn));
  df_set(e,row,UI_TRACE_ROUND,df_int(r->round));
  df_set(e,row,UI_TRACE_MODE,df_string_z(r->event?"event":r->initial?"initial":"state"));
  df_set(e,row,UI_TRACE_INPUTS,df_int(r->inputs));
  df_set(e,row,UI_TRACE_EDITS,df_int(r->edits));
  if (*r->args) df_set(e,row,UI_TRACE_ARGS,df_string_z(r->args));
  else df_unset(e,row,UI_TRACE_ARGS);
  if (*r->result) df_set(e,row,UI_TRACE_RESULT,df_string_z(r->result));
  else df_unset(e,row,UI_TRACE_RESULT);
}
// Prefer this on a store with a known head. Clear only occupied rows.
static inline void drawdo_trace_clear_store(df_store *s,df_edit *e) {
  drawdo_trace_trim(s,e,drawdo_trace_number(s,UI_TRACE_SEQUENCE,0),0);
  df_unset(e,0,UI_TRACE_SEQUENCE);
  df_unset(e,0,UI_TRACE_COUNT);
}
// Original edit-only API for callers without a store handle.
static inline void drawdo_trace_clear(df_edit *e) {
  df_unset(e,0,UI_TRACE_SEQUENCE);
  df_unset(e,0,UI_TRACE_COUNT);
  for (unsigned i=0;i<UI_TRACE_MAX;i++) drawdo_trace_drop(e,i);
}
#endif
