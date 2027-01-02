# Filesystem notifications

Link `filesystem::watch` and include [filesystem_watch.h](../filesystem_watch.h).
The host registers a directory and optionally a single immediate child name.
Watching the parent keeps the notification alive when an editor replaces
the child's inode. Keep the parent directory in place for the lifetime of
the watch. Recreate the watch if the parent moves.

```c
FilesystemWatch *watch = filesystem_watch(directory, "main.c", signal_owner, context);
if (!watch) return false;
// The owner can sleep until signaled. Stop before freeing context.
filesystem_watch_stop(watch);
```

The callback runs on a worker queue or thread. Signal the owner loop using
a thread-safe event or pipe. Never stop a watch from its callback. Stopping
waits for in-flight callbacks. The host owns any already queued wakeups.

| Backend | Idle behavior |
| --- | --- |
| macOS FSEvents | A serial dispatch queue receives file events. |
| Linux inotify | A thread blocks on notification and shutdown descriptors. |
| Windows ReadDirectoryChangesW | A thread waits on completion and shutdown events. |

An event arms an 80 ms one-shot delay. Further events extend the delay.
There is no periodic scan. Notifications can be coalesced or duplicated,
and a queue overflow can cause a general wake. Reconcile current contents
when notified. Perform an initial read after registration to cover startup.
For the complete POSIX file workflow see [Collaboration](../collaboration/README.md).

A quiet interval is a heuristic for tools writing a file in stages. Prefer
an atomic rename or an explicit buffer save for a definite transaction boundary.
Only the low-level notification API has a Windows backend. The current
Datafriend file adapter uses POSIX file operations.
