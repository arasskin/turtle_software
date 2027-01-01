// Typed query reactions. A watch only marks a delivery pending. Each round
// runs a stable snapshot of the subscribers, then commits one shared edit.
#ifndef DATAFRIEND_SUBSCRIPTIONS_REACTIONS_H
#define DATAFRIEND_SUBSCRIPTIONS_REACTIONS_H
#include "datafriend_subscriptions_typed.h"
#include "datafriend_subscriptions_report.h"
#include "datafriend_subscriptions_status.h"
#include <string.h>
#include <math.h>

typedef struct {
  const DatafriendSubscriptionsCallback *callback;
  DatafriendSubscriptionsReaction action;
  const char *fn,*file;
  bool event;
  unsigned button;
} DatafriendSubscriptionsRoute;
typedef struct {
  DatafriendView *view; // Borrowed from the direct watch while registered.
  bool pending,initial;
  unsigned queryID;
  const void *binding; // Optional host-defined source instead of a query.
  DatafriendWatch *watch;
  DatafriendDatabase *ns;
  const DatafriendSubscriptionsCallback *callback;
} DatafriendSubscriptionsDelivery;
typedef struct DatafriendSubscriptions DatafriendSubscriptions;
// An optional host can record a binding and supply a handle, source
// location and query ID. Set external only when it also delivers the view.
typedef struct {
  bool (*attach)(DatafriendDatabase *,const DatafriendSubscriptionsQuery *,DatafriendSubscriptionsReaction,const void *,DatafriendClosure,DatafriendSubscriptionsInfo *,bool *external);
  void (*detach)(unsigned);
  bool (*poll)(DatafriendSubscriptions *,unsigned,unsigned *,unsigned *);
  // Publish or discard native registrations staged by this round. New
  // subscriptions can deliver on the next pass. A rejected edit stays failed.
  bool (*finish_round)(bool committed);
} DatafriendSubscriptionsHooks;
struct DatafriendSubscriptions {
  DatafriendDatabase *ns;
  const DatafriendSubscriptionsRoute *routes;
  DatafriendSubscriptionsReportFn record;
  unsigned count,nextHandle;
  DatafriendSubscriptionsDelivery deliveries[DF_SUBSCRIPTION_LIMIT];
  bool cold,stopped,reporting;
  DatafriendEdit *round;
  uint64_t pollEpoch;
  unsigned order[DF_SUBSCRIPTION_LIMIT],used;
  DatafriendSubscriptionsHooks hooks;
  DatafriendSubscriptionsCallback callbacks[DF_SUBSCRIPTION_LIMIT];
  DatafriendSubscriptionsRoute registered[DF_SUBSCRIPTION_LIMIT];
#ifdef DF_TRACE_WRITES
  DatafriendSubscriptionsTrace trace;
#endif
};
static void datafriend_subscriptions_deliver(void *ctx,DatafriendView *view) {
  DatafriendSubscriptionsDelivery *d=ctx;
  d->view=view;
  d->pending=true;
}
// Schedule another read of the current view. Repeated requests coalesce.
// Only state reactions can run without a new event or host message.
static inline bool datafriend_subscriptions_reschedule_in(DatafriendSubscriptions *r,unsigned id) {
  for (unsigned i=0;i<r->count;i++) {
    const DatafriendSubscriptionsRoute *route=&r->routes[i];
    if (!route->callback || route->callback->id!=id) continue;
    if (route->event || r->deliveries[i].binding) return false;
    r->deliveries[i].pending=true;
    return true;
  }
  return false;
}
static void datafriend_subscriptions_notify(void *ctx,DatafriendView *view) {
  DatafriendSubscriptionsDelivery *d=ctx;
  if (d->callback->run) d->callback->run(d->ns,view);
  else datafriend_subscriptions_deliver(d,view);
}
static bool datafriend_subscriptions_watch(DatafriendSubscriptions *r,unsigned i,const DatafriendSubscriptionsCallback *cb,DatafriendDatabase *source) {
  DatafriendSubscriptionsDelivery *d=&r->deliveries[i];
  d->ns=source;
  d->callback=cb;
  const DatafriendSubscriptionsQuery *q=d->callback->query;
  DatafriendMatch terms[32];
  unsigned n=0;
  if (!q || datafriend_subscriptions_typed_query_error(q)) return false;
  for (;n<32 && datafriend_subscriptions_query_field_at(q,n);n++) {
    DatafriendSubscriptionsTerm t=datafriend_subscriptions_query_term_at(q,n);
    if (t.field->database_name) return false;
    terms[n]=(DatafriendMatch){t.subject,datafriend_attribute_key(t.field),t.value,t.projection};
  }
  d->watch=datafriend_watch_query(source,(DatafriendQuerySpec){terms,n,false},(DatafriendClosure){datafriend_subscriptions_notify,d});
  return d->watch!=NULL;
}

