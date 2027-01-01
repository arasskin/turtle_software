#ifndef DATAFRIEND_WEB_DB_H
#define DATAFRIEND_WEB_DB_H
#include "datafriend_web_core.h"
#include "datafriend_web_schema.h"
#include <stdbool.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Native C API. Serialize access on one application thread. */
typedef struct DatafriendWebDatabase DatafriendWebDatabase;
typedef struct DatafriendWebView DatafriendWebView;
typedef struct DatafriendWebWatch DatafriendWebWatch;
typedef enum DatafriendWebStatus { DF_OK = 0, DF_ABSENT = 1, DF_ERROR = -1 } DatafriendWebStatus;
typedef enum DatafriendWebDurability { DF_BUFFERED = 0, DF_SYNC = 1, DF_ASYNC = 2 } DatafriendWebDurability;
typedef struct DatafriendWebOptions {
  const char *directory, *database_name;
  DatafriendWebDurability durability;
  size_t map_bytes; /* Zero selects 1 GiB of virtual address space. */
} DatafriendWebOptions;
/* Bytes/text in values are borrowed. Edit builders copy them on append. Tag 0
 * is already encoded bytes, preserving opaque application codecs. */
typedef struct DatafriendWebValue {
  uint8_t tag;
  uint64_t bits;
  const void *data;
  size_t size;
} DatafriendWebValue;
static inline DatafriendWebValue datafriend_web_int(int64_t n) {
  DatafriendWebValue v = {3, (uint64_t)n, NULL, 0};
  return v;
}
static inline DatafriendWebValue datafriend_web_bool(bool n) {
  DatafriendWebValue v = {1, n, NULL, 0};
  return v;
}
static inline DatafriendWebValue datafriend_web_entity(uint32_t n) {
  DatafriendWebValue v = {6, n, NULL, 0};
  return v;
}
static inline DatafriendWebValue datafriend_web_string(const char *s, size_t n) {
  DatafriendWebValue v = {2, 0, s, n};
  return v;
}
static inline DatafriendWebValue datafriend_web_string_z(const char *s) { return datafriend_web_string(s, strlen(s)); }
static inline DatafriendWebValue datafriend_web_encoded(const void *p, size_t n) {
  DatafriendWebValue v = {0, 0, p, n};
  return v;
}
static inline DatafriendWebValue datafriend_web_bytes_value(const void *p, size_t n) {
  DatafriendWebValue v = {5, 0, p, n};
  return v;
}
static inline DatafriendWebValue datafriend_web_real(double n) {
  DatafriendWebValue v = {4, 0, NULL, 0};
  if (n == 0)
    n = 0;
  memcpy(&v.bits, &n, 8);
  return v;
}
/* Query positions accept ordinary values as constants. Only datafriend_web_var
 * introduces a binding. Its private in-memory tag has no wire encoding. */
static inline DatafriendWebValue datafriend_web_var(int n) {
  DatafriendWebValue v = {63, (uint64_t)n, NULL, 0};
  return v;
}
/* 0..63 for a variable, -1 for a constant, -2 for an invalid variable. */
static inline int datafriend_web_var_index(DatafriendWebValue term) {
  if (term.tag != datafriend_web_var(0).tag) return -1;
  return term.bits < 64 ? (int)term.bits : -2;
}
typedef struct DatafriendWebMatch {
  DatafriendWebValue entity;
  uint32_t attribute;
  DatafriendWebValue value;
  bool project;
} DatafriendWebMatch;
typedef struct DatafriendWebQuerySpec {
  const DatafriendWebMatch *clauses;
  size_t count;
  bool all;
} DatafriendWebQuerySpec;
typedef struct DatafriendWebSlice {
  const uint8_t *data;
  size_t size;
} DatafriendWebSlice;
/* Init to zero. Reusable storage: apply/clear retains capacity; free releases it.
 * Create reserves IDs within this batch; concurrent ID allocation invalidates
 * its apply. The counter and fields commit together. Failed apply clears the
 * batch but never commits a subset. */
typedef struct DatafriendWebEdit {
  void *items;
  size_t count, capacity;
  uint8_t *data;
  size_t size, bytes_capacity;
  DatafriendWebDatabase *ns;
  uint64_t first_entity, next_entity;
  bool failed;
} DatafriendWebEdit;
typedef void (*DatafriendWebWatchFn)(void *context, DatafriendWebView *result);
/* Callback after initial evaluation and each changed commit. Callbacks may
 * add/remove watches and edit OTHER namespaces; no same-namespace edits/close or
 * recursive network pump. Watch owns its result; retain to outlive the watch. */
