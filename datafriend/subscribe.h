#ifndef DATAFRIEND_SUBSCRIBE_H
#define DATAFRIEND_SUBSCRIBE_H
#include "subscriptions/reactions.h"

// Single-translation-unit programs get one default runtime. For independent
// instances, use DfSubscriptions and the explicit *_in functions instead.
static DfSubscriptions df_reactions;
static inline bool df_open_subscriptions(df_store *s,SubReport record) {
  return df_subscriptions_open(&df_reactions,s,record);
}
static inline unsigned df_subscribe(const Query *q,Reaction action) {
  return df_subscribe_in(&df_reactions,NULL,q,action);
}
// The view comes from source. The edit still targets the local store.
// Unsubscribe before closing the source.
static inline unsigned df_subscribe_to(df_store *source,const Query *q,Reaction action) {
  return source ? df_subscribe_in(&df_reactions,source,q,action) : 0;
}
static inline bool df_unsubscribe(unsigned id) {
  return df_unsubscribe_in(&df_reactions,id);
}
static inline bool df_reschedule(unsigned id) {
  return df_reschedule_in(&df_reactions,id);
}
static inline bool df_settle(void) {
  return df_sub_settle(&df_reactions,false);
}
static inline void df_close_subscriptions(void) {
  df_subscriptions_close(&df_reactions);
}
#endif
