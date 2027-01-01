/* Browser stores are buffered and serialized in one JS context. No disk thread. */
#include "datafriend_web_flush.h"
#include <errno.h>
int datafriend_web_flush_init(DatafriendWebFlush *f, int (*sync)(void *), void *ctx, uint64_t ms) {
  (void)f; (void)sync; (void)ctx; (void)ms; return ENOTSUP;
}
void datafriend_web_flush_written(DatafriendWebFlush *f) { (void)f; }
int datafriend_web_flush_check(DatafriendWebFlush *f) { (void)f; return 0; }
int datafriend_web_flush_barrier(DatafriendWebFlush *f) { (void)f; return 0; }
int datafriend_web_flush_stop(DatafriendWebFlush *f) { (void)f; return 0; }
void datafriend_web_flush_destroy(DatafriendWebFlush *f) { (void)f; }
uint64_t datafriend_web_flush_attempts(DatafriendWebFlush *f) { (void)f; return 0; }
