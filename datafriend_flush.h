#ifndef DATAFRIEND_FLUSH_H
#define DATAFRIEND_FLUSH_H
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Only the sync callback runs on this worker. Its context and fd must outlive
 * stop. Namespace transactions, indexes and live results stay on the caller. */
typedef struct DatafriendFlush {
  pthread_mutex_t mutex;
  pthread_cond_t wake;
  pthread_t worker;
  int (*sync)(void *);
  void *context;
  uint64_t dirty, synced, attempts, interval_ns;
  struct timespec deadline;
  int error;
  bool stop, urgent, started;
} DatafriendFlush;
int datafriend_flush_init(DatafriendFlush *, int (*)(void *), void *, uint64_t interval_ms);
void datafriend_flush_written(DatafriendFlush *);
int datafriend_flush_check(DatafriendFlush *);
int datafriend_flush_barrier(DatafriendFlush *);
int datafriend_flush_stop(DatafriendFlush *);
void datafriend_flush_destroy(DatafriendFlush *);
uint64_t datafriend_flush_attempts(DatafriendFlush *);
#ifdef __cplusplus
}
#endif
#endif