struct DatafriendWebWatch {
  uint64_t id;
  DatafriendWebView *result;
  DatafriendWebWatchFn callback;
  void *context;
};
DF_API DatafriendWebDatabase *datafriend_web_database_open_standalone(const DatafriendWebOptions *options, DatafriendWebBuffer *error);
/* Consumes unless still attached to a network or called from a callback. */
DF_API DatafriendWebStatus datafriend_web_database_close(DatafriendWebDatabase *ns, DatafriendWebBuffer *error);
DF_API DatafriendWebStatus datafriend_web_database_flush(DatafriendWebDatabase *ns);
DF_API size_t datafriend_web_database_watch_count(const DatafriendWebDatabase *ns);
DF_API const char *datafriend_web_database_error(const DatafriendWebDatabase *ns);
DF_API DatafriendWebStatus datafriend_web_get(DatafriendWebDatabase *ns, uint32_t entity, uint32_t attribute, DatafriendWebSlice *out);
DF_API bool datafriend_web_edit_set(DatafriendWebEdit *edit, uint32_t entity, uint32_t attribute, DatafriendWebValue value);
DF_API bool datafriend_web_edit_unset(DatafriendWebEdit *edit, uint32_t entity, uint32_t attribute);
DF_API bool datafriend_web_edit_retract(DatafriendWebEdit *edit, uint32_t entity, uint32_t attribute, DatafriendWebValue expected);
DF_API bool datafriend_web_edit_delete(DatafriendWebEdit *edit, uint32_t entity);
DF_API uint32_t datafriend_web_edit_create_entity(DatafriendWebEdit *edit, DatafriendWebDatabase *ns);
DF_API DatafriendWebStatus datafriend_web_edit_apply(DatafriendWebDatabase *ns, DatafriendWebEdit *edit);
DF_API void datafriend_web_edit_clear(DatafriendWebEdit *edit);
DF_API void datafriend_web_edit_free(DatafriendWebEdit *edit);
DF_API DatafriendWebWatch *datafriend_web_watch_query(DatafriendWebDatabase *ns, DatafriendWebQuerySpec query, DatafriendWebWatchFn callback,
                                void *context);
/* Required-field projection: matches when all requested fields exist. */
DF_API DatafriendWebWatch *datafriend_web_watch_entity(DatafriendWebDatabase *ns, uint32_t entity, const uint32_t *attributes,
                                 size_t count, DatafriendWebWatchFn callback, void *context);
DF_API void datafriend_web_watch_remove(DatafriendWebDatabase *ns, DatafriendWebWatch **watch);
/* Evaluates once, with no live subscription. Caller releases the result. */
DF_API DatafriendWebView *datafriend_web_query_once(DatafriendWebDatabase *ns, DatafriendWebQuerySpec query);
DF_API void datafriend_web_view_retain(DatafriendWebView *view);
DF_API void datafriend_web_view_release(DatafriendWebView *view);
DF_API DatafriendWebStatus datafriend_web_view_get(DatafriendWebView *view, uint32_t entity, uint32_t attribute, DatafriendWebSlice *out);
DF_API DatafriendWebStatus datafriend_web_value_int(DatafriendWebSlice encoded, int64_t *out);
DF_API DatafriendWebStatus datafriend_web_value_bool(DatafriendWebSlice encoded, bool *out);
DF_API DatafriendWebStatus datafriend_web_value_real(DatafriendWebSlice encoded, double *out);
DF_API DatafriendWebStatus datafriend_web_value_entity(DatafriendWebSlice encoded, uint32_t *out);
DF_API DatafriendWebStatus datafriend_web_value_bytes(DatafriendWebSlice encoded, DatafriendWebSlice *out);
DF_API DatafriendWebStatus datafriend_web_value_text(DatafriendWebSlice encoded, DatafriendWebSlice *out);
/* Borrowed reads expire at mutation/release. Keep scratch across enumerations;
 * returned ids are owned by this scratch, valid until its next use/free. */
typedef struct DatafriendWebEntities {
  uint32_t *data;
  size_t count, capacity;
  void *scratch;
  size_t scratch_capacity;
} DatafriendWebEntities;
DF_API DatafriendWebStatus datafriend_web_view_entities(DatafriendWebView *view, uint32_t order, uint32_t secondary,
                                  DatafriendWebEntities *out);
DF_API void datafriend_web_entities_free(DatafriendWebEntities *entities);
#ifdef __cplusplus
}
#endif
#endif
