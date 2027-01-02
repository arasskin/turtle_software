#ifndef DATAFRIEND_NETWORK_H
#define DATAFRIEND_NETWORK_H
#include "datafriend_db.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct DatafriendNetwork DatafriendNetwork;
typedef struct DatafriendRequestTiming {
  uint32_t request, channel;
  uint8_t operation;
  uint64_t elapsed_us, queue_us, snapshot_revision, enqueued_us, sent_us;
} DatafriendRequestTiming;
typedef struct DatafriendNetworkStats {
  uint64_t connections, requests, exchanges, restarts, signed_batches;
  uint64_t sent, received, reconcile_us, sign_us, apply_us, request_us, request_count;
  uint64_t optimistic_uploads, optimistic_publications, optimistic_fallbacks;
  /* Timings include whole atomic applies: the pump budget is cooperative.
   * Queue gauges are sampled by datafriend_network_statistics (parsed updates only). */
  uint64_t pump_calls, pump_us, pump_max_us, pump_last_us, pump_over_budget;
  uint64_t queued_updates, queued_bytes, oldest_update_us;
} DatafriendNetworkStats;
/* Calls and callbacks run on the caller. Namespaces/identities outlive the network.
 * Callbacks may read views/edit other namespaces, but must not pump or destroy it.
 * One network owns each attached namespace's sole reconciliation exchange. */
/* Push/subscribe may append channels at runtime, including in a publication
 * callback. Channel IDs remain stable across growth and reconnect. There is no
 * fixed channel count; allocation and the nonzero uint32 ID space bound it.
 * Detach outside pump/callbacks before closing an attached namespace. */
typedef void (*DatafriendPublication)(void *context, const uint64_t *views, size_t count);
DF_API DatafriendNetwork *datafriend_network_open(const char *numeric_address, uint16_t port, DatafriendBuffer *error);
/* Opt in before attaching any channels. Requires a presence-capable relay. */
DF_API bool datafriend_network_enable_presence(DatafriendNetwork *);
DF_API void datafriend_network_close(void *);
DF_API uint32_t datafriend_network_push(void *, void *ns, void *identity, DatafriendBuffer *error);
DF_API uint32_t datafriend_network_subscribe(void *, void *ns, const char *public_key_hex,
                                     DatafriendPublication, void *context, DatafriendBuffer *error);
/* Native subscription: reads the public key from the namespace name. Query
 * watches publish automatically; no forwarding callback is needed. */
DF_API uint32_t datafriend_network_follow(DatafriendNetwork *, DatafriendDatabase *, DatafriendBuffer *error);
/* Preserves other channels and their IDs. May queue channel close behind in-flight
 * traffic. On success the detached namespace/identity may be closed immediately.
 * Fails without detaching if queue allocation fails. Not callable inside pump. */
DF_API DatafriendStatus datafriend_network_detach(DatafriendNetwork *, uint32_t channel, DatafriendBuffer *error);
DF_API void datafriend_network_pump(void *, uint64_t budget_us);
enum { DF_NETWORK_READ = 1, DF_NETWORK_WRITE = 2 };
typedef struct DatafriendNetworkWatch {
  int fd;
  unsigned events;
  uint64_t timeout_us; /* Relative; 0 means pending work, UINT64_MAX means no timer. */
} DatafriendNetworkWatch;
/* Query on the network's owning thread after pump or state changes. The fd is
 * borrowed and may change at the next pump. Wake on readiness OR the deadline,
 * then pump and refresh this query. Namespace writes/attach/online changes require
 * an explicit owner-thread wake; this function does not install callbacks. */
DF_API DatafriendNetworkWatch datafriend_network_prepare(DatafriendNetwork *);
DF_API int datafriend_network_measure(void *, uint64_t heartbeat_ms, DatafriendBuffer *error);
DF_API void datafriend_network_online(void *, int enabled);
DF_API int datafriend_network_connected(void *);
DF_API int datafriend_network_settled(void *);
/* Call after pump until true to confirm a publisher's current durable revision.
 * Schedules a comparison if the last upload was optimistic. Independent of other
 * channels. Returns false for a disconnected, missing or non-publisher channel. */
DF_API bool datafriend_network_confirm_push(DatafriendNetwork *, uint32_t channel);
DF_API const char *datafriend_network_error(void *);
DF_API const DatafriendNetworkStats *datafriend_network_statistics(void *);
DF_API const DatafriendRequestTiming *datafriend_network_samples(void *, size_t *count);
DF_API const uint8_t *datafriend_identity_public(void *);
#ifdef __cplusplus
}
#endif
#endif