static inline void datafriend_subscriptions_detach(DatafriendSubscriptions *r,unsigned i) {
  DatafriendSubscriptionsDelivery *d=&r->deliveries[i];
  if (d->watch) datafriend_watch_remove(d->ns,&d->watch);
  if (r->hooks.detach) r->hooks.detach(r->callbacks[i].id);
  r->callbacks[i]=(DatafriendSubscriptionsCallback){0};
  *d=(DatafriendSubscriptionsDelivery){0};
  r->registered[i]=(DatafriendSubscriptionsRoute){0};
}
static inline void datafriend_subscriptions_close(DatafriendSubscriptions *r) {
  for (unsigned i=0;i<r->count;i++)
    if (r->routes[i].callback) datafriend_subscriptions_detach(r,i);
  *r=(DatafriendSubscriptions){.nextHandle=r->nextHandle};
}

// Initialize a zeroed runtime at a stable address. The caller owns the
// namespace, queries and callbacks until removal or close.
static inline bool datafriend_subscriptions_open(DatafriendSubscriptions *r,DatafriendDatabase *s,DatafriendSubscriptionsReportFn record) {
  if (!s || r->ns) return false;
  r->ns=s;
  if (!r->nextHandle) r->nextHandle=0x3ffe0000u;
  r->routes=r->registered;
  r->record=record;
  r->cold=true;
  return true;
}

// Slots are stable because watches keep pointers to them. Registration order
// and handles are independent of slots, including during a running callback.
static inline unsigned datafriend_subscriptions_bind(DatafriendSubscriptions *r,DatafriendDatabase *source,const DatafriendSubscriptionsQuery *query,
                                   DatafriendSubscriptionsReaction action,bool event,const void *binding) {
  if (!r->ns || r->routes!=r->registered || r->used>=DF_SUBSCRIPTION_LIMIT ||
      (!query && !binding) || !action) return 0;
  unsigned i=0;
  while (i<r->count && r->registered[i].callback) i++;
  DatafriendSubscriptionsDelivery *d=&r->deliveries[i];
  DatafriendSubscriptionsInfo info={0};
  bool external=false;
  if (r->hooks.attach) {
    DatafriendClosure notify={datafriend_subscriptions_deliver,d};
    if (!r->hooks.attach(source,query,action,binding,notify,&info,&external)) {
      *d=(DatafriendSubscriptionsDelivery){0};
      return 0;
    }
  } else {
    if (r->nextHandle>=0xff000000u) return 0;
    info=(DatafriendSubscriptionsInfo){r->nextHandle++,query && query->id ? query->id : 0,"native",""};
    if (!info.query) info.query=info.id;
    for (unsigned j=0;j<r->count;j++)
      if (r->registered[j].callback && r->callbacks[j].query==query &&
          r->deliveries[j].binding==binding)
        info.query=r->deliveries[j].queryID;
  }
  r->callbacks[i]=(DatafriendSubscriptionsCallback){info.id,query,NULL};
  d->binding=binding;
  if (!external && !binding && !datafriend_subscriptions_watch(r,i,&r->callbacks[i],source?source:r->ns)) {
    datafriend_subscriptions_detach(r,i);
    return 0;
  }
  d->queryID=info.query;
  d->initial=true;
  r->registered[i]=(DatafriendSubscriptionsRoute){&r->callbacks[i],action,info.name,info.file,event,0};
  r->order[r->used++]=i;
  if (i==r->count) r->count++;
  return info.id;
}

