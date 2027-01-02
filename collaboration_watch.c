#define _DARWIN_C_SOURCE
#define _XOPEN_SOURCE 700
#include "collaboration_watch.h"
#include "collaboration_internal.h"
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

struct CollaborationWatch {
  Collaboration *doc;
  FilesystemWatch *disk;
  DatafriendWatch *tail;
  FilesystemNotify notify;
  void *context;
  pthread_mutex_t lock;
  bool local, remote, syncing;
  char path[PATH_MAX];
};
static void collaboration_watch_signal(CollaborationWatch *w, bool local) {
  pthread_mutex_lock(&w->lock);
  bool wake = !w->local && !w->remote;
  if (local)
    w->local = true;
  else
    w->remote = true;
  pthread_mutex_unlock(&w->lock);
  if (wake) w->notify(w->context);
}
static void collaboration_watch_disk(void *context) { collaboration_watch_signal(context, true); }
static void collaboration_watch_tail(void *context, DatafriendView *view) {
  (void)view;
  CollaborationWatch *w = context;
  // Ignore the synchronous initial callback. Startup reconciles both sides.
  if (w->tail && !w->syncing) collaboration_watch_signal(w, false);
}

CollaborationWatch *collaboration_watch(Collaboration *doc, const char *path, FilesystemNotify notify,
                                        void *context) {
  uint32_t root = collaboration_root(doc);
  if (!root || !path || !notify) return NULL;
  CollaborationWatch *w = calloc(1, sizeof(*w));
  if (!w) return NULL;
  if (pthread_mutex_init(&w->lock, NULL)) {
    free(w);
    return NULL;
  }
  w->doc = doc;
  w->notify = notify;
  w->context = context;
  if (collaboration_files_bound(doc, path, w->path) != COLLABORATION_OK) goto fail;
  char dir[PATH_MAX];
  strcpy(dir, w->path);
  char *name = strrchr(dir, '/');
  if (!name) goto fail;
  *name++ = 0;
  uint32_t attr = COLLABORATION_TAIL;
  w->tail = datafriend_watch_entity(collaboration_database(doc), root, &attr, 1,
                                    (DatafriendClosure){collaboration_watch_tail, w});
  if (!w->tail) goto fail;
  w->disk = filesystem_watch(*dir ? dir : "/", name, collaboration_watch_disk, w);
  if (!w->disk) goto fail;
  collaboration_watch_signal(w, true);
  return w;
fail:
  collaboration_watch_stop(w);
  return NULL;
}

CollaborationResult collaboration_watch_sync(CollaborationWatch *w, char **preview) {
  if (preview) *preview = NULL;
  if (!w) return COLLABORATION_INVALID;
  pthread_mutex_lock(&w->lock);
  bool local = w->local, remote = w->remote;
  w->local = w->remote = false;
  pthread_mutex_unlock(&w->lock);
  if (!local && !remote) return COLLABORATION_OK;
  CollaborationResult current = collaboration_catch_up(w->doc);
  if (current != COLLABORATION_OK) return current;
  // A remote wake alone must never publish a half-written local buffer.
  if (local) {
    w->syncing = true;
    CollaborationResult result = collaboration_files_save(w->doc, w->path, preview);
    w->syncing = false;
    if (result != COLLABORATION_OK) return result;
  }
  return collaboration_files_refresh(w->doc, w->path);
}

void collaboration_watch_stop(CollaborationWatch *w) {
  if (!w) return;
  filesystem_watch_stop(w->disk);
  if (w->tail) datafriend_watch_remove(collaboration_database(w->doc), &w->tail);
  pthread_mutex_destroy(&w->lock);
  free(w);
}
