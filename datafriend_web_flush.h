#ifndef DATAFRIEND_WEB_FLUSH_H
#define DATAFRIEND_WEB_FLUSH_H
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Only the sync callback runs on this worker. Its context and fd must outlive
 * stop. Store transactions, indexes and live results stay on the caller. */
typedef struct DatafriendWebFlush {
  pthread_mutex_t mutex;
  pthread_cond_t wake;
  pthread_t worker;
  int (*sync)(void *);
  void *context;
  uint64_t dirty, synced, attempts, interval_ns;
  struct timespec deadline;
  int error;
  bool stop, urgent, started;
} DatafriendWebFlush;
int datafriend_web_flush_init(DatafriendWebFlush *, int (*)(void *), void *, uint64_t interval_ms);
void datafriend_web_flush_written(DatafriendWebFlush *);
int datafriend_web_flush_check(DatafriendWebFlush *);
int datafriend_web_flush_barrier(DatafriendWebFlush *);
int datafriend_web_flush_stop(DatafriendWebFlush *);
void datafriend_web_flush_destroy(DatafriendWebFlush *);
uint64_t datafriend_web_flush_attempts(DatafriendWebFlush *);
#ifdef __cplusplus
}
#endif
#endif
