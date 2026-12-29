#ifndef DF_SUB_STATUS_H
#define DF_SUB_STATUS_H
#include "datafriend/db.h"
#define SUB_CALLS    (DF_TRANSIENT | 1315u)
#define SUB_ISSUE    (DF_TRANSIENT | 1316u)
#define SUB_FILE     (DF_TRANSIENT | 1361u)

static inline void df_sub_status(df_edit *e,unsigned id,const char *file,const char *issue) {
  if (file) df_set(e,id,SUB_FILE,df_string_z(file));
  else df_unset(e,id,SUB_FILE);
  if (issue) df_set(e,id,SUB_ISSUE,df_string_z(issue));
  else df_unset(e,id,SUB_ISSUE);
}
static inline void df_sub_reset(df_edit *e,unsigned id) {
  df_unset(e,id,SUB_CALLS);
}
#endif
