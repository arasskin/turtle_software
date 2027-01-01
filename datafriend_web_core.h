#ifndef DATAFRIEND_WEB_CORE_H
#define DATAFRIEND_WEB_CORE_H
#include "datafriend_web_c_api.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Direct metadata/ownership hooks used by native adapters. All access remains
 * serialized with the namespace. Views and retained boxes may outlive the namespace. */
DF_API void *datafriend_web_open_sized(const uint8_t *, size_t, const uint8_t *, size_t, int, size_t,
                           DatafriendWebBuffer *);
DF_API uint64_t datafriend_web_hash_bytes(const void *, size_t);
DF_API uint64_t datafriend_web_hash_record(uint64_t, const void *, size_t);
DF_API uint64_t datafriend_web_revision(void *);
DF_API uint64_t datafriend_web_recomputed(void *);
DF_API void datafriend_web_database_name(void *, const uint8_t **, size_t *);
DF_API void datafriend_web_track(void *);
DF_API int datafriend_web_delta(void *, uint64_t, DatafriendWebBuffer *); /* 0 packet, 2 unavailable, 1 error */
DF_API int datafriend_web_apply_delta(void *, const uint8_t *, size_t, DatafriendWebBuffer *); /* 2 mismatch */
DF_API void datafriend_web_view_keep(void *);
DF_API void *datafriend_web_view_empty(const uint8_t *, size_t);
DF_API int datafriend_web_view_valid(void *);
DF_API size_t datafriend_web_view_size(void *);
DF_API void datafriend_web_view_database(void *, const uint8_t **, size_t *);
DF_API void *datafriend_web_view_box(void *, uint64_t);
DF_API void *datafriend_web_view_at(void *, size_t, uint64_t *);
DF_API void datafriend_web_box_keep(void *);
DF_API void datafriend_web_box_drop(void *);
DF_API void datafriend_web_box_value(void *, const uint8_t **, size_t *, uint64_t *);
#ifdef DATAFRIEND_TESTING
DF_API void
datafriend_web_test_allocation_failure(int64_t after); /* Fail once after N allocations; -1 disables. */
DF_API void datafriend_web_test_commit_failure(void *);
DF_API void datafriend_web_test_flush_failure(void *, int);
DF_API uint64_t datafriend_web_test_flush_attempts(void *);
DF_API void datafriend_web_test_poison_view(void *);
#endif
#ifdef __cplusplus
}
#endif
#endif
