#ifndef COLLABORATION_WATCH_H
#define COLLABORATION_WATCH_H
#include "collaboration_files.h"
#include "filesystem_watch.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct CollaborationWatch CollaborationWatch;
// Borrow an existing file binding and its document. Notify can run on a
// worker or in a Datafriend callback. Only enqueue an owner-thread wake.
// A first wake requests reconciliation of any offline changes.
CollaborationWatch *collaboration_watch(Collaboration *doc, const char *path, FilesystemNotify notify,
                                        void *context);
// Call after a wake, outside Datafriend callbacks. Caller frees any preview.
// No idle calls or timer are needed. Repeated wakes are harmless.
CollaborationResult collaboration_watch_sync(CollaborationWatch *watch, char **preview);
void collaboration_watch_stop(CollaborationWatch *watch);

#ifdef __cplusplus
}
#endif
#endif
