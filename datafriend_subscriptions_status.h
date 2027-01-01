#ifndef DATAFRIEND_SUBSCRIPTIONS_STATUS_H
#define DATAFRIEND_SUBSCRIPTIONS_STATUS_H
#include "datafriend_db.h"
#define SUB_CALLS    (DF_TRANSIENT | 1315u)
#define SUB_ISSUE    (DF_TRANSIENT | 1316u)
#define SUB_FILE     (DF_TRANSIENT | 1361u)

static inline void datafriend_subscriptions_status(DatafriendEdit *e,unsigned id,const char *file,const char *issue) {
  if (file) datafriend_set(e,id,SUB_FILE,datafriend_string_z(file));
  else datafriend_unset(e,id,SUB_FILE);
  if (issue) datafriend_set(e,id,SUB_ISSUE,datafriend_string_z(issue));
  else datafriend_unset(e,id,SUB_ISSUE);
}
static inline void datafriend_subscriptions_reset(DatafriendEdit *e,unsigned id) {
  datafriend_unset(e,id,SUB_CALLS);
}
#endif
