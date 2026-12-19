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
/* Nonblocking. Run on the database thread. Returns the number of live peers. */
DF_API size_t df_host_pump(df_database *);
DF_API df_store *df_store_connect(int fd, const char *name, df_buffer *error);
/* Open another existing namespace over the same connection. Close each
 * connected handle with df_store_close. One open handle per name. */
DF_API df_store *df_store_sibling(df_store *, const char *name, df_buffer *error);
/* Packed NUL-terminated names, including unopened namespaces. Free
 * names->data with df_free. Works on hosted and connected stores. */
DF_API df_status df_store_namespaces(df_store *, df_buffer *names);
/* Blocking round trip. Apply pending host changes and run callbacks. An
 * edit also does this before returning. Reads of existing views are local. */
DF_API df_status df_store_poll(df_store *);
#ifdef __cplusplus
}
#endif
#endif
