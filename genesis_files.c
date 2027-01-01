#include "genesis_files.h"
#include "genesis_internal.h"
#include <dirent.h>
#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static GenesisSources *genesis_files_snapshot(DatafriendDatabase *program) {
  DatafriendView *v = datafriend_query_once(program, (DatafriendQuerySpec){.all = true});
  if (!v) return NULL;
  GenesisSources *result = genesis_snapshot(v);
  datafriend_view_release(v);
  return result;
}

// Resolve only ordinary files beneath the source folder, including intermediate directories.
static int genesis_create_source(int root, const char *path) {
  if (!path || !*path || strlen(path) > 255 || strstr(path, "..")) return -1;
  char name[256];
  strcpy(name, path);
  int dir = dup(root), fd = -1;
  if (dir < 0) return -1;
  char *part = name;
  while (part) {
    char *next = strchr(part, '/');
    if (next) *next++ = 0;
    if (!*part || *part == '.') break;
    if (!next) {
      int flags = O_WRONLY | O_CREAT | O_EXCL;
      fd = openat(dir, part, flags | O_NOFOLLOW | O_CLOEXEC, 0644);
      break;
    }
    if (mkdirat(dir, part, 0755) && errno != EEXIST) break;
    int child = openat(dir, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (child < 0) break;
    close(dir);
    dir = child;
    part = next;
  }
  close(dir);
  return fd;
}

bool genesis_files_export(DatafriendDatabase *program, const char *directory) {
  if (!program || !directory) return false;
  GenesisSources *s = genesis_files_snapshot(program);
  int root = -1;
  bool ok = s && mkdir(directory, 0755) == 0 &&
            (root = open(directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW)) >= 0;
  for (size_t i = 0; ok && i < s->count; ++i) {
    const GenesisFile *f = &s->files[i];
    int fd = genesis_create_source(root, f->name);
    if (fd < 0) { ok = false; break; }
    const char *p = f->raw_source;
    size_t n = strlen(p);
    while (n) {
      ssize_t written = write(fd, p, n);
      if (written < 0 && errno == EINTR) continue;
      if (written <= 0) { ok = false; break; }
      p += written;
      n -= written;
    }
    if (close(fd)) ok = false;
  }
  if (root >= 0) close(root);
  genesis_free_sources(s);
  return ok;
}

static bool genesis_files_read_source(GenesisSources *s, int dir, const char *entry, const char *path) {
  if (s->count == FileLimit) return false;
  int fd = openat(dir, entry, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st;
  bool ok = false;
  char *content = NULL, *name = NULL;
  if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 ||
      st.st_size > SourceLimit) goto done;
  size_t n = (size_t)st.st_size, bytes = strlen(path) + 2 + n;
  if (bytes > SourceLimit - s->bytes) goto done;
  name = strdup(path);
  content = malloc(n + 1);
  if (!name || !content) goto done;
  size_t pos = 0;
  while (pos < n) {
    ssize_t got = read(fd, content + pos, n - pos);
    if (got < 0 && errno == EINTR) continue;
    if (got <= 0) goto done;
    pos += got;
  }
  if (read(fd, content + n, 1) != 0 || memchr(content, 0, n)) goto done;
  content[n] = 0;
  s->files[s->count++] = (GenesisFile){name, content};
  s->bytes += bytes;
  ok = true;
done:
  if (!ok) { free(name); free(content); }
  close(fd);
  return ok;
}

static bool genesis_same_sources(const GenesisSources *a, const GenesisSources *b) {
  if (!a || !b || a->count != b->count || a->bytes != b->bytes) return false;
  for (size_t i = 0; i < a->count; ++i) {
    const char *other = genesis_source(b, a->files[i].name);
    if (!other || strcmp(other, a->files[i].raw_source)) return false;
  }
  return true;
}

// Consume the directory descriptor. Never follow symlinks, including on a racing rename.
static GenesisFilesResult genesis_scan(GenesisSources *s, int fd, const char *prefix) {
  DIR *dir = fdopendir(fd);
  if (!dir) { close(fd); return GENESIS_FILES_ERROR; }
  GenesisFilesResult result = GENESIS_FILES_UPDATED;
  for (;;) {
    errno = 0;
    struct dirent *entry = readdir(dir);
    if (!entry) {
      if (errno) result = GENESIS_FILES_ERROR;
      break;
    }
    const char *name = entry->d_name;
    if (name[0] == '.') continue;
    struct stat st;
    if (fstatat(dirfd(dir), name, &st, AT_SYMLINK_NOFOLLOW)) {
      result = errno == ENOENT ? GENESIS_FILES_BUSY : GENESIS_FILES_ERROR;
      break;
    }
    bool directory = S_ISDIR(st.st_mode);
    if (!directory) {
      const char *ext = strrchr(name, '.');
      if (!S_ISREG(st.st_mode) || !ext ||
          (strcmp(ext, ".c") && strcmp(ext, ".h") && strcmp(ext, ".inc"))) continue;
    }
    char path[256];
    int n = snprintf(path, sizeof path, "%s%s%s", prefix, *prefix ? "/" : "", name);
    if (n < 0 || n >= (int)sizeof path) { result = GENESIS_FILES_ERROR; break; }
    if (directory) {
      int child = openat(dirfd(dir), name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      if (child < 0) { result = GENESIS_FILES_ERROR; break; }
      result = genesis_scan(s, child, path);
      if (result != GENESIS_FILES_UPDATED) break;
    } else if (!genesis_files_read_source(s, dirfd(dir), name, path)) {
      result = GENESIS_FILES_ERROR;
      break;
    } else {
      const char *text = s->files[s->count - 1].raw_source;
      if ((!strncmp(text, "<<<<<<< ", 8) || strstr(text, "\n<<<<<<< ")) &&
          strstr(text, "\n=======") && strstr(text, "\n>>>>>>> ")) {
        result = GENESIS_FILES_CONFLICT;
        break;
      }
    }
  }
  closedir(dir);
  return result;
}

static GenesisFilesResult genesis_collect(GenesisSources *s, const char *directory) {
  int root = open(directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (root < 0) return GENESIS_FILES_ERROR;
  GenesisFilesResult result = genesis_scan(s, root, "");
  if (result == GENESIS_FILES_UPDATED && !genesis_source(s, "main.c")) return GENESIS_FILES_ERROR;
  return result;
}

GenesisFilesResult genesis_files_import(DatafriendDatabase *program, const char *directory) {
  if (!program || !directory) return GENESIS_FILES_ERROR;
  GenesisSources *s = calloc(1, sizeof *s), *check = NULL;
  GenesisFilesResult result = s ? genesis_collect(s, directory) : GENESIS_FILES_ERROR;
  if (result == GENESIS_FILES_UPDATED) {
    GenesisSources *previous = genesis_files_snapshot(program);
    if (genesis_same_sources(s, previous)) result = GENESIS_FILES_UNCHANGED;
    genesis_free_sources(previous);
  }
  // External tools can replace several paths during a single notification.
  if (result == GENESIS_FILES_UPDATED) {
    check = calloc(1, sizeof *check);
    result = check ? genesis_collect(check, directory) : GENESIS_FILES_ERROR;
    if (result == GENESIS_FILES_UPDATED) {
      if (!genesis_same_sources(s, check)) result = GENESIS_FILES_BUSY;
      else if (!genesis_write_program(program, s->files, s->count)) result = GENESIS_FILES_ERROR;
    }
  }
  genesis_free_sources(check);
  genesis_free_sources(s);
  return result;
}
