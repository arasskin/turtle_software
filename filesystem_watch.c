#if defined(__linux__)
#define _GNU_SOURCE
#endif
#include "filesystem_watch.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

enum { FILESYSTEM_QUIET_MS = 80 };
static bool filesystem_valid(const char *dir, const char *name, FilesystemNotify notify) {
  return dir && *dir && notify &&
         (!name || (*name && !strchr(name, '/') && strcmp(name, ".") && strcmp(name, "..")));
}

#if defined(__APPLE__)
#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#include <limits.h>

struct FilesystemWatch {
  dispatch_queue_t queue;
  dispatch_source_t timer;
  FSEventStreamRef stream;
  FilesystemNotify notify;
  void *context;
  char dir[PATH_MAX];
  char *name;
};
static void filesystem_fire(void *context) {
  FilesystemWatch *w = context;
  w->notify(w->context);
}
static void filesystem_events(ConstFSEventStreamRef stream, void *context, size_t count, void *paths,
                              const FSEventStreamEventFlags *flags, const FSEventStreamEventId *ids) {
  (void)stream;
  (void)ids;
  FilesystemWatch *w = context;
  size_t n = strlen(w->dir);
  for (size_t i = 0; i < count; i++) {
    const char *path = ((char **)paths)[i];
    if (!(flags[i] & (kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagRootChanged))) {
      if (strncmp(path, w->dir, n) || (n > 1 && path[n] != '/')) continue;
      const char *child = path + n + (n > 1);
      if (strchr(child, '/') || (w->name && strcmp(child, w->name))) continue;
    }
    dispatch_source_set_timer(w->timer,
                              dispatch_time(DISPATCH_TIME_NOW, FILESYSTEM_QUIET_MS * NSEC_PER_MSEC),
                              DISPATCH_TIME_FOREVER, 0);
    break;
  }
}
static void filesystem_barrier(void *unused) { (void)unused; }
void filesystem_watch_stop(FilesystemWatch *w) {
  if (!w) return;
  if (w->stream) {
    FSEventStreamStop(w->stream);
    FSEventStreamInvalidate(w->stream);
    FSEventStreamRelease(w->stream);
  }
  if (w->timer) {
    dispatch_source_cancel(w->timer);
    dispatch_sync_f(w->queue, NULL, filesystem_barrier);
    dispatch_release(w->timer);
  }
  if (w->queue) dispatch_release(w->queue);
  free(w->name);
  free(w);
}
FilesystemWatch *filesystem_watch(const char *dir, const char *name, FilesystemNotify notify,
                                  void *context) {
  if (!filesystem_valid(dir, name, notify)) return NULL;
  FilesystemWatch *w = calloc(1, sizeof(*w));
  if (!w) return NULL;
  w->notify = notify;
  w->context = context;
  struct stat st;
  if (!realpath(dir, w->dir) || stat(w->dir, &st) || !S_ISDIR(st.st_mode)) goto fail;
  if (name && !(w->name = strdup(name))) goto fail;
  w->queue = dispatch_queue_create("turtle.filesystem", DISPATCH_QUEUE_SERIAL);
  if (!w->queue) goto fail;
  w->timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, w->queue);
  if (!w->timer) goto fail;
  dispatch_set_context(w->timer, w);
  dispatch_source_set_event_handler_f(w->timer, filesystem_fire);
  dispatch_resume(w->timer);
  CFStringRef path = CFStringCreateWithFileSystemRepresentation(NULL, w->dir);
  if (!path) goto fail;
  const void *entry = path;
  CFArrayRef dirs = CFArrayCreate(NULL, &entry, 1, &kCFTypeArrayCallBacks);
  CFRelease(path);
  if (!dirs) goto fail;
  FSEventStreamContext info = {.info = w};
  FSEventStreamRef stream =
      FSEventStreamCreate(NULL, filesystem_events, &info, dirs, kFSEventStreamEventIdSinceNow, 0.025,
                          kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagWatchRoot |
                              kFSEventStreamCreateFlagNoDefer);
  CFRelease(dirs);
  if (!stream) goto fail;
  FSEventStreamSetDispatchQueue(stream, w->queue);
  if (!FSEventStreamStart(stream)) {
    FSEventStreamInvalidate(stream);
    FSEventStreamRelease(stream);
    goto fail;
  }
  w->stream = stream;
  return w;
