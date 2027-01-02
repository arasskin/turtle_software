#ifndef FILESYSTEM_WATCH_H
#define FILESYSTEM_WATCH_H
#ifdef __cplusplus
extern "C" {
#endif

typedef struct FilesystemWatch FilesystemWatch;
typedef void (*FilesystemNotify)(void *context);

// Watch a directory, optionally restricting notifications to one immediate
// child. Events are hints to reconcile current contents, including after a
// rename or queue overflow. A short one-shot delay coalesces bursts.
// Notify runs off-thread. Only signal the owner loop. Stop on the owner
// thread and keep context alive until stop returns.
FilesystemWatch *filesystem_watch(const char *directory, const char *name, FilesystemNotify notify,
                                  void *context);
void filesystem_watch_stop(FilesystemWatch *watch);

#ifdef __cplusplus
}
#endif
#endif
