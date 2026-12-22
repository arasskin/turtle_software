// Saved queries settle in rounds. Keep ordered input separate from state.
#ifndef DF_SAVED_SUBSCRIPTIONS_H
#define DF_SAVED_SUBSCRIPTIONS_H
#include "bindings.h"
#include "datafriend/queries.h"
extern int strcmp(const char *,const char *);
#define BOUND_QUERY (DF_TRANSIENT | 1317u)
#define BOUND_FN (DF_TRANSIENT | 1318u)
#define SUB_ERRORS (DF_TRANSIENT | 1329u)
#define SUB_CYCLE (DF_TRANSIENT | 1328u)
#define SUB_STALL (DF_TRANSIENT | 1330u)
#ifdef DF_TRACE_WRITES
// An optional recorder associates ranges of the supplied edit with calls.
// Keep the evidence for exactly one delivery round. Never infer an edge
// from the order of callbacks or a previous input sample.
#define SUB_TRACE_CALLS 64
typedef struct SubTrace SubTrace;
typedef struct { int64_t sequence; size_t begin,end; } SubSpan;
typedef struct {
  SubSpan calls[SUB_TRACE_CALLS];
  unsigned count;
  void (*finish)(df_edit *,const SubTrace *);
} SubBatch;
struct SubTrace {
  SubBatch batch;
  df_edit_trace edit;
  unsigned query[DF_TRACE_VIEWS];
  bool overflow;
};
#endif
typedef struct {
#ifdef DF_TRACE_WRITES
  SubBatch *batch;
  const SubTrace *previous;
  size_t begin;
  df_view *view;
#endif
  char args[120],result[48];
  // Delivery metadata for the optional recorder. Ordinal and round start at 1.
  df_store *store;
  unsigned query,round,ordinal;
  size_t inputs,edits;
  bool initial,event;
} Report;
typedef const char *(*Reaction)(df_edit *,unsigned,df_view *,Report *);
typedef struct { const char *name; Reaction run; } Handler;
// Keep all view reads ahead of a single commit per round. A successful
// callback may stage edits. On failure it must leave the edit unchanged.
typedef Reaction (*SubResolve)(unsigned,const char *);
typedef void (*SubReport)(df_edit *,unsigned,const char *,Report *);
typedef struct {
  df_store *store;
  df_queries *queries;
  df_watch *definitions;
  df_entities ids;
  SubResolve resolve;
  SubReport record;
  // Optional, read-only. Check mode on every binding, shape on initial/dirty
  // results (including repairs). An issue prevents dispatch and disarms events.
  const char *(*validate)(unsigned,Subscription,df_queries *,bool changed);
  const char *(*source)(unsigned,const char *);
  bool cold,stopped,overflow,reporting;
  unsigned dirty[128],count;
#ifdef DF_TRACE_WRITES
  SubTrace trace;
#endif
} Subscriptions;
static inline Reaction resolveHandler(const Handler *table,unsigned count,const char *name) {
  for (unsigned i=0;i<count;i++) if (!strcmp(name,table[i].name)) return table[i].run;
  return NULL;
}
static bool subPending(Subscriptions *r,unsigned q) {
  for (unsigned i=0;i<r->count;i++) if (r->dirty[i]==q) return true;
  return false;
}
// The interpreter can call this during registration, replacement and teardown.
static void subNotice(void *context,unsigned q) {
  Subscriptions *r=context;
  if (subPending(r,q)) return;
  if (r->count<128) r->dirty[r->count++]=q;
  else r->overflow=true;
}
static void subClose(Subscriptions *r) {
  if (r->definitions) df_watch_remove(r->store,&r->definitions);
  df_entities_free(&r->ids);
  if (r->queries) df_queries_close(&r->queries);
  *r=(Subscriptions){0};
}
static bool subOpen(Subscriptions *r,df_store *s,unsigned kindField,int kind,SubResolve resolve,SubReport record) {
  r->store=s;
  r->resolve=resolve;
  r->record=record;
  r->cold=true;
  r->queries=df_queries_open(s,subNotice,r);
  r->definitions=subWatch(s,kindField,kind,(df_closure){0});
  return r->queries && r->definitions;
}
static df_slice subGet(Subscriptions *r,unsigned id,unsigned field) {
  df_slice b={0};
  df_store_get(r->store,id,field,&b);
  return b;
}
static const char *subText(Subscriptions *r,unsigned id,unsigned field) {
  const char *s=df_store_text_z(r->store,id,field);
  return s?s:"";
}
#ifdef DF_TRACE_WRITES
static bool subTraceApply(Subscriptions *r,df_edit *e,const SubBatch *batch) {
  SubTrace *t=&r->trace;
  t->batch=*batch;
  t->edit.view_count=0;
  t->overflow=false;
  for (size_t i=0;;i++) {
    unsigned id=df_queries_active_at(r->queries,i);
    if (!id) break;
    df_view *v=df_queries_view(r->queries,id);
    if (!v) continue;
    if (t->edit.view_count==DF_TRACE_VIEWS) { t->overflow=true; break; }
    unsigned j=t->edit.view_count++;
    t->query[j]=id;
    t->edit.views[j].view=v;
  }
  return df_edit_apply_traced(r->store,e,&t->edit)==DF_OK;
}
#endif
// Event subscriptions are armed on registration, never replayed on boot,
// rebind, repair or re-enable. The adapter supplies one ordered sample per turn.
static bool subSettle(Subscriptions *r,bool event) {
  if (r->reporting) return false;
  if (r->stopped) return true;
  for (unsigned pass=0;pass<16;pass++) {
    // Do not spin if a caller attached an exhausted propagation budget.
    unsigned attempts=0;
    while (df_propagate(r->store)) if (++attempts==16) {
      // Best effort, including inside a native watch. Keep the last failure
      // across worker reloads. Do not acknowledge or retry the input here.
      r->reporting=true;
      df_edit failure={0};
      df_edit_set(&failure,0,SUB_STALL,df_string_z(event?
        "Input stalled. Watches still pending after 16 propagation attempts.":
        "State stalled. Watches still pending after 16 propagation attempts."));
      if (!failure.failed) df_edit_apply(r->store,&failure);
      df_edit_free(&failure);
      r->reporting=false;
      return false;
    }
    if (!df_queries_sync(r->queries) ||
        df_view_entities(r->definitions->result,0,0,&r->ids)!=DF_OK) return false;
    df_edit e={0};
    unsigned ordinal=0;
    size_t prefix=0;
#ifdef DF_TRACE_WRITES
    SubBatch batch;
    batch.count=0;
    batch.finish=NULL;
    const SubTrace *previous=pass && r->trace.batch.finish ? &r->trace : NULL;
    if (previous) {
      previous->batch.finish(&e,previous);
      prefix=e.count;
    }
#endif
    if (r->cold) df_edit_unset(&e,0,SUB_CYCLE);
    for (size_t i=0;i<r->ids.count;i++) {
      unsigned id=r->ids.data[i],last=0;
      Subscription b=subRead(r->definitions->result,id);
      df_value_entity(subGet(r,id,BOUND_QUERY),&last);
      const char *fn=b.name;
      unsigned q=df_queries_binding(r->queries,id,SUB_QUERY);
      df_view *view=q?df_queries_view(r->queries,q):NULL;
      Reaction action=r->resolve(id,fn);
      const char *err=NULL;
      if (r->cold) subReset(&e,id);
      bool initial=r->cold || last!=q || strcmp(fn,subText(r,id,BOUND_FN));
      bool pending=subPending(r,q);
      bool changed=initial || pending || (r->overflow && !b.event);
      if (!b.enabled) err="Paused";
      else if (!action) err="Unknown callback";
      else if (!view) {
        df_query_info info={0};
        if (q) df_queries_inspect(r->queries,q,&info);
        err=info.error?info.error:"Missing query";
      } else if (r->validate) err=r->validate(id,b,r->queries,changed);
      if (!err && !changed) continue;
      if (!err && (!b.event || (!initial && event && !pass && pending))) {
        Report report={0};
        size_t before=e.count;
        if (r->record) report.inputs=df_view_size(view);
        err=action(&e,id,view,&report);
        if (!err) {
          if (r->record) {
#ifdef DF_TRACE_WRITES
            report.batch=&batch;
            report.begin=before;
            report.previous=previous;
            report.view=view;
#endif
            report.store=r->store;
            report.query=q;
            report.round=pass+1;
            report.ordinal=++ordinal;
            report.edits=e.count-before;
            report.initial=initial;
            report.event=b.event;
            r->record(&e,id,fn,&report);
          }
          int64_t n=0;
          if (!r->cold) df_value_int(subGet(r,id,SUB_CALLS),&n);
          df_edit_set(&e,id,SUB_CALLS,df_int(n==INT64_MAX?1:n+1));
        }
      }

      if (err) {
        if (last) df_edit_unset(&e,id,BOUND_QUERY);
        if (*subText(r,id,BOUND_FN)) df_edit_unset(&e,id,BOUND_FN);
        const char *file=action && r->source?r->source(id,fn):NULL;
        if (r->cold || strcmp(err,subText(r,id,SUB_ISSUE)) ||
            strcmp(file?file:"",subText(r,id,SUB_FILE))) {
          subStatus(&e,id,file,err);
          int64_t version=0;
          df_value_int(subGet(r,1,SUB_ERRORS),&version);
          df_edit_set(&e,1,SUB_ERRORS,df_int(version==INT64_MAX?1:version+1));
        }
      } else if (initial) {
        df_edit_set(&e,id,BOUND_QUERY,df_entity(q));
        df_edit_set(&e,id,BOUND_FN,df_string_z(fn));
        subStatus(&e,id,r->source?r->source(id,fn):NULL,NULL);
      }
    }
    r->cold=r->overflow=false;
    r->count=0;
    bool empty=e.count==prefix;
    bool ok=!e.failed;
#ifdef DF_TRACE_WRITES
    r->trace.batch.finish=NULL;
    if (ok && batch.finish) ok=subTraceApply(r,&e,&batch);
    else
#endif
    if (ok && e.count) ok=df_edit_apply(r->store,&e)==DF_OK;
    df_edit_free(&e);
    if (!ok || empty) return ok;
  }
  // Quarantine a non-settling graph instead of spinning the display worker.
  r->stopped=true;
  df_edit e={0};
#ifdef DF_TRACE_WRITES
  if (r->trace.batch.finish) r->trace.batch.finish(&e,&r->trace);
#endif
  df_edit_set(&e,0,SUB_CYCLE,df_string_z("Subscriptions did not settle. Repair the bindings and reload."));
  bool ok=!e.failed && df_edit_apply(r->store,&e)==DF_OK;
  df_edit_free(&e);
  return ok;
}
#endif
