#ifndef DATAFRIEND_IPC_H
#define DATAFRIEND_IPC_H
#include "datafriend_db.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Enable immediately after datafriend_storage_open. Zero selects a 64 MiB shared arena.
 * An attached process may read the ENTIRE storage environment including private facts.
 * writable grants edits to just that database, or NULL for read-only.
 * Attach one end of a connected Unix stream socket before connecting the
 * worker on the other end. Both functions consume their fd even on failure. */
DF_API DatafriendStatus datafriend_host_enable(DatafriendStorage *, size_t bytes, DatafriendBuffer *error);
DF_API DatafriendStatus datafriend_host_attach(DatafriendStorage *, int fd, DatafriendDatabase *writable, DatafriendBuffer *error);
/* Restricted peers never receive a mapping of the arena. Check the database
 * on each operation, including requests on an already open database. Only the
 * host supplies context and keeps it alive through disconnect. Deny by default.
 * Write implies read. Previously delivered bytes cannot be revoked. */
typedef enum { DF_ACCESS_NONE, DF_ACCESS_READ, DF_ACCESS_WRITE } DatafriendAccess;
typedef DatafriendAccess (*DatafriendAuthorizeFn)(void *context, const char *name, size_t length);
DF_API DatafriendStatus datafriend_host_attach_restricted(DatafriendStorage *, int fd, DatafriendAuthorizeFn, void *context,
                                           DatafriendBuffer *error);
/* Snapshot the current read/write interests on the database thread.
 * Returns -1 on invalid input or insufficient space. Refresh after each pump. */
struct pollfd;
DF_API int datafriend_host_descriptors(DatafriendStorage *, struct pollfd *fds, int space);
/* Nonblocking. Run on the database thread. Returns the number of live peers. */
DF_API size_t datafriend_host_pump(DatafriendStorage *);
DF_API DatafriendDatabase *datafriend_database_connect(int fd, const char *name, DatafriendBuffer *error);
/* Open another existing database over the same connection. Close each
 * connected handle with datafriend_database_close. One open handle per name. */
DF_API DatafriendDatabase *datafriend_database_sibling(DatafriendDatabase *, const char *name, DatafriendBuffer *error);
/* Packed NUL-terminated names, including unopened databases. Free
 * names->data with datafriend_free. Works on hosted and connected databases. */
DF_API DatafriendStatus datafriend_databases_list(DatafriendDatabase *, DatafriendBuffer *names);
/* Run one query independently in each readable database. The anchor must
 * stay readable. Options may be zero. include is a pure name filter. changed
 * runs once initially, then once per poll with changes (including removals).
 * Don't pump or remove this group from a callback during its poll. */
typedef struct DatafriendDatabaseWatch DatafriendDatabaseWatch;
typedef struct DatafriendDatabaseOptions {
  bool (*include)(void *context, const char *name);
  void (*changed)(void *context, DatafriendDatabaseWatch *watch);
  void *context;
} DatafriendDatabaseOptions;
DF_API DatafriendDatabaseWatch *datafriend_watch_databases(DatafriendDatabase *anchor, DatafriendQuerySpec query,
                                                DatafriendDatabaseOptions options);
/* Reconcile names and permissions, polling connected databases. On error the
 * group exposes no results until a successful poll. No cross-database snapshot. */
DF_API DatafriendStatus datafriend_databases_poll(DatafriendDatabaseWatch *watch);
/* Start cursor at zero. Returns nonempty live views in database name order.
 * Use datafriend_view_database for origin. Borrowed until next poll or removal. */
DF_API DatafriendView *datafriend_databases_next(DatafriendDatabaseWatch *watch, size_t *cursor);
/* Remove before closing participating databases or their storage. */
DF_API void datafriend_databases_remove(DatafriendDatabaseWatch **watch);
/* Blocking round trip. Apply pending host changes and run callbacks. An
 * edit also does this before returning. Reads of existing views are local. */
DF_API DatafriendStatus datafriend_database_poll(DatafriendDatabase *);
#ifdef __cplusplus
}
#endif
#endif
