// Typed query reactions. A watch only marks a delivery pending. Each round
// runs a stable snapshot of the subscribers, then commits one shared edit.
#ifndef DATAFRIEND_REACTIONS_H
#define DATAFRIEND_REACTIONS_H
#include "typed.h"
#include "report.h"
#include "status.h"
#include <string.h>
#include <math.h>

typedef struct {
  const Callback *callback;
  Reaction action;
  const char *fn,*file;
  bool event;
  unsigned button;
} Route;
typedef struct {
  df_view *view; // Borrowed from the direct watch while registered.
  bool pending,initial;
  unsigned queryID;
  const void *binding; // Optional host-defined source instead of a query.
  df_watch *watch;
  df_store *store;
  const Callback *callback;
} Delivery;
typedef struct DfSubscriptions DfSubscriptions;
// An optional host can record a binding and supply a handle, source
// location and query ID. Set external only when it also delivers the view.
typedef struct {
  bool (*attach)(df_store *,const Query *,Reaction,const void *,df_closure,SubscriptionInfo *,bool *external);
  void (*detach)(unsigned);
  bool (*poll)(DfSubscriptions *,unsigned,unsigned *,unsigned *);
} DfSubscriptionHooks;
struct DfSubscriptions {
  df_store *store;
  const Route *routes;
  SubReport record;
  unsigned count,nextHandle;
  Delivery deliveries[DF_SUBSCRIPTION_LIMIT];
  bool cold,stopped,reporting;
  df_edit *round;
  uint64_t pollEpoch;
  unsigned order[DF_SUBSCRIPTION_LIMIT],used;
  DfSubscriptionHooks hooks;
  Callback callbacks[DF_SUBSCRIPTION_LIMIT];
  Route registered[DF_SUBSCRIPTION_LIMIT];
#ifdef DF_TRACE_WRITES
  SubTrace trace;
#endif
};
static void df_sub_deliver(void *ctx,df_view *view) {
  Delivery *d=ctx;
  d->view=view;
  d->pending=true;
}
// Schedule another read of the current view. Repeated requests coalesce.
// Only state reactions can run without a new event or host message.
static inline bool df_reschedule_in(DfSubscriptions *r,unsigned id) {
  for (unsigned i=0;i<r->count;i++) {
    const Route *route=&r->routes[i];
    if (!route->callback || route->callback->id!=id) continue;
    if (route->event || r->deliveries[i].binding) return false;
    r->deliveries[i].pending=true;
    return true;
  }
  return false;
}
static void df_sub_notify(void *ctx,df_view *view) {
  Delivery *d=ctx;
  if (d->callback->run) d->callback->run(d->store,view);
  else df_sub_deliver(d,view);
}
static bool df_sub_watch(DfSubscriptions *r,unsigned i,const Callback *cb,df_store *source) {
  Delivery *d=&r->deliveries[i];
  d->store=source;
  d->callback=cb;
  const Query *q=d->callback->query;
  df_match terms[32];
  unsigned n=0;
  if (!q || df_typed_query_error(q)) return false;
  for (;n<32 && df_query_field_at(q,n);n++) {
    Term t=df_query_term_at(q,n);
    if (t.field->store) return false;
    terms[n]=(df_match){t.subject,df_attribute_key(t.field),t.value,t.projection};
  }
  d->watch=df_watch_query(source,(df_query_spec){terms,n,false},(df_closure){df_sub_notify,d});
  return d->watch!=NULL;
}

static inline void df_sub_detach(DfSubscriptions *r,unsigned i) {
  Delivery *d=&r->deliveries[i];
  if (d->watch) df_watch_remove(d->store,&d->watch);
  if (r->hooks.detach) r->hooks.detach(r->callbacks[i].id);
  r->callbacks[i]=(Callback){0};
  *d=(Delivery){0};
  r->registered[i]=(Route){0};
}
static inline void df_subscriptions_close(DfSubscriptions *r) {
  for (unsigned i=0;i<r->count;i++)
    if (r->routes[i].callback) df_sub_detach(r,i);
  *r=(DfSubscriptions){.nextHandle=r->nextHandle};
}

// Initialize a zeroed runtime at a stable address. The caller owns the
// store, queries and callbacks until removal or close.
static inline bool df_subscriptions_open(DfSubscriptions *r,df_store *s,SubReport record) {
  if (!s || r->store) return false;
  r->store=s;
  if (!r->nextHandle) r->nextHandle=0x3ffe0000u;
  r->routes=r->registered;
  r->record=record;
  r->cold=true;
  return true;
}

