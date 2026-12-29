#ifndef DF_IPC_H
#define DF_IPC_H
#include "db.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Enable immediately after database_open. Zero selects a 64 MiB shared arena.
 * An attached process may read the ENTIRE database including private facts.
 * writable grants edits to just that namespace, or NULL for read-only.
 * Attach one end of a connected Unix stream socket before connecting the
 * worker on the other end. Both functions consume their fd even on failure. */
DF_API df_status df_host_enable(df_database *, size_t bytes, df_buffer *error);
DF_API df_status df_host_attach(df_database *, int fd, df_store *writable, df_buffer *error);
/* Restricted peers never receive a mapping of the arena. Check the namespace
 * on each operation, including requests on an already open store. Only the
 * host supplies context and keeps it alive through disconnect. Deny by default.
 * Write implies read. Previously delivered bytes cannot be revoked. */
typedef enum { DF_ACCESS_NONE, DF_ACCESS_READ, DF_ACCESS_WRITE } df_access;
typedef df_access (*df_authorize_fn)(void *context, const char *name, size_t length);
DF_API df_status df_host_attach_restricted(df_database *, int fd, df_authorize_fn, void *context,
                                           df_buffer *error);
/* Snapshot the current read/write interests on the database thread.
 * Returns -1 on invalid input or insufficient space. Refresh after each pump. */
struct pollfd;
DF_API int df_host_descriptors(df_database *, struct pollfd *fds, int space);
/* Nonblocking. Run on the database thread. Returns the number of live peers. */
DF_API size_t df_host_pump(df_database *);
DF_API df_store *df_store_connect(int fd, const char *name, df_buffer *error);
/* Open another existing namespace over the same connection. Close each
 * connected handle with df_store_close. One open handle per name. */
DF_API df_store *df_store_sibling(df_store *, const char *name, df_buffer *error);
/* Packed NUL-terminated names, including unopened namespaces. Free
 * names->data with df_free. Works on hosted and connected stores. */
DF_API df_status df_store_namespaces(df_store *, df_buffer *names);
/* Run one query independently in each readable namespace. The anchor must
 * stay readable. Options may be zero. include is a pure name filter. changed
 * runs once initially, then once per poll with changes (including removals).
 * Don't pump or remove this group from a callback during its poll. */
typedef struct df_namespace_watch df_namespace_watch;
typedef struct df_namespace_options {
  bool (*include)(void *context, const char *name);
  void (*changed)(void *context, df_namespace_watch *watch);
  void *context;
} df_namespace_options;
DF_API df_namespace_watch *df_watch_namespaces(df_store *anchor, df_query_spec query,
                                                df_namespace_options options);
/* Reconcile names and permissions, polling connected stores. On error the
 * group exposes no results until a successful poll. No cross-store snapshot. */
DF_API df_status df_namespaces_poll(df_namespace_watch *watch);
/* Start cursor at zero. Returns nonempty live views in namespace name order.
 * Use df_view_namespace for origin. Borrowed until next poll or removal. */
DF_API df_view *df_namespaces_next(df_namespace_watch *watch, size_t *cursor);
/* Remove before closing participating stores or their database. */
DF_API void df_namespaces_remove(df_namespace_watch **watch);
/* Blocking round trip. Apply pending host changes and run callbacks. An
 * edit also does this before returning. Reads of existing views are local. */
DF_API df_status df_store_poll(df_store *);
#ifdef __cplusplus
}
#endif
#endif
