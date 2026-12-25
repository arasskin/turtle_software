#include "grants.h"
#include "datafriend/borrow.h"
enum {
  SESSION = DF_LOCAL | 1,
  NAME = DF_LOCAL | 2,
  READ_GRANT = DF_LOCAL | 3,
  WRITE_GRANT = DF_LOCAL | 4
};
#define CONTROL "GenesisPermissions"
df_access df_session_access_limit(const char *name) {
  if (!name || !*name || !strcmp(name, CONTROL) || strlen(name) > 255 ||
      strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, ".."))
    return DF_ACCESS_NONE;
  return !strcmp(name, "genesis-meta") ? DF_ACCESS_READ : DF_ACCESS_WRITE;
}
bool df_permissions_open(df_permissions *p, df_database *db) {
  df_buffer err = {0};
  p->read_by_default = NULL;
  p->store = df_namespace_open(db, CONTROL, &err);
  df_free(err.data);
  p->rows =
      p->store ? df_watch_query(p->store, (df_query_spec){.all = true}, (df_closure){0}) : NULL;
  return p->rows != NULL;
}
void df_permissions_close(df_permissions *p) {
  if (p->rows)
    df_watch_remove(p->store, &p->rows);
  *p = (df_permissions){0};
}
static uint32_t find(const df_permissions *p, uint32_t session, const char *name) {
  if (!p || !p->rows || !session || !name)
    return 0;
  df_view *v = p->rows->result;
  size_t len = strlen(name);
  for (size_t i = 0; i < df_view_size(v); i++) {
    uint64_t k;
    df_view_at(v, i, &k);
    if ((uint32_t)k != SESSION)
      continue;
    uint32_t id = k >> 32;
    df_value raw; df_slice text;
    int64_t owner;
    if (df_view_get(v, id, SESSION, &raw) == DF_OK && df_value_int(raw, &owner) == DF_OK &&
        owner == session && df_view_get(v, id, NAME, &raw) == DF_OK &&
        df_value_text(raw, &text) == DF_OK && text.size == len && !memcmp(text.data, name, len))
      return id;
  }
  return 0;
}
df_access df_permission(const df_permissions *p, uint32_t session, const char *name) {
  uint32_t id = find(p, session, name);
  df_access limit = df_session_access_limit(name);
  if (!limit)
    return DF_ACCESS_NONE;
  if (!id)
    return p && p->read_by_default && find(p, session, "") && p->read_by_default(name)
               ? DF_ACCESS_READ
               : DF_ACCESS_NONE;
  df_value raw;
  bool yes;
  if (df_view_get(p->rows->result, id, READ_GRANT, &raw) != DF_OK ||
      df_value_bool(raw, &yes) != DF_OK || !yes)
    return DF_ACCESS_NONE;
  return limit == DF_ACCESS_WRITE &&
                 df_view_get(p->rows->result, id, WRITE_GRANT, &raw) == DF_OK &&
                 df_value_bool(raw, &yes) == DF_OK && yes
             ? DF_ACCESS_WRITE
             : DF_ACCESS_READ;
}
static bool put(df_permissions *p, df_edit *e, uint32_t sid, const char *name, df_access access) {
  uint32_t id = find(p, sid, name);
  // An explicit denial must override a default read, including after restart.
  if (!access && !p->read_by_default)
    return !id || df_edit_delete(e, id);
  if (!id)
    id = df_edit_create(e, p->store);
  return id && df_edit_set(e, id, SESSION, df_int(sid)) &&
         df_edit_set(e, id, NAME, df_string_z(name)) &&
         df_edit_set(e, id, READ_GRANT, df_bool(*name && access != DF_ACCESS_NONE)) &&
         df_edit_set(e, id, WRITE_GRANT, df_bool(access == DF_ACCESS_WRITE));
}
bool df_grant(df_permissions *p, uint32_t sid, const char *name, df_access access) {
  df_access limit = df_session_access_limit(name);
  if (!p || !p->rows || !sid || !limit || (unsigned)access > (unsigned)limit)
    return false;
  df_edit e = {0};
  bool ok = (find(p, sid, "") || put(p, &e, sid, "", DF_ACCESS_READ)) &&
            put(p, &e, sid, name, access) && df_edit_apply(p->store, &e) == DF_OK;
  df_edit_free(&e);
  return ok;
}
bool df_grant_workspace(df_permissions *p, uint32_t sid, const char *data, const char *source) {
  if (!p || !p->rows || !sid || df_session_access_limit(data) != DF_ACCESS_WRITE ||
      df_session_access_limit(source) != DF_ACCESS_WRITE || !strcmp(data, source))
    return false;
  df_edit edit = {0};
  bool ok = (find(p, sid, "") || put(p, &edit, sid, "", DF_ACCESS_READ)) &&
            put(p, &edit, sid, data, DF_ACCESS_WRITE) && put(p, &edit, sid, source, DF_ACCESS_WRITE) &&
            df_edit_apply(p->store, &edit) == DF_OK;
  df_edit_free(&edit);
  return ok;
}
bool df_bind_namespaces(df_permissions *p, uint32_t sid, const char *const names[], size_t count) {
  if (!p || !p->rows || !sid || !names || !count)
    return false;
  for (size_t i = 0; i < count; ++i) {
    if (df_session_access_limit(names[i]) != DF_ACCESS_WRITE)
      return false;
    for (size_t j = 0; j < i; ++j)
      if (!strcmp(names[i], names[j]))
        return false;
  }
  if (find(p, sid, ""))
    return true;
  df_edit e = {0};
  bool ok = put(p, &e, sid, "", DF_ACCESS_READ);
  for (size_t i = 0; ok && i < count; ++i)
    ok = put(p, &e, sid, names[i], DF_ACCESS_WRITE);
  ok = ok && df_edit_apply(p->store, &e) == DF_OK;
  df_edit_free(&e);
  return ok;
}
bool df_bind_session(df_permissions *p, uint32_t sid, const char *name) {
  return df_bind_namespaces(p, sid, &name, 1);
}
