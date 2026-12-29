#include "private.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static uint64_t sequence, pending;
static file_picker_result mailbox;
static void (*notify)(void);

static char *copy(const char *s) {
  size_t n = strlen(s) + 1;
  char *p = malloc(n);
  if (p)
    memcpy(p, s, n);
  return p;
}
void drawdo_file_picker_free(file_picker_result *r) {
  if (!r)
    return;
  if (r->path)
    remove(r->path);
  free(r->path);
  free(r->name);
  free(r->mime);
  memset(r, 0, sizeof(*r));
}
void drawdo_file_picker_notify(void (*wake)(void)) {
  pthread_mutex_lock(&mutex);
  notify = wake;
  pthread_mutex_unlock(&mutex);
}
bool drawdo_file_picker_open(file_picker_kind kind) {
  if (kind != FILE_PICKER_FILE && kind != FILE_PICKER_PHOTO)
    return false;
  pthread_mutex_lock(&mutex);
  if (pending || mailbox.status != FILE_PICKER_NONE) {
    pthread_mutex_unlock(&mutex);
    return false;
  }
  if (++sequence == 0)
    ++sequence;
  uint64_t id = pending = sequence;
  pthread_mutex_unlock(&mutex);
  if (picker_platform_open(id, kind))
    return true;
  pthread_mutex_lock(&mutex);
  if (pending == id)
    pending = 0;
  pthread_mutex_unlock(&mutex);
  return false;
}
bool drawdo_file_picker_poll(file_picker_result *out) {
  if (!out)
    return false;
  pthread_mutex_lock(&mutex);
  bool ready = mailbox.status != FILE_PICKER_NONE;
  if (ready) {
    *out = mailbox;
    memset(&mailbox, 0, sizeof(mailbox));
  }
  pthread_mutex_unlock(&mutex);
  return ready;
}
void picker_finish(uint64_t id, file_picker_status status, const char *path,
                   const char *name, const char *mime, uint64_t size, const char *error) {
  file_picker_result r = {.status = status, .size = size};
  if (status == FILE_PICKER_SELECTED && path && *path) {
    r.path = copy(path);
    r.name = copy(name && *name ? name : "file");
    r.mime = copy(mime && *mime ? mime : "application/octet-stream");
    if (!r.path || !r.name || !r.mime) {
      remove(path);
      drawdo_file_picker_free(&r);
      r.status = FILE_PICKER_ERROR;
      error = "Cannot allocate file metadata";
    }
  } else {
    if (path && *path)
      remove(path);
    if (status != FILE_PICKER_CANCELLED)
      r.status = FILE_PICKER_ERROR;
  }
  if (r.status == FILE_PICKER_ERROR)
    snprintf(r.error, sizeof(r.error), "%s", error && *error ? error : "Cannot select file");
  pthread_mutex_lock(&mutex);
  if (pending == id && id) {
    pending = 0;
    mailbox = r;
    memset(&r, 0, sizeof(r));
    /* Serialize unregister with notification, so a closed loop is never woken. */
    if (notify)
      notify();
  }
  pthread_mutex_unlock(&mutex);
  drawdo_file_picker_free(&r);
}
