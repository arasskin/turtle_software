#ifndef LITTLEBEAR_STORAGE_H
#define LITTLEBEAR_STORAGE_H
#include "littlebear_namespaces.h"
#include "littlebear_heap.h"
#include <errno.h>
#include <sys/file.h>
typedef enum {
  lb_error_ok,
  lb_error_invalid_argument,
  lb_error_not_open,
  lb_error_namespace_missing,
  lb_error_record_missing,
  lb_error_busy,
  lb_error_no_memory,
  lb_error_capacity,
  lb_error_buffer_too_small,
  lb_error_io_failure,
  lb_error_more_io,
  lb_error_more_work,
  lb_error_cancelled,
  lb_error_invalid_state,
  /* Capacity pressure is distinct from a record conflict. Retry after another
   * request finishes; no storage mutation or request ownership has occurred. */
  lb_error_pending_full
} LittlebearError;
typedef enum { lb_presence_absent, lb_presence_empty, lb_presence_populated } LittlebearStorePresence;
typedef enum { lb_phase_idle, lb_phase_ready, lb_phase_submitted, lb_phase_finished } LittlebearPhase;
typedef struct LittlebearStoreResult {
  LittlebearError code;
  int system_error;
} LittlebearStoreResult;
typedef LittlebearNamespace LittlebearStoreNamespaceId;
typedef LittlebearRecordId LittlebearStoreRecordKey;
/* Zero-initialize stores and requests before first use. The store and active
 * requests must remain at stable addresses until their I/O completes. */
typedef struct LittlebearStoreRequest LittlebearStoreRequest;
typedef struct LittlebearStore {
  LittlebearFile values;
  ContainersPool index_pool;
  LittlebearDirectory namespaces;
  LittlebearStoreRequest *pending;
  size_t pending_count, pending_limit;
  bool opened;
} LittlebearStore;
struct LittlebearStoreRequest {
  LittlebearStore *owner;
  LittlebearStoreRequest *next;
  LittlebearStoreRequest **pending_link;
  LittlebearNamespace ns;
  LittlebearStoreRecordKey key;
  uint64_t value, previous, fingerprint;
  void *buffer;
  size_t transferred;
  int release_ticket;
  bool writing;
  LittlebearPhase state;
  LittlebearStoreResult outcome;
};
typedef struct LittlebearStoreIoOperation {
  int fd;
  uint64_t offset;
  void *buffer;
  uint32_t length;
  bool writing;
} LittlebearStoreIoOperation;
static inline bool littlebear_directory_bad(const LittlebearDirectory *t) {
  return !t->initialized;
}
static inline bool littlebear_directory_contains(LittlebearDirectory *t, LittlebearNamespace ns) {
  return littlebear_directory_get(t, ns) != NULL;
}
static inline bool littlebear_index_empty(const LittlebearIndex *h) {
  return !h->root;
}
static inline void littlebear_store_release_resources(LittlebearStore *s) {
  size_t i;
  for (i = 0; i < s->namespaces.count; ++i)
    littlebear_index_destroy(&s->namespaces.entries[i].value);
  littlebear_directory_destroy(&s->namespaces);
  if (s->values.file_allocator.slab_allocator.start != NULL)
    littlebear_file_destroy(&s->values);
  containers_pool_destroy(&s->index_pool);
  memset(s, 0, sizeof(*s));
  s->values.file_descriptor = -1;
  s->values.has_error = true;
}

// Dedicated disposable cache file, locked before truncation. Call on a fresh or
// destroyed LittlebearStore; it must not subsequently move, because tree headers borrow it.
static inline LittlebearStoreResult littlebear_store_create(LittlebearStore *s, const char *path, uint64_t file_limit,
                                              size_t pending_limit, size_t initial_namespaces,
                                              ContainersAllocateFn index_allocate,
                                              ContainersAllocateFn namespace_allocate) {
  if (s->opened)
    return (LittlebearStoreResult){lb_error_busy, 0};
  if (path == NULL || file_limit == 0 || file_limit > LB_OFFSET_MASK + 1 || pending_limit == 0 ||
      !littlebear_directory_valid(initial_namespaces) || !namespace_allocate)
    return (LittlebearStoreResult){lb_error_invalid_argument, 0};
  s->values = littlebear_file_create(path, file_limit);
  if (s->values.has_error)
    return (LittlebearStoreResult){lb_error_io_failure, errno};
  if (flock(s->values.file_descriptor, LOCK_EX | LOCK_NB) != 0) {
    const int saved = errno;
    littlebear_store_release_resources(s);
    return (LittlebearStoreResult){lb_error_io_failure, saved};
  }
  containers_pool_init(&s->index_pool, index_allocate);
  s->namespaces = littlebear_directory_create(initial_namespaces, namespace_allocate);
  if (littlebear_directory_bad(&s->namespaces)) {
    littlebear_store_release_resources(s);
    return (LittlebearStoreResult){lb_error_no_memory, 0};
  }
  if (ftruncate(s->values.file_descriptor, 0) != 0) {
    const int saved = errno;
    littlebear_store_release_resources(s);
    return (LittlebearStoreResult){lb_error_io_failure, saved};
  }
  s->pending_limit = pending_limit;
  s->opened = true;
  return (LittlebearStoreResult)CT_ZERO;
}

