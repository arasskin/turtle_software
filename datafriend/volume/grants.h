#pragma once
#include "datafriend/ipc.h"
// Host-private DF_LOCAL facts. A binding marker distinguishes a new principal
// from an existing principal with no remaining permissions.
typedef struct {
  df_store *store;
  df_watch *rows;
} df_permissions;
bool df_permissions_open(df_permissions *, df_database *);
void df_permissions_close(df_permissions *);
df_access df_permission(const df_permissions *, uint32_t session, const char *name);
bool df_grant(df_permissions *, uint32_t session, const char *name, df_access access);
bool df_bind_session(df_permissions *, uint32_t session, const char *initial_workspace);
