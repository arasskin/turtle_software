#define _POSIX_C_SOURCE 200809L
#include "datafriend_flush.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x)                                                                                   \
  do {                                                                                             \
    if (!(x)) {                                                                                    \
      fprintf(stderr, "%d: %s\n", __LINE__, #x);                                                   \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)

typedef struct {
  DatafriendFlush flush;
  pthread_mutex_t mutex;
  pthread_cond_t event;
  unsigned calls;
  bool block, ready, fail;
} fixture;
static int sync_disk(void *p) {
  fixture *t = p;
  pthread_mutex_lock(&t->mutex);
  ++t->calls;
  pthread_cond_broadcast(&t->event);
  while (t->block)
    pthread_cond_wait(&t->event, &t->mutex);
  int rc = t->fail ? EIO : 0;
  pthread_mutex_unlock(&t->mutex);
  return rc;
}
static void *barrier(void *p) {
  CHECK(datafriend_flush_barrier(p) == 0);
  return NULL;
}
static void *stop(void *p) {
  CHECK(datafriend_flush_stop(p) == 0);
  return NULL;
}
static void *writer(void *p) {
  fixture *t = p;
  datafriend_flush_written(&t->flush);
  pthread_mutex_lock(&t->mutex);
  t->ready = true;
  pthread_cond_broadcast(&t->event);
  pthread_mutex_unlock(&t->mutex);
  return NULL;
}
static void init(fixture *t, bool block, bool fail, unsigned interval) {
  *t = (fixture){.block = block, .fail = fail};
  CHECK(!pthread_mutex_init(&t->mutex, NULL) && !pthread_cond_init(&t->event, NULL));
  CHECK(!datafriend_flush_init(&t->flush, sync_disk, t, interval));
}
static void destroy(fixture *t) {
  datafriend_flush_destroy(&t->flush);
  pthread_cond_destroy(&t->event);
  pthread_mutex_destroy(&t->mutex);
}
int main(void) {
  fixture t;
  DatafriendFlush *f = &t.flush;
  init(&t, false, false, 3600000);
  for (unsigned i = 0; i < 100; i++)
    datafriend_flush_written(f);
  CHECK(!datafriend_flush_barrier(f) && t.calls == 1);
  CHECK(!datafriend_flush_barrier(f) && t.calls == 1);
  datafriend_flush_written(f);
  CHECK(!datafriend_flush_stop(f) && t.calls == 2);
  destroy(&t);
  init(&t, true, false, 3600000);
  pthread_t b, w, c;
  datafriend_flush_written(f);
  CHECK(!pthread_create(&b, NULL, barrier, f));
  pthread_mutex_lock(&t.mutex);
  while (!t.calls)
    pthread_cond_wait(&t.event, &t.mutex);
  CHECK(!pthread_create(&w, NULL, writer, &t));
  struct timespec until;
  clock_gettime(CLOCK_REALTIME, &until);
  ++until.tv_sec;
  while (!t.ready)
    CHECK(!pthread_cond_timedwait(&t.event, &t.mutex, &until));
  CHECK(!pthread_create(&c, NULL, stop, f));
  t.block = false;
  pthread_cond_broadcast(&t.event);
  pthread_mutex_unlock(&t.mutex);
  CHECK(!pthread_join(w, NULL) && !pthread_join(b, NULL) && !pthread_join(c, NULL) && t.calls == 2);
  destroy(&t);
  init(&t, false, true, 3600000);
  datafriend_flush_written(f);
  CHECK(datafriend_flush_barrier(f) == EIO && datafriend_flush_check(f) == EIO);
  pthread_mutex_lock(&t.mutex);
  t.fail = false;
  pthread_mutex_unlock(&t.mutex);
  CHECK(!datafriend_flush_barrier(f) && !datafriend_flush_check(f));
  destroy(&t);
  init(&t, false, false, 20);
  struct timespec start, now;
  clock_gettime(CLOCK_MONOTONIC, &start);
  do {
    datafriend_flush_written(f);
    nanosleep(&(struct timespec){0, 1000000}, NULL);
    clock_gettime(CLOCK_MONOTONIC, &now);
  } while ((now.tv_sec - start.tv_sec) * 1000000000LL + now.tv_nsec - start.tv_nsec < 200000000);
  CHECK(datafriend_flush_attempts(f) > 0);
  destroy(&t);
  puts("PASS: batching, periodic progress, nonblocking writes, barriers, shutdown and errors");
}