static inline LittlebearStoreResult littlebear_store_destroy(LittlebearStore *s) {
  if (s->pending_count != 0)
    return (LittlebearStoreResult){lb_error_busy, 0};
  littlebear_store_release_resources(s);
  return (LittlebearStoreResult)CT_ZERO;
}

static inline bool littlebear_store_namespace_busy(LittlebearStore *s, LittlebearStoreNamespaceId ns) {
  for (LittlebearStoreRequest *r = s->pending; r != NULL; r = r->next)
    if (littlebear_namespace_equal(r->ns, ns))
      return true;
  return false;
}

// Different records can issue I/O concurrently, including within one namespace.
// Multiple reads can share a record; mutation waits for all of its reads.
static inline bool littlebear_store_record_busy(LittlebearStore *s, LittlebearStoreNamespaceId ns,
                                        LittlebearStoreRecordKey key, bool writing) {
  for (LittlebearStoreRequest *r = s->pending; r != NULL; r = r->next)
    if (littlebear_namespace_equal(r->ns, ns) && r->key == key && (writing || r->writing))
      return true;
  return false;
}

static inline LittlebearStorePresence littlebear_store_lookup_namespace(LittlebearStore *s, LittlebearStoreNamespaceId ns) {
  LittlebearIndex *index = littlebear_directory_get(&s->namespaces, ns);
  return index == NULL           ? lb_presence_absent
         : littlebear_index_empty(index) ? lb_presence_empty
                                 : lb_presence_populated;
}

static inline LittlebearStoreResult littlebear_store_create_namespace(LittlebearStore *s, LittlebearStoreNamespaceId ns) {
  if (!s->opened)
    return (LittlebearStoreResult){lb_error_not_open, 0};
  if (littlebear_directory_contains(&s->namespaces, ns))
    return (LittlebearStoreResult)CT_ZERO;
  return littlebear_directory_insert(&s->namespaces, ns, littlebear_index_create(&s->index_pool))
             ? (LittlebearStoreResult)CT_ZERO
             : (LittlebearStoreResult){lb_error_no_memory, 0};
}

static inline LittlebearStoreResult littlebear_store_erase_record(LittlebearStore *s, LittlebearStoreNamespaceId ns,
                                                    LittlebearStoreRecordKey key) {
  if (!s->opened)
    return (LittlebearStoreResult){lb_error_not_open, 0};
  LittlebearIndex *index = littlebear_directory_get(&s->namespaces, ns);
  if (index == NULL)
    return (LittlebearStoreResult){lb_error_namespace_missing, 0};
  if (littlebear_store_record_busy(s, ns, key, true))
    return (LittlebearStoreResult){lb_error_busy, 0};
  const uint64_t value = littlebear_index_get(index, key);
  if (!value)
    return (LittlebearStoreResult){lb_error_record_missing, 0};
  const int ticket = littlebear_heap_prepare(&s->values.file_allocator);
  if (ticket == -1)
    return (LittlebearStoreResult){lb_error_no_memory, 0};
  if (littlebear_index_erase(index, key) != 1) {
    littlebear_heap_cancel(&s->values.file_allocator, ticket);
    return (LittlebearStoreResult){lb_error_no_memory, 0};
  }
  littlebear_heap_release_prepared(&s->values.file_allocator, littlebear_voffset(value), littlebear_vsize(value), ticket);
  return (LittlebearStoreResult)CT_ZERO;
}

// Bounded work per call. more_work means some records remain; an allocation
// failure can also leave a partially cleared namespace. Both are safe to retry.
static inline LittlebearStoreResult littlebear_store_clear_namespace(LittlebearStore *s, LittlebearStoreNamespaceId ns,
                                                       size_t record_budget) {
  if (!s->opened)
    return (LittlebearStoreResult){lb_error_not_open, 0};
  if (record_budget == 0)
    return (LittlebearStoreResult){lb_error_invalid_argument, 0};
  LittlebearIndex *index = littlebear_directory_get(&s->namespaces, ns);
  if (index == NULL)
    return (LittlebearStoreResult){lb_error_namespace_missing, 0};
  if (littlebear_store_namespace_busy(s, ns))
    return (LittlebearStoreResult){lb_error_busy, 0};
  while (!littlebear_index_empty(index) && record_budget-- != 0) {
    LittlebearRecordId key;
    if (!littlebear_index_select_id(index, 0, &key))
      return (LittlebearStoreResult){lb_error_invalid_state, 0};
    const LittlebearStoreResult erased = littlebear_store_erase_record(s, ns, key);
    if (erased.code != lb_error_ok)
      return erased;
  }
  return littlebear_index_empty(index) ? (LittlebearStoreResult)CT_ZERO
                               : (LittlebearStoreResult){lb_error_more_work, 0};
}