static inline unsigned datafriend_subscriptions_subscribe_in(DatafriendSubscriptions *r,DatafriendDatabase *source,const DatafriendSubscriptionsQuery *q,DatafriendSubscriptionsReaction fn) {
  return datafriend_subscriptions_bind(r,source,q,fn,false,NULL);
}
static inline bool datafriend_subscriptions_unsubscribe_in(DatafriendSubscriptions *r,unsigned id) {
  if (!id || r->routes!=r->registered) return false;
  for (unsigned j=0;j<r->used;j++) {
    unsigned i=r->order[j];
    if (r->callbacks[i].id!=id) continue;
    datafriend_subscriptions_detach(r,i);
    r->used--;
    for (;j<r->used;j++) r->order[j]=r->order[j+1];
    while (r->count && !r->registered[r->count-1].callback) r->count--;
    DatafriendEdit local={0};
    DatafriendEdit *e=r->round ? r->round : &local;
    datafriend_subscriptions_status(e,id,NULL,NULL);
    datafriend_subscriptions_reset(e,id);
    if (r->round) return !e->failed;
    bool ok=!local.failed && datafriend_edit_apply(r->ns,&local)==DF_OK;
    datafriend_edit_free(&local);
    return ok;
  }
  return false;
}
// A typed declaration checks the plan at registration. Data may still be
// edited independently, so validate projected scalar values on delivery.
static const char *datafriend_subscriptions_validate(const DatafriendSubscriptionsQuery *q,DatafriendView *view) {
  if (!view) return "Missing query watch";
  if (!datafriend_view_size(view)) return NULL;
  for (unsigned i=0;i<32;i++) {
    const DatafriendSubscriptionsAttribute *field=datafriend_subscriptions_query_field_at(q,i);
    if (!field) break;
    unsigned entity=q->entity;
    if (!q->fields[0]) {
      DatafriendSubscriptionsTerm t=datafriend_subscriptions_query_term_at(q,i);
      if (datafriend_var_index(t.subject)!=-1 || t.projection!=1) continue;
      if (datafriend_value_entity(t.subject,&entity)!=DF_OK) return "Invalid subject";
    }
    DatafriendValue raw;
    double n;
    if (datafriend_view_get_checked(view,entity,field,&raw)!=DF_OK ||
        (field->type==df_number && (datafriend_value_real(raw,&n)!=DF_OK || !isfinite(n))))
      return "Invalid scalar value for declared query";
  }
  return NULL;
}
static DatafriendValue datafriend_subscriptions_get(DatafriendSubscriptions *r,unsigned id,unsigned field) {
  DatafriendValue b={0};
  datafriend_get(r->ns,id,field,&b);
  return b;
}
static const char *datafriend_subscriptions_text(DatafriendSubscriptions *r,unsigned id,unsigned field) {
  const char *s=datafriend_text_z(r->ns,id,field);
  return s?s:"";
}
#ifdef DF_TRACE_WRITES
static bool datafriend_subscriptions_trace_apply(DatafriendSubscriptions *r,DatafriendEdit *e,const DatafriendSubscriptionsBatch *batch) {
  DatafriendSubscriptionsTrace *t=&r->trace;
  t->batch=*batch;
  t->edit.view_count=0;
  t->overflow=false;
  for (unsigned i=0;i<r->count;i++) {
    unsigned id=r->deliveries[i].queryID;
    DatafriendView *v=r->deliveries[i].view;
    if (!v) continue;
    if (t->edit.view_count==DF_TRACE_VIEWS) { t->overflow=true; break; }
    unsigned j=t->edit.view_count++;
    t->query[j]=id;
    t->edit.views[j].view=v;
  }
  return datafriend_edit_apply_traced(r->ns,e,&t->edit)==DF_OK;
}
#endif
// Never replay an ordered sample on registration or during a cascade.
static inline bool datafriend_subscriptions_settle(DatafriendSubscriptions *r,bool event) {
  if (!r->ns || r->reporting || r->round) return false;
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
      datafriend_edit_free(&e);
      return false;
    }
    for (unsigned j=0;j<count;j++) {
      unsigned i=slots[j],id=ids[j];
      const DatafriendSubscriptionsRoute *route=r->routes+i;
      DatafriendSubscriptionsDelivery *delivery=r->deliveries+i;
      const DatafriendSubscriptionsCallback *cb=route->callback;
      if (delivery->binding || !cb || cb->id!=id || (!delivery->pending && !r->cold)) continue;
      unsigned q=delivery->queryID;
      const char *fn=route->fn;
      DatafriendView *view=delivery->view;
      bool initial=r->cold || delivery->initial;
      delivery->initial=false;
      if (initial) datafriend_subscriptions_reset(&e,id);
      delivery->pending=false;
      const char *err=datafriend_subscriptions_validate(cb->query,view);
      if (!err && (!route->event || (!initial && event && !pass))) {
        DatafriendSubscriptionsReport report={0};
        size_t before=e.count;
        if (r->record) report.inputs=datafriend_view_size(view);
        bool input=route->event;
        if (r->routes==r->registered) datafriend_view_retain(view);
        err=route->action(&e,id,view,&report);
        if (!err && r->record) {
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
          report.event=input;
          r->record(&e,id,fn,&report);
        }
        if (r->routes==r->registered) datafriend_view_release(view);
        if (!route->callback || route->callback->id!=id) continue;
        if (!err) {
          int64_t n=0;
          if (!initial) datafriend_value_int(datafriend_subscriptions_get(r,id,SUB_CALLS),&n);
          datafriend_set(&e,id,SUB_CALLS,datafriend_int(n==INT64_MAX?1:n+1));
        }
      }

      if (err) {
        const char *file=route->file;
        if (r->cold || strcmp(err,datafriend_subscriptions_text(r,id,SUB_ISSUE)) ||
            strcmp(file?file:"",datafriend_subscriptions_text(r,id,SUB_FILE))) {
          datafriend_subscriptions_status(&e,id,file,err);
          int64_t version=0;
          datafriend_value_int(datafriend_subscriptions_get(r,1,SUB_ERRORS),&version);
          datafriend_set(&e,1,SUB_ERRORS,datafriend_int(version==INT64_MAX?1:version+1));
        }
      } else if (initial || *datafriend_subscriptions_text(r,id,SUB_ISSUE)) {
        datafriend_subscriptions_status(&e,id,route->file,NULL);
      }
    }
    r->round=NULL;
    r->cold=false;
    bool empty=e.count==prefix;
    bool ok=!e.failed;
#ifdef DF_TRACE_WRITES
    r->trace.batch.finish=NULL;
    if (ok && batch.finish) ok=datafriend_subscriptions_trace_apply(r,&e,&batch);
    else
#endif
    if (ok && datafriend_edit_pending(&e)) ok=datafriend_edit_apply(r->ns,&e)==DF_OK;
    datafriend_edit_free(&e);
    if (r->hooks.finish_round && !r->hooks.finish_round(ok)) ok=false;
    if (!ok) r->pollEpoch=0;
    if (!ok || empty) return ok;
  }
  // Stop a non-settling graph before it starves the caller.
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
