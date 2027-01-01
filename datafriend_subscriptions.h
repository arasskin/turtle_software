// Saved queries settle in rounds. Keep ordered input separate from state.
#ifndef DATAFRIEND_SUBSCRIPTIONS_H
#define DATAFRIEND_SUBSCRIPTIONS_H
#include "datafriend_subscriptions_bindings.h"
#include "datafriend_queries.h"
extern int strcmp(const char *,const char *);
#define BOUND_QUERY (DF_TRANSIENT | 1317u)
#define BOUND_FN (DF_TRANSIENT | 1318u)
#include "datafriend_subscriptions_report.h"
typedef struct { const char *name; DatafriendSubscriptionsReaction run; } DatafriendSubscriptionsHandler;
// Keep all view reads ahead of a single commit per round. A successful
// callback may stage edits. On failure it must leave the edit unchanged.
typedef DatafriendSubscriptionsReaction (*DatafriendSubscriptionsResolve)(unsigned,const char *);
typedef struct {
  DatafriendDatabase *ns;
  DatafriendQueries *queries;
  DatafriendWatch *definitions;
  DatafriendEntities ids;
  DatafriendSubscriptionsResolve resolve;
  DatafriendSubscriptionsReportFn record;
  // Optional, read-only. Check mode on every binding, shape on initial/dirty
  // results (including repairs). An issue prevents dispatch and disarms events.
  const char *(*validate)(unsigned,DatafriendSubscriptionsBinding,DatafriendQueries *,bool changed);
  const char *(*source)(unsigned,const char *);
  bool cold,stopped,overflow,reporting;
  unsigned dirty[128],count;
#ifdef DF_TRACE_WRITES
  DatafriendSubscriptionsTrace trace;
#endif
} DatafriendSubscriptionsSaved;
static inline DatafriendSubscriptionsReaction datafriend_subscriptions_resolve_handler(const DatafriendSubscriptionsHandler *table,unsigned count,const char *name) {
  for (unsigned i=0;i<count;i++) if (!strcmp(name,table[i].name)) return table[i].run;
  return NULL;
}
static bool datafriend_subscriptions_pending(DatafriendSubscriptionsSaved *r,unsigned q) {
  for (unsigned i=0;i<r->count;i++) if (r->dirty[i]==q) return true;
  return false;
}
// The interpreter can call this during registration, replacement and teardown.
static void datafriend_subscriptions_notice(void *context,unsigned q) {
  DatafriendSubscriptionsSaved *r=context;
  if (datafriend_subscriptions_pending(r,q)) return;
  if (r->count<128) r->dirty[r->count++]=q;
  else r->overflow=true;
}
static void datafriend_subscriptions_saved_close(DatafriendSubscriptionsSaved *r) {
  if (r->definitions) datafriend_watch_remove(r->ns,&r->definitions);
  datafriend_entities_free(&r->ids);
  if (r->queries) datafriend_queries_close(&r->queries);
  *r=(DatafriendSubscriptionsSaved){0};
}
static bool datafriend_subscriptions_saved_open(DatafriendSubscriptionsSaved *r,DatafriendDatabase *s,unsigned kindField,int kind,DatafriendSubscriptionsResolve resolve,DatafriendSubscriptionsReportFn record) {
  r->ns=s;
  r->resolve=resolve;
  r->record=record;
  r->cold=true;
  r->queries=datafriend_queries_open(s,datafriend_subscriptions_notice,r);
  r->definitions=datafriend_subscriptions_saved_watch(s,kindField,kind,(DatafriendClosure){0});
  return r->queries && r->definitions;
}
static DatafriendValue datafriend_subscriptions_saved_get(DatafriendSubscriptionsSaved *r,unsigned id,unsigned field) {
  DatafriendValue b={0};
  datafriend_get(r->ns,id,field,&b);
  return b;
}
static const char *datafriend_subscriptions_saved_text(DatafriendSubscriptionsSaved *r,unsigned id,unsigned field) {
  const char *s=datafriend_text_z(r->ns,id,field);
  return s?s:"";
}
#ifdef DF_TRACE_WRITES
static bool datafriend_subscriptions_saved_trace_apply(DatafriendSubscriptionsSaved *r,DatafriendEdit *e,const DatafriendSubscriptionsBatch *batch) {
  DatafriendSubscriptionsTrace *t=&r->trace;
  t->batch=*batch;
  t->edit.view_count=0;
  t->overflow=false;
  for (size_t i=0;;i++) {
    unsigned id=datafriend_queries_active_at(r->queries,i);
    if (!id) break;
    DatafriendView *v=datafriend_queries_view(r->queries,id);
    if (!v) continue;
    if (t->edit.view_count==DF_TRACE_VIEWS) { t->overflow=true; break; }
    unsigned j=t->edit.view_count++;
    t->query[j]=id;
    t->edit.views[j].view=v;
  }
  return datafriend_edit_apply_traced(r->ns,e,&t->edit)==DF_OK;
}
#endif
// Event subscriptions are armed on registration, never replayed on boot,
// rebind, repair or re-enable. The adapter supplies one ordered sample per turn.
static bool datafriend_subscriptions_saved_settle(DatafriendSubscriptionsSaved *r,bool event) {
  if (r->reporting) return false;
  if (r->stopped) return true;
  for (unsigned pass=0;pass<16;pass++) {
    // Do not spin if a caller attached an exhausted propagation budget.
    unsigned attempts=0;
    while (datafriend_propagate(r->ns)) if (++attempts==16) {
      // Best effort, including inside a native watch. Keep the last failure
      // across worker reloads. Do not acknowledge or retry the input here.
      r->reporting=true;
      DatafriendEdit failure={0};
      datafriend_set(&failure,0,SUB_STALL,datafriend_string_z(event?
        "Input stalled. Watches still pending after 16 propagation attempts.":
        "State stalled. Watches still pending after 16 propagation attempts."));
      if (!failure.failed) datafriend_edit_apply(r->ns,&failure);
      datafriend_edit_free(&failure);
      r->reporting=false;
      return false;
    }
    if (!datafriend_queries_sync(r->queries) ||
        datafriend_view_entities(r->definitions->result,0,0,&r->ids)!=DF_OK) return false;
    DatafriendEdit e={0};
    unsigned ordinal=0;
    size_t prefix=0;
#ifdef DF_TRACE_WRITES
    DatafriendSubscriptionsBatch batch;
    batch.count=0;
    batch.finish=NULL;
    const DatafriendSubscriptionsTrace *previous=pass && r->trace.batch.finish ? &r->trace : NULL;
    if (previous) {
      previous->batch.finish(&e,previous);
      prefix=e.count;
    }
#endif
    if (r->cold) datafriend_unset(&e,0,SUB_CYCLE);
    for (size_t i=0;i<r->ids.count;i++) {
      unsigned id=r->ids.data[i],last=0;
      DatafriendSubscriptionsBinding b=datafriend_subscriptions_read(r->definitions->result,id);
      datafriend_value_entity(datafriend_subscriptions_saved_get(r,id,BOUND_QUERY),&last);
      const char *fn=b.name;
      unsigned q=datafriend_queries_binding(r->queries,id,SUB_QUERY);
      DatafriendView *view=q?datafriend_queries_view(r->queries,q):NULL;
      DatafriendSubscriptionsReaction action=r->resolve(id,fn);
      const char *err=NULL;
      if (r->cold) datafriend_subscriptions_saved_reset(&e,id);
      bool initial=r->cold || last!=q || strcmp(fn,datafriend_subscriptions_saved_text(r,id,BOUND_FN));
      bool pending=datafriend_subscriptions_pending(r,q);
      bool changed=initial || pending || (r->overflow && !b.event);
      if (!b.enabled) err="Paused";
      else if (!action) err="Unknown callback";
      else if (!view) {
        DatafriendQueryInfo info={0};
        if (q) datafriend_queries_inspect(r->queries,q,&info);
        err=info.error?info.error:"Missing query";
      } else if (r->validate) err=r->validate(id,b,r->queries,changed);
      if (!err && !changed) continue;
      if (!err && (!b.event || (!initial && event && !pass && pending))) {
        DatafriendSubscriptionsReport report={0};
        size_t before=e.count;
        if (r->record) report.inputs=datafriend_view_size(view);
        err=action(&e,id,view,&report);
        if (!err) {
          if (r->record) {
#ifdef DF_TRACE_WRITES
            report.batch=&batch;
            report.begin=before;
            report.previous=previous;
            report.view=view;
#endif
            report.ns=r->ns;
            report.query=q;
            report.round=pass+1;
            report.ordinal=++ordinal;
            report.edits=e.count-before;
            report.initial=initial;
            report.event=b.event;
            r->record(&e,id,fn,&report);
          }
          int64_t n=0;
          if (!r->cold) datafriend_value_int(datafriend_subscriptions_saved_get(r,id,SUB_CALLS),&n);
          datafriend_set(&e,id,SUB_CALLS,datafriend_int(n==INT64_MAX?1:n+1));
        }
      }

      if (err) {
        if (last) datafriend_unset(&e,id,BOUND_QUERY);
        if (*datafriend_subscriptions_saved_text(r,id,BOUND_FN)) datafriend_unset(&e,id,BOUND_FN);
        const char *file=action && r->source?r->source(id,fn):NULL;
        if (r->cold || strcmp(err,datafriend_subscriptions_saved_text(r,id,SUB_ISSUE)) ||
            strcmp(file?file:"",datafriend_subscriptions_saved_text(r,id,SUB_FILE))) {
          datafriend_subscriptions_status(&e,id,file,err);
          int64_t version=0;
          datafriend_value_int(datafriend_subscriptions_saved_get(r,1,SUB_ERRORS),&version);
          datafriend_set(&e,1,SUB_ERRORS,datafriend_int(version==INT64_MAX?1:version+1));
        }
      } else if (initial) {
        datafriend_set(&e,id,BOUND_QUERY,datafriend_entity(q));
        datafriend_set(&e,id,BOUND_FN,datafriend_string_z(fn));
        datafriend_subscriptions_status(&e,id,r->source?r->source(id,fn):NULL,NULL);
      }
    }
    r->cold=r->overflow=false;
    r->count=0;
    bool empty=e.count==prefix;
    bool ok=!e.failed;
#ifdef DF_TRACE_WRITES
    r->trace.batch.finish=NULL;
    if (ok && batch.finish) ok=datafriend_subscriptions_saved_trace_apply(r,&e,&batch);
    else
#endif
    if (ok && e.count) ok=datafriend_edit_apply(r->ns,&e)==DF_OK;
    datafriend_edit_free(&e);
    if (!ok || empty) return ok;
  }
  // Quarantine a non-settling graph instead of spinning the display worker.
  r->stopped=true;
  DatafriendEdit e={0};
#ifdef DF_TRACE_WRITES
  if (r->trace.batch.finish) r->trace.batch.finish(&e,&r->trace);
#endif
  datafriend_set(&e,0,SUB_CYCLE,datafriend_string_z("Subscriptions did not settle. Repair the bindings and reload."));
  bool ok=!e.failed && datafriend_edit_apply(r->ns,&e)==DF_OK;
  datafriend_edit_free(&e);
  return ok;
}
#endif
