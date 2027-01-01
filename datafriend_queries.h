#ifndef DATAFRIEND_QUERIES_H
#define DATAFRIEND_QUERIES_H
#include "datafriend_db.h"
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

typedef struct DatafriendQueries DatafriendQueries;
typedef struct DatafriendSavedQuery DatafriendSavedQuery;
typedef void (*DatafriendQueriesChanged)(void *context, unsigned id);

// Borrow the namespace and context. Serialize calls on the namespace's application
// thread. The optional callback may run during open, propagation or sync.
// Only mark results dirty there. Do not reenter or edit the namespace.
DF_API DatafriendQueries *datafriend_queries_open(DatafriendDatabase *ns, DatafriendQueriesChanged changed, void *context);
// Call after propagation and before reading results. Retry on failure.
DF_API bool datafriend_queries_sync(DatafriendQueries *queries);
// Fails without closing while explicit handles exist. On success clears *queries.
DF_API bool datafriend_queries_close(DatafriendQueries **queries);

// A declared "query" attribute subscribes automatically. Resolve a reference
// after sync. Returns zero for missing, passive or dangling references.
DF_API unsigned datafriend_queries_binding(DatafriendQueries *queries, unsigned entity, unsigned attribute);
// Borrow the current view of an already active query without acquiring a hold.
DF_API DatafriendView *datafriend_queries_view(DatafriendQueries *queries, unsigned id);

// Read-only inspection. Views, strings and clause IDs are borrowed until the
// next edit, sync, acquire, release or close. Indices are zero-based and
// unstable. Membership and binding revisions are per-instance change tokens.
typedef struct DatafriendQueryCatalog {
  DatafriendView *definitions;
  size_t active, live;
  uint64_t membership_revision, binding_revision;
} DatafriendQueryCatalog;
typedef struct DatafriendQueryInfo {
  const char *error;
  const unsigned *clauses;
  unsigned count, consumers;
  unsigned attributes[32];
  uint32_t projected;
} DatafriendQueryInfo;
DF_API void datafriend_queries_catalog(DatafriendQueries *queries, DatafriendQueryCatalog *out);
// Active includes held and referenced definitions with errors. Zero ends iteration.
DF_API unsigned datafriend_queries_active_at(DatafriendQueries *queries, size_t index);
DF_API bool datafriend_queries_inspect(DatafriendQueries *queries, unsigned id, DatafriendQueryInfo *out);
// Enumerate query-valued attributes with their descriptor ID and raw references.
DF_API DatafriendView *datafriend_queries_references_at(DatafriendQueries *queries, size_t index, unsigned *attribute,
                                         unsigned *descriptor);
// Execute a saved definition without installing watches. Release *out with
// datafriend_view_release on DF_OK. Missing or malformed definitions return DF_ABSENT.
DF_API DatafriendStatus datafriend_queries_once(DatafriendQueries *queries, unsigned id, DatafriendView **out);

// One release per successful acquire. Shared handles survive definition edits,
// deletion and repair. An absent definition cannot be newly acquired.
DF_API DatafriendSavedQuery *datafriend_queries_acquire(DatafriendQueries *queries, unsigned id);
DF_API void datafriend_saved_query_release(DatafriendSavedQuery **handle);
// Views and messages are borrowed. Re-read after propagation, sync or release.
// Invalid definitions have a NULL result and a diagnostic.
DF_API DatafriendView *datafriend_saved_query_result(const DatafriendSavedQuery *handle);
DF_API const char *datafriend_saved_query_error(const DatafriendSavedQuery *handle);
#ifdef __cplusplus
}
#endif
#endif
