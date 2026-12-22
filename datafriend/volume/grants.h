#pragma once
#include "datafriend/ipc.h"
// Host-private DF_LOCAL facts. A binding marker distinguishes a new principal
// from an existing principal with no remaining permissions.
typedef struct {
  df_store *store;
  df_watch *rows;
  // Optional host policy for bound sessions without an explicit grant.
  bool (*read_by_default)(const char *name);
} df_permissions;
bool df_permissions_open(df_permissions *, df_database *);
void df_permissions_close(df_permissions *);
// Host policy is also applied to grants persisted by earlier builds.
df_access df_session_access_limit(const char *name);
df_access df_permission(const df_permissions *, uint32_t session, const char *name);
bool df_grant(df_permissions *, uint32_t session, const char *name, df_access access);
// Grant a newly created pair together to an existing session.
bool df_grant_workspace(df_permissions *, uint32_t session, const char *data, const char *source);
// Set initial grants together, once. Rebinding never restores a revoked grant.
bool df_bind_namespaces(df_permissions *, uint32_t session, const char *const names[], size_t count);
bool df_bind_session(df_permissions *, uint32_t session, const char *initial_workspace);
