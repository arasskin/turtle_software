#ifndef DATAFRIEND_SUBSCRIPTIONS_BINDINGS_H
#define DATAFRIEND_SUBSCRIPTIONS_BINDINGS_H
#include "datafriend_subscriptions_status.h"
// The same subscription facts drive saved queries and native watches.
// Diagnostics never participate in the definition watch.
#define SUB_QUERY    (DF_LOCAL | 1310u)
#define SUB_CALLBACK (DF_LOCAL | 1311u)
#define SUB_ENABLED  (DF_LOCAL | 1312u)
#define SUB_EVENT    (DF_LOCAL | 1327u)

typedef struct {
  unsigned query;
  const char *name;
  bool enabled,event;
} DatafriendSubscriptionsBinding;

static inline DatafriendWatch *datafriend_subscriptions_saved_watch(DatafriendDatabase *s,unsigned field,int kind,DatafriendClosure changed) {
  DatafriendMatch rows[]={
    {datafriend_var(0),field,datafriend_int(kind),true},
    {datafriend_var(0),SUB_QUERY,datafriend_var(1),DF_PULL},
    {datafriend_var(0),SUB_CALLBACK,datafriend_var(2),DF_PULL},
    {datafriend_var(0),SUB_ENABLED,datafriend_var(3),DF_PULL},
    {datafriend_var(0),SUB_EVENT,datafriend_var(4),DF_PULL}
  };
  return datafriend_watch_query(s,(DatafriendQuerySpec){rows,5,false},changed);
}
// Borrowed until the next edit.
static inline DatafriendSubscriptionsBinding datafriend_subscriptions_read(DatafriendView *v,unsigned id) {
  DatafriendSubscriptionsBinding b={0};
  DatafriendValue raw;
  b.name=datafriend_view_text_z(v,id,SUB_CALLBACK);
  if (!b.name) b.name="";
  if (datafriend_view_get(v,id,SUB_QUERY,&raw)==DF_OK) datafriend_value_entity(raw,&b.query);
  if (datafriend_view_get(v,id,SUB_ENABLED,&raw)==DF_OK) datafriend_value_bool(raw,&b.enabled);
  if (datafriend_view_get(v,id,SUB_EVENT,&raw)==DF_OK) datafriend_value_bool(raw,&b.event);
  return b;
}
static inline void datafriend_subscriptions_define(DatafriendEdit *e,unsigned id,unsigned q,const char *fn) {
  datafriend_set(e,id,SUB_QUERY,datafriend_entity(q));
  datafriend_set(e,id,SUB_CALLBACK,datafriend_string_z(fn));
  datafriend_set(e,id,SUB_ENABLED,datafriend_bool(true));
}
static inline void datafriend_subscriptions_saved_reset(DatafriendEdit *e,unsigned id) {
  datafriend_subscriptions_reset(e,id);
  // Discard transient data left by workers that recorded individual accesses.
  datafriend_unset(e,id,DF_TRANSIENT|1360u);
  for (unsigned a=1362;a<=1364;a++) datafriend_unset(e,id,DF_TRANSIENT|a);
}
#endif
