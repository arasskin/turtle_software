#include "datafriend_volume_grants.h"
#include "datafriend_borrow.h"
enum {
  SESSION = DF_LOCAL | 1,
  NAME = DF_LOCAL | 2,
  READ_GRANT = DF_LOCAL | 3,
  WRITE_GRANT = DF_LOCAL | 4
};
#define CONTROL "GenesisPermissions"
DatafriendAccess datafriend_volume_session_access_limit(const char *name) {
  if (!name || !*name || !strcmp(name, CONTROL) || strlen(name) > 255 ||
      strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, ".."))
    return DF_ACCESS_NONE;
  return !strcmp(name, "genesis-meta") ? DF_ACCESS_READ : DF_ACCESS_WRITE;
}
bool datafriend_volume_permissions_open(DatafriendVolumePermissions *p, DatafriendStorage *db) {
  DatafriendBuffer err = {0};
  p->read_by_default = NULL;
  p->ns = datafriend_database_open(db, CONTROL, &err);
  datafriend_free(err.data);
  p->rows =
      p->ns ? datafriend_watch_query(p->ns, (DatafriendQuerySpec){.all = true}, (DatafriendClosure){0}) : NULL;
  return p->rows != NULL;
}
void datafriend_volume_permissions_close(DatafriendVolumePermissions *p) {
  if (p->rows)
    datafriend_watch_remove(p->ns, &p->rows);
  *p = (DatafriendVolumePermissions){0};
}
static uint32_t datafriend_volume_find(const DatafriendVolumePermissions *p, uint32_t session, const char *name) {
  if (!p || !p->rows || !session || !name)
    return 0;
  DatafriendView *v = p->rows->result;
  size_t len = strlen(name);
  for (size_t i = 0; i < datafriend_view_size(v); i++) {
    uint64_t k;
    datafriend_view_at(v, i, &k);
    if ((uint32_t)k != SESSION)
      continue;
    uint32_t id = k >> 32;
    DatafriendValue raw; DatafriendSlice text;
    int64_t owner;
    if (datafriend_view_get(v, id, SESSION, &raw) == DF_OK && datafriend_value_int(raw, &owner) == DF_OK &&
        owner == session && datafriend_view_get(v, id, NAME, &raw) == DF_OK &&
        datafriend_value_text(raw, &text) == DF_OK && text.size == len && !memcmp(text.data, name, len))
      return id;
  }
  return 0;
}
DatafriendAccess datafriend_volume_permission(const DatafriendVolumePermissions *p, uint32_t session, const char *name) {
  uint32_t id = datafriend_volume_find(p, session, name);
  DatafriendAccess limit = datafriend_volume_session_access_limit(name);
  if (!limit)
    return DF_ACCESS_NONE;
  if (!id)
    return p && p->read_by_default && datafriend_volume_find(p, session, "") && p->read_by_default(name)
               ? DF_ACCESS_READ
               : DF_ACCESS_NONE;
  DatafriendValue raw;
  bool yes;
  if (datafriend_view_get(p->rows->result, id, READ_GRANT, &raw) != DF_OK ||
      datafriend_value_bool(raw, &yes) != DF_OK || !yes)
    return DF_ACCESS_NONE;
  return limit == DF_ACCESS_WRITE &&
                 datafriend_view_get(p->rows->result, id, WRITE_GRANT, &raw) == DF_OK &&
                 datafriend_value_bool(raw, &yes) == DF_OK && yes
             ? DF_ACCESS_WRITE
             : DF_ACCESS_READ;
}
static bool datafriend_volume_put(DatafriendVolumePermissions *p, DatafriendEdit *e, uint32_t sid, const char *name, DatafriendAccess access) {
  uint32_t id = datafriend_volume_find(p, sid, name);
  // An explicit denial must override a default read, including after restart.
  if (!access && !p->read_by_default)
    return !id || datafriend_edit_delete(e, id);
  if (!id)
    id = datafriend_edit_create_entity(e, p->ns);
  return id && datafriend_set(e, id, SESSION, datafriend_int(sid)) &&
         datafriend_set(e, id, NAME, datafriend_string_z(name)) &&
         datafriend_set(e, id, READ_GRANT, datafriend_bool(*name && access != DF_ACCESS_NONE)) &&
         datafriend_set(e, id, WRITE_GRANT, datafriend_bool(access == DF_ACCESS_WRITE));
}
bool datafriend_volume_grant(DatafriendVolumePermissions *p, uint32_t sid, const char *name, DatafriendAccess access) {
  DatafriendAccess limit = datafriend_volume_session_access_limit(name);
  if (!p || !p->rows || !sid || !limit || (unsigned)access > (unsigned)limit)
    return false;
  DatafriendEdit e = {0};
  bool ok = (datafriend_volume_find(p, sid, "") || datafriend_volume_put(p, &e, sid, "", DF_ACCESS_READ)) &&
            datafriend_volume_put(p, &e, sid, name, access) && datafriend_edit_apply(p->ns, &e) == DF_OK;
  datafriend_edit_free(&e);
  return ok;
}
bool datafriend_volume_grant_workspace(DatafriendVolumePermissions *p, uint32_t sid, const char *data, const char *source) {
  if (!p || !p->rows || !sid || datafriend_volume_session_access_limit(data) != DF_ACCESS_WRITE ||
      datafriend_volume_session_access_limit(source) != DF_ACCESS_WRITE || !strcmp(data, source))
    return false;
  DatafriendEdit edit = {0};
  bool ok = (datafriend_volume_find(p, sid, "") || datafriend_volume_put(p, &edit, sid, "", DF_ACCESS_READ)) &&
            datafriend_volume_put(p, &edit, sid, data, DF_ACCESS_WRITE) && datafriend_volume_put(p, &edit, sid, source, DF_ACCESS_WRITE) &&
            datafriend_edit_apply(p->ns, &edit) == DF_OK;
  datafriend_edit_free(&edit);
  return ok;
}
bool datafriend_volume_bind_databases(DatafriendVolumePermissions *p, uint32_t sid, const char *const names[], size_t count) {
  if (!p || !p->rows || !sid || !names || !count)
    return false;
  for (size_t i = 0; i < count; ++i) {
    if (datafriend_volume_session_access_limit(names[i]) != DF_ACCESS_WRITE)
      return false;
    for (size_t j = 0; j < i; ++j)
      if (!strcmp(names[i], names[j]))
        return false;
  }
  if (datafriend_volume_find(p, sid, ""))
    return true;
  DatafriendEdit e = {0};
  bool ok = datafriend_volume_put(p, &e, sid, "", DF_ACCESS_READ);
  for (size_t i = 0; ok && i < count; ++i)
    ok = datafriend_volume_put(p, &e, sid, names[i], DF_ACCESS_WRITE);
  ok = ok && datafriend_edit_apply(p->ns, &e) == DF_OK;
  datafriend_edit_free(&e);
  return ok;
}
bool datafriend_volume_bind_session(DatafriendVolumePermissions *p, uint32_t sid, const char *name) {
  return datafriend_volume_bind_databases(p, sid, &name, 1);
}
