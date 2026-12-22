#ifndef DATAFRIEND_QUERIES_H
#define DATAFRIEND_QUERIES_H
#include "db.h"
#ifdef __cplusplus
extern "C" {
#endif

// Saved definitions and their field descriptors are ordinary local facts.
#define DF_SAVED_FIELD_CODE (DF_LOCAL | 1100u)
#define DF_SAVED_FIELD_TYPE (DF_LOCAL | 1101u)
#define DF_SAVED_QUERY_SIZE (DF_LOCAL | 1102u)
#define DF_SAVED_CLAUSE_QUERY (DF_LOCAL | 1103u)
#define DF_SAVED_CLAUSE_INDEX (DF_LOCAL | 1104u)
#define DF_SAVED_SUBJECT_VAR (DF_LOCAL | 1105u)
#define DF_SAVED_CLAUSE_FIELD (DF_LOCAL | 1106u)
#define DF_SAVED_VALUE_VAR (DF_LOCAL | 1107u)
#define DF_SAVED_LITERAL (DF_LOCAL | 1108u)
#define DF_SAVED_PROJECTED (DF_LOCAL | 1109u)
#define DF_SAVED_FIELD_TITLE (DF_LOCAL | 2u)

typedef struct df_queries df_queries;
typedef struct df_saved_query df_saved_query;
typedef void (*df_queries_changed)(void *context, unsigned id);

// Borrow the store and context. Serialize calls on the store's application
// thread. The optional callback may run during open, propagation or sync.
// Only mark results dirty there. Do not reenter or edit the store.
DF_API df_queries *df_queries_open(df_store *store, df_queries_changed changed, void *context);
// Call after propagation and before reading results. Retry on failure.
DF_API bool df_queries_sync(df_queries *queries);
// Fails without closing while explicit handles exist. On success clears *queries.
DF_API bool df_queries_close(df_queries **queries);

// A declared "query" attribute subscribes automatically. Resolve a reference
// after sync. Returns zero for missing, passive or dangling references.
DF_API unsigned df_queries_binding(df_queries *queries, unsigned entity, unsigned attribute);
// Borrow the current view of an already active query without acquiring a hold.
DF_API df_view *df_queries_view(df_queries *queries, unsigned id);

// Read-only inspection. Views, strings and clause IDs are borrowed until the
// next edit, sync, acquire, release or close. Indices are zero-based and
// unstable. Membership and binding revisions are per-instance change tokens.
typedef struct df_query_catalog {
  df_view *definitions;
  size_t active, live;
  uint64_t membership_revision, binding_revision;
} df_query_catalog;
typedef struct df_query_info {
  const char *error;
  const unsigned *clauses;
  unsigned count, consumers;
  unsigned attributes[32];
  uint32_t projected;
} df_query_info;
DF_API void df_queries_catalog(df_queries *queries, df_query_catalog *out);
// Active includes held and referenced definitions with errors. Zero ends iteration.
DF_API unsigned df_queries_active_at(df_queries *queries, size_t index);
DF_API bool df_queries_inspect(df_queries *queries, unsigned id, df_query_info *out);
// Enumerate query-valued attributes with their descriptor ID and raw references.
DF_API df_view *df_queries_references_at(df_queries *queries, size_t index, unsigned *attribute,
                                         unsigned *descriptor);
// Execute a saved definition without installing watches. Release *out with
// df_view_release on DF_OK. Missing or malformed definitions return DF_ABSENT.
DF_API df_status df_queries_once(df_queries *queries, unsigned id, df_view **out);

// One release per successful acquire. Shared handles survive definition edits,
// deletion and repair. An absent definition cannot be newly acquired.
DF_API df_saved_query *df_queries_acquire(df_queries *queries, unsigned id);
DF_API void df_saved_query_release(df_saved_query **handle);
// Views and messages are borrowed. Re-read after propagation, sync or release.
// Invalid definitions have a NULL result and a diagnostic.
DF_API df_view *df_saved_query_result(const df_saved_query *handle);
DF_API const char *df_saved_query_error(const df_saved_query *handle);
#ifdef __cplusplus
}
#endif
#endif
