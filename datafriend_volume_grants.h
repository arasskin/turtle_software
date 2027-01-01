#pragma once
#include "datafriend_ipc.h"
// Host-private DF_LOCAL facts. A binding marker distinguishes a new principal
// from an existing principal with no remaining permissions.
typedef struct {
  DatafriendDatabase *ns;
  DatafriendWatch *rows;
  // Optional host policy for bound sessions without an explicit grant.
  bool (*read_by_default)(const char *name);
} DatafriendVolumePermissions;
bool datafriend_volume_permissions_open(DatafriendVolumePermissions *, DatafriendStorage *);
void datafriend_volume_permissions_close(DatafriendVolumePermissions *);
// Host policy is also applied to grants persisted by earlier builds.
DatafriendAccess datafriend_volume_session_access_limit(const char *name);
DatafriendAccess datafriend_volume_permission(const DatafriendVolumePermissions *, uint32_t session, const char *name);
bool datafriend_volume_grant(DatafriendVolumePermissions *, uint32_t session, const char *name, DatafriendAccess access);
// Grant a newly created pair together to an existing session.
bool datafriend_volume_grant_workspace(DatafriendVolumePermissions *, uint32_t session, const char *data, const char *source);
// Set initial grants together, once. Rebinding never restores a revoked grant.
bool datafriend_volume_bind_databases(DatafriendVolumePermissions *, uint32_t session, const char *const names[], size_t count);
bool datafriend_volume_bind_session(DatafriendVolumePermissions *, uint32_t session, const char *initial_workspace);