fail:
  filesystem_watch_stop(w);
  return NULL;
}

#elif defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/inotify.h>
#include <time.h>
#include <unistd.h>

struct FilesystemWatch {
  int events, stop[2];
  pthread_t thread;
  FilesystemNotify notify;
  void *context;
  char name[];
};
static int64_t filesystem_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void *filesystem_worker(void *context) {
  FilesystemWatch *w = context;
  struct pollfd fds[] = {{w->stop[0], POLLIN, 0}, {w->events, POLLIN, 0}};
  int64_t deadline = 0;
  for (;;) {
    int64_t remaining = deadline - filesystem_ms();
    if (deadline && remaining <= 0) {
      deadline = 0;
      w->notify(w->context);
      continue;
    }
    // Block indefinitely while idle. A timeout is armed only after a write.
    int result = poll(fds, 2, deadline ? (int)remaining : -1);
    if (result < 0 && errno == EINTR) continue;
    if (result < 0 || fds[0].revents) break;
    if (!result) continue;
    union {
      struct inotify_event align;
      char bytes[16384];
    } data;
    ssize_t n = read(w->events, data.bytes, sizeof(data.bytes));
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
    if (n <= 0) break;
    for (size_t off = 0; off < (size_t)n;) {
      const struct inotify_event *e = (const void *)(data.bytes + off);
      if (!e->len || !*w->name || !strcmp(e->name, w->name))
        deadline = filesystem_ms() + FILESYSTEM_QUIET_MS;
      off += sizeof(*e) + e->len;
    }
  }
  return NULL;
}
FilesystemWatch *filesystem_watch(const char *dir, const char *name, FilesystemNotify notify,
                                  void *context) {
  if (!filesystem_valid(dir, name, notify)) return NULL;
  FilesystemWatch *w = calloc(1, sizeof(*w) + (name ? strlen(name) : 0) + 1);
  if (!w) return NULL;
  w->notify = notify;
  w->context = context;
  if (name) strcpy(w->name, name);
  w->events = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
  if (w->events < 0) goto fail;
  if (inotify_add_watch(w->events, dir,
                        IN_ONLYDIR | IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE |
                            IN_DELETE_SELF | IN_MOVE_SELF) < 0 ||
      pipe2(w->stop, O_CLOEXEC))
    goto fail;
  if (pthread_create(&w->thread, NULL, filesystem_worker, w)) {
    close(w->stop[0]);
    close(w->stop[1]);
    goto fail;
  }
  return w;
fail:
  if (w->events >= 0) close(w->events);
  free(w);
  return NULL;
}
void filesystem_watch_stop(FilesystemWatch *w) {
  if (!w) return;
  close(w->stop[1]);
  pthread_join(w->thread, NULL);
  close(w->stop[0]);
  close(w->events);
  free(w);
}

#elif defined(_WIN32)
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#define WIN32_LEAN_AND_MEAN
#include <wchar.h>
#include <windows.h>

