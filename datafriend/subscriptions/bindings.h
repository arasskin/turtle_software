#ifndef DF_SUBSCRIPTIONS_H
#define DF_SUBSCRIPTIONS_H
#include "datafriend/db.h"
// The same subscription facts drive saved queries and native watches.
// Diagnostics never participate in the definition watch.
#define SUB_QUERY    (DF_LOCAL | 1310u)
#define SUB_CALLBACK (DF_LOCAL | 1311u)
#define SUB_ENABLED  (DF_LOCAL | 1312u)
#define SUB_EVENT    (DF_LOCAL | 1327u)
#define SUB_CALLS    (DF_TRANSIENT | 1315u)
#define SUB_ISSUE    (DF_TRANSIENT | 1316u)
#define SUB_FILE     (DF_TRANSIENT | 1361u)

typedef struct {
  unsigned query;
  const char *name;
  bool enabled,event;
} Subscription;

static inline df_watch *subWatch(df_store *s,unsigned field,int kind,df_closure changed) {
  df_match rows[]={
    {df_var(0),field,df_const(df_int(kind)),true},
    {df_var(0),SUB_QUERY,df_var(1),DF_PULL},
    {df_var(0),SUB_CALLBACK,df_var(2),DF_PULL},
    {df_var(0),SUB_ENABLED,df_var(3),DF_PULL},
    {df_var(0),SUB_EVENT,df_var(4),DF_PULL}
  };
  return df_watch_query(s,(df_query_spec){rows,5,false},changed);
}
// Borrowed until the next edit.
static inline Subscription subRead(df_view *v,unsigned id) {
  Subscription b={0};
  df_value raw;
  b.name=df_view_text_z(v,id,SUB_CALLBACK);
  if (!b.name) b.name="";
  if (df_view_get(v,id,SUB_QUERY,&raw)==DF_OK) df_value_entity(raw,&b.query);
  if (df_view_get(v,id,SUB_ENABLED,&raw)==DF_OK) df_value_bool(raw,&b.enabled);
  if (df_view_get(v,id,SUB_EVENT,&raw)==DF_OK) df_value_bool(raw,&b.event);
  return b;
}
static inline void subDefine(df_edit *e,unsigned id,unsigned q,const char *fn) {
  df_edit_set(e,id,SUB_QUERY,df_entity(q));
  df_edit_set(e,id,SUB_CALLBACK,df_string_z(fn));
  df_edit_set(e,id,SUB_ENABLED,df_bool(true));
}
static inline void subStatus(df_edit *e,unsigned id,const char *file,const char *issue) {
  if (file) df_edit_set(e,id,SUB_FILE,df_string_z(file));
  else df_edit_unset(e,id,SUB_FILE);
  if (issue) df_edit_set(e,id,SUB_ISSUE,df_string_z(issue));
  else df_edit_unset(e,id,SUB_ISSUE);
}
static inline void subReset(df_edit *e,unsigned id) {
  df_edit_unset(e,id,SUB_CALLS);
  // Discard transient data left by workers that recorded individual accesses.
  df_edit_unset(e,id,DF_TRANSIENT|1360u);
  for (unsigned a=1362;a<=1364;a++) df_edit_unset(e,id,DF_TRANSIENT|a);
}
#endif
