#ifndef DATAFRIEND_CORE_H
#define DATAFRIEND_CORE_H
#include "datafriend_c_api.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Direct metadata/ownership hooks used by native adapters. All access remains
 * serialized with the namespace. Views and retained boxes may outlive the namespace. */
DF_API void *datafriend_open_sized(const uint8_t *, size_t, const uint8_t *, size_t, int, size_t,
                           DatafriendBuffer *);
DF_API uint64_t datafriend_hash_bytes(const void *, size_t);
DF_API uint64_t datafriend_hash_record(uint64_t, const void *, size_t);
DF_API uint64_t datafriend_revision(void *);
DF_API uint64_t datafriend_recomputed(void *);
DF_API void datafriend_database_name(void *, const uint8_t **, size_t *);
DF_API void datafriend_track(void *);
DF_API int datafriend_delta(void *, uint64_t, DatafriendBuffer *); /* 0 packet, 2 unavailable, 1 error */
DF_API int datafriend_apply_delta(void *, const uint8_t *, size_t, DatafriendBuffer *); /* 2 mismatch */
DF_API void datafriend_view_keep(void *);
DF_API void *datafriend_view_empty(const uint8_t *, size_t);
DF_API int datafriend_view_valid(void *);
DF_API size_t datafriend_view_size(void *);
DF_API void datafriend_view_database(void *, const uint8_t **, size_t *);
DF_API void *datafriend_view_box(void *, uint64_t);
DF_API void *datafriend_view_at(void *, size_t, uint64_t *);
DF_API void datafriend_box_keep(void *);
DF_API void datafriend_box_drop(void *);
DF_API void datafriend_box_value(void *, const uint8_t **, size_t *, uint64_t *);
#ifdef DATAFRIEND_TESTING
DF_API void
datafriend_test_allocation_failure(int64_t after); /* Fail once after N allocations; -1 disables. */
DF_API void datafriend_test_commit_failure(void *);
DF_API uint64_t datafriend_test_transaction_id(void *);
DF_API void datafriend_test_flush_failure(void *, int);
DF_API uint64_t datafriend_test_flush_attempts(void *);
DF_API void datafriend_test_poison_view(void *);
#endif
#ifdef __cplusplus
}
#endif
#endif