struct FilesystemWatch {
  HANDLE dir, stop, changed, thread;
  OVERLAPPED request;
  bool pending;
  DWORD buffer[4096];
  FilesystemNotify notify;
  void *context;
  wchar_t *name;
  int length;
};
static wchar_t *filesystem_wide(const char *text) {
  int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
  if (n <= 0) return NULL;
  wchar_t *wide = calloc((size_t)n, sizeof(*wide));
  if (wide && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, wide, n)) {
    free(wide);
    return NULL;
  }
  return wide;
}
static bool filesystem_arm(FilesystemWatch *w) {
  w->request = (OVERLAPPED){.hEvent = w->changed};
  ResetEvent(w->changed);
  w->pending = ReadDirectoryChangesW(w->dir, w->buffer, sizeof(w->buffer), FALSE,
                                     FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                         FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE,
                                     NULL, &w->request, NULL) != 0;
  return w->pending;
}
static bool filesystem_match(FilesystemWatch *w, DWORD size) {
  // A zero-sized completion indicates overflow. Reconcile all bindings.
  if (!size || !w->name) return true;
  for (DWORD pos = 0; pos < size;) {
    const FILE_NOTIFY_INFORMATION *entry = (const void *)((BYTE *)w->buffer + pos);
    int length = (int)(entry->FileNameLength / sizeof(wchar_t));
    if (length == w->length &&
        CompareStringOrdinal(w->name, w->length, entry->FileName, length, TRUE) == CSTR_EQUAL)
      return true;
    if (!entry->NextEntryOffset) break;
    pos += entry->NextEntryOffset;
  }
  return false;
}
static DWORD WINAPI filesystem_worker(void *context) {
  FilesystemWatch *w = context;
  HANDLE events[] = {w->stop, w->changed};
  ULONGLONG deadline = 0;
  for (;;) {
    ULONGLONG now = GetTickCount64();
    if (deadline && now >= deadline) {
      w->notify(w->context);
      deadline = 0;
    }
    DWORD result =
        WaitForMultipleObjects(2, events, FALSE, deadline ? (DWORD)(deadline - now) : INFINITE);
    if (result == WAIT_TIMEOUT) continue;
    if (result != WAIT_OBJECT_0 + 1) break;
    w->pending = false;
    DWORD size = 0;
    if (!GetOverlappedResult(w->dir, &w->request, &size, FALSE) &&
        GetLastError() != ERROR_NOTIFY_ENUM_DIR) {
      w->notify(w->context);
      break;
    }
    if (filesystem_match(w, size)) deadline = GetTickCount64() + FILESYSTEM_QUIET_MS;
    if (!filesystem_arm(w)) {
      w->notify(w->context);
      break;
    }
  }
  return 0;
}
void filesystem_watch_stop(FilesystemWatch *w) {
  if (!w) return;
  if (w->thread) {
    SetEvent(w->stop);
    WaitForSingleObject(w->thread, INFINITE);
    CloseHandle(w->thread);
  }
  if (w->dir != INVALID_HANDLE_VALUE) {
    if (w->pending) {
      DWORD size;
      CancelIoEx(w->dir, &w->request);
      GetOverlappedResult(w->dir, &w->request, &size, TRUE);
    }
    CloseHandle(w->dir);
  }
  if (w->stop) CloseHandle(w->stop);
  if (w->changed) CloseHandle(w->changed);
  free(w->name);
  free(w);
}
FilesystemWatch *filesystem_watch(const char *dir, const char *name, FilesystemNotify notify,
                                  void *context) {
  if (!filesystem_valid(dir, name, notify) || (name && strchr(name, '\\'))) return NULL;
  wchar_t *path = filesystem_wide(dir);
  if (!path) return NULL;
  FilesystemWatch *w = calloc(1, sizeof(*w));
  if (!w) {
    free(path);
    return NULL;
  }
  w->notify = notify;
  w->context = context;
  w->dir = CreateFileW(path, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
  free(path);
  if (w->dir == INVALID_HANDLE_VALUE) goto fail;
  if (name) {
    w->name = filesystem_wide(name);
    if (!w->name) goto fail;
    w->length = (int)wcslen(w->name);
  }
  w->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
  w->changed = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (!w->stop || !w->changed || !filesystem_arm(w)) goto fail;
  w->thread = CreateThread(NULL, 0, filesystem_worker, w, 0, NULL);
  if (w->thread) return w;
fail:
  filesystem_watch_stop(w);
  return NULL;
}
#else
#error Unsupported native filesystem notification backend
#endif