static inline LittlebearStoreResult littlebear_store_remove_namespace(LittlebearStore *s, LittlebearStoreNamespaceId ns,
                                                        size_t record_budget) {
  LittlebearStoreResult cleared = littlebear_store_clear_namespace(s, ns, record_budget);
  if (cleared.code == lb_error_ok)
    littlebear_directory_erase(&s->namespaces, ns);
  return cleared;
}

static inline void littlebear_store_attach(LittlebearStore *s, LittlebearStoreRequest *r) {
  r->owner = s;
  r->next = s->pending;
  r->pending_link = &s->pending;
  if (r->next) r->next->pending_link = &r->next;
  s->pending = r;
  ++s->pending_count;
  r->state = lb_phase_ready;
}

static inline LittlebearStoreResult littlebear_store_prepare_read(LittlebearStore *s, LittlebearStoreRequest *r,
                                                    LittlebearStoreNamespaceId ns,
                                                    LittlebearStoreRecordKey key, void *buffer,
                                                    size_t capacity) {
  if (!s->opened)
    return (LittlebearStoreResult){lb_error_not_open, 0};
  if (r->owner != NULL)
    return (LittlebearStoreResult){lb_error_busy, 0};
  LittlebearIndex *index = littlebear_directory_get(&s->namespaces, ns);
  if (index == NULL)
    return (LittlebearStoreResult){lb_error_namespace_missing, 0};
  if (littlebear_store_record_busy(s, ns, key, false))
    return (LittlebearStoreResult){lb_error_busy, 0};
  if (s->pending_count >= s->pending_limit)
    return (LittlebearStoreResult){lb_error_pending_full, 0};
  const uint64_t value = littlebear_index_get(index, key);
  if (value == 0)
    return (LittlebearStoreResult){lb_error_record_missing, 0};
  if (capacity < littlebear_vsize(value))
    return (LittlebearStoreResult){lb_error_buffer_too_small, 0};
  if (buffer == NULL)
    return (LittlebearStoreResult){lb_error_invalid_argument, 0};
  memset(r, 0, sizeof(*r));
  r->release_ticket = -1;
  r->ns = ns;
  r->key = key;
  r->value = value;
  r->buffer = buffer;
  littlebear_store_attach(s, r);
  return (LittlebearStoreResult)CT_ZERO;
}

// The fingerprint is the current internal tree summary, supplied by the caller;
// it is not a negentropy record ID. Buffer contents must stay unchanged until done.
static inline LittlebearStoreResult littlebear_store_prepare_write(LittlebearStore *s, LittlebearStoreRequest *r,
                                                     LittlebearStoreNamespaceId ns,
                                                     LittlebearStoreRecordKey key, const void *buffer,
                                                     size_t length, uint64_t fingerprint) {
  if (!s->opened)
    return (LittlebearStoreResult){lb_error_not_open, 0};
  if (r->owner != NULL)
    return (LittlebearStoreResult){lb_error_busy, 0};
  if (buffer == NULL || length == 0 || length > LB_MAX_VALUE)
    return (LittlebearStoreResult){lb_error_invalid_argument, 0};
  LittlebearIndex *index = littlebear_directory_get(&s->namespaces, ns);
  if (index == NULL)
    return (LittlebearStoreResult){lb_error_namespace_missing, 0};
  if (littlebear_store_record_busy(s, ns, key, true))
    return (LittlebearStoreResult){lb_error_busy, 0};
  if (s->pending_count >= s->pending_limit)
    return (LittlebearStoreResult){lb_error_pending_full, 0};
  const uint64_t previous = littlebear_index_get(index, key);
  LittlebearHeap *allocator = &s->values.file_allocator;
  /* Exactly one extent can need freeing: the new one on failure, or the old
   * one on successful replacement. Reserve cleanup before starting I/O. */
  const int release = littlebear_heap_prepare(allocator);
  if (release == -1)
    return (LittlebearStoreResult){lb_error_no_memory, 0};
  LittlebearOffset allocation = littlebear_heap_reserve(allocator, length);
  if (allocation.has_error) {
    littlebear_heap_cancel(allocator, release);
    return (LittlebearStoreResult){lb_error_capacity, 0};
  }
  memset(r, 0, sizeof(*r));
  r->ns = ns;
  r->key = key;
  r->previous = previous;
  r->value = littlebear_vpointer(allocation.offset, (uint16_t)(length));
  r->fingerprint = fingerprint;
  r->buffer = (void *)(buffer);
  r->release_ticket = release;
  r->writing = true;
  littlebear_store_attach(s, r);
  return (LittlebearStoreResult)CT_ZERO;
}

