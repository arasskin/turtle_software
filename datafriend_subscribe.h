#ifndef DATAFRIEND_SUBSCRIBE_H
#define DATAFRIEND_SUBSCRIBE_H
#include "datafriend_subscriptions_reactions.h"

// Single-translation-unit programs get one default runtime. For independent
// instances, use DatafriendSubscriptions and the explicit *_in functions instead.
static DatafriendSubscriptions df_reactions;
static inline bool datafriend_open_subscriptions(DatafriendDatabase *s,DatafriendSubscriptionsReportFn record) {
  return datafriend_subscriptions_open(&df_reactions,s,record);
}
static inline unsigned datafriend_subscribe(const DatafriendSubscriptionsQuery *q,DatafriendSubscriptionsReaction action) {
  return datafriend_subscriptions_subscribe_in(&df_reactions,NULL,q,action);
}
// The view comes from source. The edit still targets the local namespace.
// Unsubscribe before closing the source.
static inline unsigned datafriend_subscribe_to(DatafriendDatabase *source,const DatafriendSubscriptionsQuery *q,DatafriendSubscriptionsReaction action) {
  return source ? datafriend_subscriptions_subscribe_in(&df_reactions,source,q,action) : 0;
}
static inline bool datafriend_unsubscribe(unsigned id) {
  return datafriend_subscriptions_unsubscribe_in(&df_reactions,id);
}
static inline bool datafriend_reschedule(unsigned id) {
  return datafriend_subscriptions_reschedule_in(&df_reactions,id);
}
static inline bool datafriend_settle(void) {
  return datafriend_subscriptions_settle(&df_reactions,false);
}
static inline void datafriend_close_subscriptions(void) {
  datafriend_subscriptions_close(&df_reactions);
}
#endif