// Slots are stable because watches keep pointers to them. Registration order
// and handles are independent of slots, including during a running callback.
static inline unsigned df_sub_bind(DfSubscriptions *r,df_store *source,const Query *query,
                                   Reaction action,bool event,const void *binding) {
  if (!r->store || r->routes!=r->registered || r->used>=DF_SUBSCRIPTION_LIMIT ||
      (!query && !binding) || !action) return 0;
  unsigned i=0;
  while (i<r->count && r->registered[i].callback) i++;
  Delivery *d=&r->deliveries[i];
  SubscriptionInfo info={0};
  bool external=false;
  if (r->hooks.attach) {
    df_closure notify={df_sub_deliver,d};
    if (!r->hooks.attach(source,query,action,binding,notify,&info,&external)) {
      *d=(Delivery){0};
      return 0;
    }
  } else {
    if (r->nextHandle>=0xff000000u) return 0;
    info=(SubscriptionInfo){r->nextHandle++,query && query->id ? query->id : 0,"native",""};
    if (!info.query) info.query=info.id;
    for (unsigned j=0;j<r->count;j++)
      if (r->registered[j].callback && r->callbacks[j].query==query &&
          r->deliveries[j].binding==binding)
        info.query=r->deliveries[j].queryID;
  }
  r->callbacks[i]=(Callback){info.id,query,NULL};
  d->binding=binding;
  if (!external && !binding && !df_sub_watch(r,i,&r->callbacks[i],source?source:r->store)) {
    df_sub_detach(r,i);
    return 0;
  }
  d->queryID=info.query;
  d->initial=true;
  r->registered[i]=(Route){&r->callbacks[i],action,info.name,info.file,event,0};
  r->order[r->used++]=i;
  if (i==r->count) r->count++;
  return info.id;
}