// Obtain one operation and mark it submitted. The driver must eventually report
// its completion exactly once, even after disconnect or kernel cancellation.
static inline LittlebearStoreResult littlebear_store_start_io(LittlebearStoreRequest *r,
                                                LittlebearStoreIoOperation *operation) {
  if (r->owner == NULL || r->state != lb_phase_ready)
    return (LittlebearStoreResult){lb_error_invalid_state, 0};
  *operation = (LittlebearStoreIoOperation){.fd = r->owner->values.file_descriptor,
                                       .offset = littlebear_voffset(r->value) + r->transferred,
                                       .buffer = (uint8_t *)(r->buffer) + r->transferred,
                                       .length = (uint32_t)(littlebear_vsize(r->value) - r->transferred),
                                       .writing = r->writing};
  r->state = lb_phase_submitted;
  return (LittlebearStoreResult)CT_ZERO;
}

// Internal cleanup: only after the submitted operation has completed, or while
// cancelling a ready LittlebearStoreRequest that the kernel cannot access.
static inline LittlebearStoreResult littlebear_store_finish(LittlebearStoreRequest *r, LittlebearStoreResult outcome) {
  LittlebearStore *s = r->owner;
  LittlebearHeap *allocator = &s->values.file_allocator;
  if (r->writing) {
    uint64_t retired = outcome.code == lb_error_ok ? r->previous : r->value;
    if (retired)
      littlebear_heap_release_prepared(allocator, littlebear_voffset(retired), littlebear_vsize(retired), r->release_ticket);
    else
      littlebear_heap_cancel(allocator, r->release_ticket);
  }
  *r->pending_link = r->next;
  if (r->next) r->next->pending_link = r->pending_link;
  --s->pending_count;
  r->owner = NULL;
  r->next = NULL;
  r->pending_link = NULL;
  r->release_ticket = -1;
  r->state = lb_phase_finished;
  r->outcome = outcome;
  return outcome;
}

static inline LittlebearStoreResult littlebear_store_complete_io(LittlebearStoreRequest *r, int completed_bytes) {
  if (r->owner == NULL || r->state != lb_phase_submitted)
    return (LittlebearStoreResult){lb_error_invalid_state, 0};
  if (completed_bytes == -EINTR || completed_bytes == -EAGAIN) {
    r->state = lb_phase_ready;
    return (LittlebearStoreResult){lb_error_more_io, 0};
  }
  if (completed_bytes < 0)
    return littlebear_store_finish(
        r,
        (LittlebearStoreResult){completed_bytes == -ECANCELED ? lb_error_cancelled : lb_error_io_failure,
                          completed_bytes == INT_MIN ? EIO : -completed_bytes});
  const size_t remaining = littlebear_vsize(r->value) - r->transferred;
  if (completed_bytes == 0 || (size_t)(completed_bytes) > remaining)
    return littlebear_store_finish(r, (LittlebearStoreResult){lb_error_io_failure, EIO});
  r->transferred += completed_bytes;
  if ((size_t)(completed_bytes) < remaining) {
    r->state = lb_phase_ready;
    return (LittlebearStoreResult){lb_error_more_io, 0};
  }
  if (r->writing) {
    // Re-look up: unrelated namespaces may have grown or repacked the table.
    LittlebearIndex *index = littlebear_directory_get(&r->owner->namespaces, r->ns);
    if (index == NULL)
      return littlebear_store_finish(r, (LittlebearStoreResult){lb_error_invalid_state, 0});
    if (r->previous != 0) {
      if (!littlebear_index_replace(index, r->key, r->value, r->fingerprint))
        return littlebear_store_finish(r, (LittlebearStoreResult){lb_error_invalid_state, 0});
    } else if (littlebear_index_set(index, r->key, r->value, r->fingerprint) < 0)
      return littlebear_store_finish(r, (LittlebearStoreResult){lb_error_no_memory, 0});
  }
  return littlebear_store_finish(r, (LittlebearStoreResult)CT_ZERO);
}

// A submitted buffer cannot be released yet. Cancel it through the I/O driver
// and deliver its original completion before destroying the LittlebearStoreRequest or buffer.
static inline LittlebearStoreResult littlebear_store_cancel(LittlebearStoreRequest *r) {
  if (r->owner == NULL)
    return (LittlebearStoreResult){lb_error_invalid_state, 0};
  if (r->state == lb_phase_submitted)
    return (LittlebearStoreResult){lb_error_busy, 0};
  return littlebear_store_finish(r, (LittlebearStoreResult){lb_error_cancelled, 0});
}

#endif
