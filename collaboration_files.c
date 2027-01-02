#define _DARWIN_C_SOURCE
#define _XOPEN_SOURCE 700
#include "collaboration_files.h"
#include "collaboration_internal.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct CollaborationFile {
  int dir;
  char path[PATH_MAX];
  const char *name;
  uint32_t id;
  char *disk, *base;
  struct stat st;
} CollaborationFile;

static void collaboration_files_close(CollaborationFile *file) {
  if (file->dir >= 0) close(file->dir);
  free(file->base);
  free(file->disk);
}

// Canonicalize the parent only. Editors often replace the final inode.
static CollaborationResult collaboration_files_locate(DatafriendDatabase *db, uint32_t root,
                                                      const char *path, CollaborationFile *file) {
  if (!db || !path || !*path || strlen(path) >= PATH_MAX) return COLLABORATION_INVALID;
  char parent[PATH_MAX], resolved[PATH_MAX];
  strcpy(parent, path);
  char *slash = strrchr(parent, '/');
  const char *name = slash ? path + (slash - parent) + 1 : path;
  if (!*name || !strcmp(name, ".") || !strcmp(name, "..")) return COLLABORATION_INVALID;
  if (slash) *slash = 0;
  if (!realpath(slash ? (*parent ? parent : "/") : ".", resolved)) return COLLABORATION_IO;
  int n = snprintf(file->path, sizeof(file->path), "%s%s%s", resolved, !strcmp(resolved, "/") ? "" : "/",
                   name);
  if (n < 0 || (size_t)n >= sizeof(file->path)) return COLLABORATION_INVALID;
  file->name = strrchr(file->path, '/') + 1;
  file->dir = open(resolved, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (file->dir < 0) return COLLABORATION_IO;
  DatafriendMatch m = {datafriend_var(0), COLLABORATION_FILE_PATH, datafriend_string_z(file->path),
                       true};
  DatafriendView *v = datafriend_query_once(db, (DatafriendQuerySpec){&m, 1, false});
  if (!v) return COLLABORATION_STORAGE;
  size_t count = datafriend_view_size(v);
  uint64_t key = 0;
  if (count == 1) datafriend_view_at(v, 0, &key);
  datafriend_view_release(v);
  if (!root) return count ? COLLABORATION_DIRTY : COLLABORATION_OK;
  if (!count) return COLLABORATION_MISSING;
  file->id = (uint32_t)(key >> 32);
  if (count != 1 || !file->id || collaboration_ref(db, file->id, COLLABORATION_FILE_DOCUMENT) != root)
    return COLLABORATION_INVALID;
  DatafriendValue value;
  if (datafriend_get_fresh(db, file->id, COLLABORATION_FILE_BASE, &value) != DF_OK ||
      !datafriend_text_without_nul(value))
    return COLLABORATION_STORAGE;
  size_t size = datafriend_size(value);
  file->base = malloc(size + 1);
  if (!file->base || datafriend_read(value, 0, file->base, size) != DF_OK) return COLLABORATION_STORAGE;
  file->base[size] = 0;
  return fugue_valid_text(file->base) ? COLLABORATION_OK : COLLABORATION_INVALID_LOG;
}

CollaborationResult collaboration_files_bound(Collaboration *doc, const char *path, char *canonical) {
  CollaborationFile file = {.dir = -1};
  uint32_t root = collaboration_root(doc);
  if (!root) return COLLABORATION_STALE;
  CollaborationResult result =
      collaboration_files_locate(collaboration_database(doc), root, path, &file);
  if (result == COLLABORATION_OK) strcpy(canonical, file.path);
  collaboration_files_close(&file);
  return result;
}

static bool collaboration_files_same(const struct stat *a, const struct stat *b) {
  return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_size == b->st_size &&
#ifdef __APPLE__
         a->st_mtimespec.tv_sec == b->st_mtimespec.tv_sec &&
         a->st_mtimespec.tv_nsec == b->st_mtimespec.tv_nsec;
#else
         a->st_mtim.tv_sec == b->st_mtim.tv_sec && a->st_mtim.tv_nsec == b->st_mtim.tv_nsec;
#endif
}

static CollaborationResult collaboration_files_read(CollaborationFile *file) {
  int fd = openat(file->dir, file->name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) return errno == ENOENT ? COLLABORATION_MISSING : COLLABORATION_IO;
  CollaborationResult status = COLLABORATION_IO;
  struct stat st;
  if (fstat(fd, &file->st) || !S_ISREG(file->st.st_mode) || file->st.st_size < 0 ||
      file->st.st_size > DF_LOCAL_VALUE_MAX - 5)
    goto done;
  size_t n = (size_t)file->st.st_size;
  file->disk = malloc(n + 1);
  if (!file->disk) goto done;
  for (size_t off = 0; off < n;) {
    ssize_t got = read(fd, file->disk + off, n - off);
    if (got < 0 && errno == EINTR) continue;
    if (got <= 0) goto done;
    off += (size_t)got;
  }
  file->disk[n] = 0;
  if (fstat(fd, &st) || !collaboration_files_same(&file->st, &st) ||
      fstatat(file->dir, file->name, &st, AT_SYMLINK_NOFOLLOW) ||
      !collaboration_files_same(&file->st, &st)) {
    status = COLLABORATION_DIRTY;
    goto done;
  }
  status = memchr(file->disk, 0, n) || !fugue_valid_text(file->disk) || collaboration_markers(file->disk)
               ? COLLABORATION_INVALID
               : COLLABORATION_OK;
done:
  close(fd);
  return status;
}

static bool collaboration_files_bind(DatafriendDatabase *db, DatafriendEdit *edit, uint32_t root,
                                     void *context) {
  CollaborationFile *file = context;
  file->id = datafriend_edit_create_entity(edit, db);
  return file->id &&
         datafriend_set(edit, file->id, COLLABORATION_FILE_PATH, datafriend_string_z(file->path)) &&
         datafriend_set(edit, file->id, COLLABORATION_FILE_DOCUMENT, datafriend_entity(root)) &&
         datafriend_set(edit, file->id, COLLABORATION_FILE_BASE, datafriend_string_z(file->disk));
}

Collaboration *collaboration_files_track(DatafriendDatabase *db, const char *name, uint64_t actor,
                                         const char *generation, const char *path) {
  CollaborationFile file = {.dir = -1};
  Collaboration *doc = NULL;
  if (collaboration_files_locate(db, 0, path, &file) == COLLABORATION_OK &&
      collaboration_files_read(&file) == COLLABORATION_OK)
    doc = collaboration_create_with(db, name, actor, generation, file.disk, collaboration_files_bind,
                                    &file);
  collaboration_files_close(&file);
  return doc;
}

// Prepare a complete sibling before installation. linkat gives checkout
// exclusive creation. Refresh checks the original again just before rename.
static CollaborationResult collaboration_files_write(CollaborationFile *file, const char *text,
                                                     bool refresh) {
  if (strlen(text) > DF_LOCAL_VALUE_MAX - 5 || collaboration_markers(text)) return COLLABORATION_INVALID;
  char temp[80];
  int fd = -1;
  for (unsigned i = 0; i < 128; i++) {
    snprintf(temp, sizeof(temp), ".collaboration-%ld-%u", (long)getpid(), i);
    if (!strcmp(temp, file->name)) continue;
    fd = openat(file->dir, temp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd >= 0) break;
    if (errno != EEXIST) return COLLABORATION_IO;
  }
  if (fd < 0) return COLLABORATION_IO;
  CollaborationResult result = COLLABORATION_IO;
  size_t n = strlen(text);
  while (n) {
    ssize_t wrote = write(fd, text, n);
    if (wrote < 0 && errno == EINTR) continue;
    if (wrote <= 0) goto done;
    text += wrote;
    n -= (size_t)wrote;
  }
  if ((refresh && fchmod(fd, file->st.st_mode & 0777)) || fsync(fd)) goto done;
  int rc = close(fd);
  fd = -1;
  if (rc) goto done;
  if (refresh) {
    struct stat st;
    if (fstatat(file->dir, file->name, &st, AT_SYMLINK_NOFOLLOW) ||
        !collaboration_files_same(&file->st, &st)) {
      result = COLLABORATION_DIRTY;
      goto done;
    }
    if (!renameat(file->dir, temp, file->dir, file->name)) return COLLABORATION_OK;
  } else if (!linkat(file->dir, temp, file->dir, file->name, 0))
    result = COLLABORATION_OK;
  else if (errno == EEXIST)
    result = COLLABORATION_DIRTY;
done:
  if (fd >= 0) close(fd);
  unlinkat(file->dir, temp, 0);
  return result;
}

static CollaborationResult collaboration_files_link(Collaboration *d, const char *path, bool attach) {
  uint32_t root = collaboration_root(d);
  if (!root) return COLLABORATION_STALE;
  DatafriendDatabase *db = collaboration_database(d);
  CollaborationFile file = {.dir = -1};
  DatafriendEdit edit = {0};
  CollaborationResult status = collaboration_files_locate(db, 0, path, &file);
  if (status != COLLABORATION_OK) goto done;
  if (attach) {
    status = collaboration_files_read(&file);
    if (status != COLLABORATION_OK) goto done;
    char *live = collaboration_text(d);
    if (!live) {
      status = COLLABORATION_STORAGE;
      goto done;
    }
    if (strcmp(live, file.disk)) status = COLLABORATION_DIRTY;
    free(live);
    if (status != COLLABORATION_OK) goto done;
  } else
    file.disk = collaboration_text(d);
  if (!file.disk || !collaboration_files_bind(db, &edit, root, &file)) {
    status = COLLABORATION_STORAGE;
    goto done;
  }
  if (!attach) status = collaboration_files_write(&file, file.disk, false);
  if (status == COLLABORATION_OK && datafriend_edit_apply(db, &edit) != DF_OK)
    status = COLLABORATION_STORAGE;
done:
  datafriend_edit_free(&edit);
  collaboration_files_close(&file);
  return status;
}
CollaborationResult collaboration_files_checkout(Collaboration *d, const char *path) {
  return collaboration_files_link(d, path, false);
}
CollaborationResult collaboration_files_attach(Collaboration *d, const char *path) {
  return collaboration_files_link(d, path, true);
}
static CollaborationResult collaboration_files_exchange(Collaboration *d, const char *path, bool refresh,
                                                        const char *expected, char **preview) {
  if (preview) *preview = NULL;
  uint32_t root = collaboration_root(d);
  if (!root) return COLLABORATION_STALE;
  DatafriendDatabase *db = collaboration_database(d);
  CollaborationFile file = {.dir = -1};
  DatafriendEdit edit = {0};
  char *live = NULL;
  CollaborationResult status = collaboration_files_locate(db, root, path, &file);
  if (status != COLLABORATION_OK) goto done;
  status = collaboration_files_read(&file);
  if (status != COLLABORATION_OK) goto done;
  if (refresh) {
    status = collaboration_checkout_read(d, file.base, file.disk, &live);
    if (status != COLLABORATION_OK || !strcmp(live, file.disk)) goto done;
  } else if (!expected && !strcmp(file.disk, file.base))
    goto done;
  // The base always describes the bytes seen by the file editor. The merged
  // document may include unseen peer edits until an explicit refresh.
  if (!datafriend_set(&edit, file.id, COLLABORATION_FILE_BASE,
                      datafriend_string_z(refresh ? live : file.disk))) {
    status = COLLABORATION_STORAGE;
    goto done;
  }
  if (refresh) {
    status = collaboration_files_write(&file, live, true);
    if (status == COLLABORATION_OK && datafriend_edit_apply(db, &edit) != DF_OK)
      status = COLLABORATION_STORAGE;
  } else
    status = collaboration_checkout_commit(d, file.base, file.disk, expected, preview, &edit);
done:
  free(live);
  datafriend_edit_free(&edit);
  collaboration_files_close(&file);
  return status;
}
CollaborationResult collaboration_files_save(Collaboration *d, const char *path, char **preview) {
  return collaboration_files_exchange(d, path, false, NULL, preview);
}
CollaborationResult collaboration_files_refresh(Collaboration *d, const char *path) {
  return collaboration_files_exchange(d, path, true, NULL, NULL);
}
CollaborationResult collaboration_files_resolve(Collaboration *d, const char *path,
                                                const char *expected) {
  if (!expected) return COLLABORATION_INVALID;
  return collaboration_files_exchange(d, path, false, expected, NULL);
}