static inline unsigned df_subscribe_in(DfSubscriptions *r,df_store *source,const Query *q,Reaction fn) {
  return df_sub_bind(r,source,q,fn,false,NULL);
}
static inline bool df_unsubscribe_in(DfSubscriptions *r,unsigned id) {
  if (!id || r->routes!=r->registered) return false;
  for (unsigned j=0;j<r->used;j++) {
    unsigned i=r->order[j];
    if (r->callbacks[i].id!=id) continue;
    df_sub_detach(r,i);
    r->used--;
    for (;j<r->used;j++) r->order[j]=r->order[j+1];
    while (r->count && !r->registered[r->count-1].callback) r->count--;
    df_edit local={0};
    df_edit *e=r->round ? r->round : &local;
    df_sub_status(e,id,NULL,NULL);
    df_sub_reset(e,id);
    if (r->round) return !e->failed;
    bool ok=!local.failed && df_edit_apply(r->store,&local)==DF_OK;
    df_edit_free(&local);
    return ok;
  }
  return false;
}
// A typed declaration checks the plan at registration. Data may still be
// edited independently, so validate projected scalar values on delivery.
static const char *df_sub_validate(const Query *q,df_view *view) {
  if (!view) return "Missing query watch";
  if (!df_view_size(view)) return NULL;
  for (unsigned i=0;i<32;i++) {
    const Attribute *field=df_query_field_at(q,i);
    if (!field) break;
    unsigned entity=q->entity;
    if (!q->fields[0]) {
      Term t=df_query_term_at(q,i);
      if (df_var_index(t.subject)!=-1 || t.projection!=1) continue;
      if (df_value_entity(t.subject,&entity)!=DF_OK) return "Invalid subject";
    }
    df_value raw;
    double n;
    if (df_view_get_checked(view,entity,field,&raw)!=DF_OK ||
        (field->type==df_number && (df_value_real(raw,&n)!=DF_OK || !isfinite(n))))
      return "Invalid scalar value for declared query";
  }
  return NULL;
}
static df_value df_sub_get(DfSubscriptions *r,unsigned id,unsigned field) {
  df_value b={0};
  df_store_get(r->store,id,field,&b);
  return b;
}
static const char *df_sub_text(DfSubscriptions *r,unsigned id,unsigned field) {
  const char *s=df_store_text_z(r->store,id,field);
  return s?s:"";
}
#ifdef DF_TRACE_WRITES
static bool df_sub_trace_apply(DfSubscriptions *r,df_edit *e,const SubBatch *batch) {
  SubTrace *t=&r->trace;
  t->batch=*batch;
  t->edit.view_count=0;
  t->overflow=false;
  for (unsigned i=0;i<r->count;i++) {
    unsigned id=r->deliveries[i].queryID;
    df_view *v=r->deliveries[i].view;
    if (!v) continue;
    if (t->edit.view_count==DF_TRACE_VIEWS) { t->overflow=true; break; }
    unsigned j=t->edit.view_count++;
    t->query[j]=id;
    t->edit.views[j].view=v;
  }
  return df_edit_apply_traced(r->store,e,&t->edit)==DF_OK;
}
#endif
// Never replay an ordered sample on registration or during a cascade.
static inline bool df_sub_settle(DfSubscriptions *r,bool event) {
  if (!r->store || r->reporting || r->round) return false;
  if (r->stopped) return true;
  for (unsigned pass=0;pass<16;pass++) {
    // Do not spin if a caller attached an exhausted propagation budget.
    unsigned attempts=0;
    while (df_propagate(r->store)) if (++attempts==16) {
      // Best effort, including inside a native watch. Keep the last failure
      // across worker reloads. Do not acknowledge or retry the input here.
      r->reporting=true;
      df_edit failure={0};
      df_set(&failure,0,SUB_STALL,df_string_z(event?
        "Input stalled. Watches still pending after 16 propagation attempts.":
        "State stalled. Watches still pending after 16 propagation attempts."));
      if (!failure.failed) df_edit_apply(r->store,&failure);
      df_edit_free(&failure);
      r->reporting=false;
      return false;
    }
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
    if (r->cold) df_unset(&e,0,SUB_CYCLE);
    // Freeze this round's membership. An action may remove itself or a
    // later action and reuse its slot. New watches start next round.
    unsigned slots[DF_SUBSCRIPTION_LIMIT],ids[DF_SUBSCRIPTION_LIMIT],count=r->used;
    for (unsigned j=0;j<count;j++) {
      slots[j]=r->order[j];
      ids[j]=r->routes[slots[j]].callback->id;
    }
    r->round=&e;
    if (!pass && r->hooks.poll && !r->hooks.poll(r,count,slots,ids)) {
      r->round=NULL;
      df_edit_free(&e);
      return false;
    }
    for (unsigned j=0;j<count;j++) {
      unsigned i=slots[j],id=ids[j];
      const Route *route=r->routes+i;
      Delivery *delivery=r->deliveries+i;
      const Callback *cb=route->callback;
      if (delivery->binding || !cb || cb->id!=id || (!delivery->pending && !r->cold)) continue;
      unsigned q=delivery->queryID;
      const char *fn=route->fn;
      df_view *view=delivery->view;
      bool initial=r->cold || delivery->initial;
      delivery->initial=false;
      if (initial) df_sub_reset(&e,id);
      delivery->pending=false;
      const char *err=df_sub_validate(cb->query,view);
      if (!err && (!route->event || (!initial && event && !pass))) {
        Report report={0};
        size_t before=e.count;
        if (r->record) report.inputs=df_view_size(view);
        bool input=route->event;
        if (r->routes==r->registered) df_view_retain(view);
        err=route->action(&e,id,view,&report);
        if (!err && r->record) {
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
          report.event=input;
          r->record(&e,id,fn,&report);
        }
        if (r->routes==r->registered) df_view_release(view);
        if (!route->callback || route->callback->id!=id) continue;
        if (!err) {
          int64_t n=0;
          if (!initial) df_value_int(df_sub_get(r,id,SUB_CALLS),&n);
          df_set(&e,id,SUB_CALLS,df_int(n==INT64_MAX?1:n+1));
        }
      }

      if (err) {
        const char *file=route->file;
        if (r->cold || strcmp(err,df_sub_text(r,id,SUB_ISSUE)) ||
            strcmp(file?file:"",df_sub_text(r,id,SUB_FILE))) {
          df_sub_status(&e,id,file,err);
          int64_t version=0;
          df_value_int(df_sub_get(r,1,SUB_ERRORS),&version);
          df_set(&e,1,SUB_ERRORS,df_int(version==INT64_MAX?1:version+1));
        }
      } else if (initial || *df_sub_text(r,id,SUB_ISSUE)) {
        df_sub_status(&e,id,route->file,NULL);
      }
    }
    r->round=NULL;
    r->cold=false;
    bool empty=e.count==prefix;
    bool ok=!e.failed;
#ifdef DF_TRACE_WRITES
    r->trace.batch.finish=NULL;
    if (ok && batch.finish) ok=df_sub_trace_apply(r,&e,&batch);
    else
#endif
    if (ok && e.count) ok=df_edit_apply(r->store,&e)==DF_OK;
    df_edit_free(&e);
    if (!ok) r->pollEpoch=0;
    if (!ok || empty) return ok;
  }
  // Stop a non-settling graph before it starves the caller.
  r->stopped=true;
  df_edit e={0};
#ifdef DF_TRACE_WRITES
  if (r->trace.batch.finish) r->trace.batch.finish(&e,&r->trace);
#endif
  df_set(&e,0,SUB_CYCLE,df_string_z("Subscriptions did not settle. Repair the bindings and reload."));
  bool ok=!e.failed && df_edit_apply(r->store,&e)==DF_OK;
  df_edit_free(&e);
  return ok;
}
#endif
