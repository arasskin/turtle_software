#ifndef DATAFRIEND_WEB_NETWORK_H
#define DATAFRIEND_WEB_NETWORK_H
#include "datafriend_web_db.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct DatafriendWebNetwork DatafriendWebNetwork;
typedef struct DatafriendWebRequestTiming {
  uint32_t request, channel;
  uint8_t operation;
  uint64_t elapsed_us, queue_us, snapshot_revision, enqueued_us, sent_us;
} DatafriendWebRequestTiming;
typedef struct DatafriendWebNetworkStats {
  uint64_t connections, requests, exchanges, restarts, signed_batches;
  uint64_t sent, received, reconcile_us, sign_us, apply_us, request_us, request_count;
  uint64_t optimistic_uploads, optimistic_publications, optimistic_fallbacks;
} DatafriendWebNetworkStats;
/* Calls and callbacks run on the caller. Namespaces/identities outlive the network.
 * Callbacks may read views/edit other namespaces, but must not pump or destroy it.
 * One network owns each attached namespace's sole reconciliation exchange. */
/* Push/subscribe may append channels at runtime, including in a publication
 * callback. Channel IDs remain stable across growth and reconnect. There is no
 * fixed channel count; allocation and the nonzero uint32 ID space bound it.
 * Detach outside pump/callbacks before closing an attached namespace. */
typedef void (*DatafriendWebPublication)(void *context, const uint64_t *views, size_t count);
DF_API DatafriendWebNetwork *datafriend_web_network_open(const char *numeric_address, uint16_t port, DatafriendWebBuffer *error);
DF_API void datafriend_web_network_close(void *);
DF_API uint32_t datafriend_web_network_push(void *, void *ns, void *identity, DatafriendWebBuffer *error);
DF_API uint32_t datafriend_web_network_subscribe(void *, void *ns, const char *public_key_hex,
                                     DatafriendWebPublication, void *context, DatafriendWebBuffer *error);
/* Native subscription: reads the public key from the namespace name. Query
 * watches publish automatically; no forwarding callback is needed. */
DF_API uint32_t datafriend_web_network_follow(DatafriendWebNetwork *, DatafriendWebDatabase *, DatafriendWebBuffer *error);
/* Preserves other channels and their IDs. May queue channel close behind in-flight
 * traffic. On success the detached namespace/identity may be closed immediately.
 * Fails without detaching if queue allocation fails. Not callable inside pump. */
DF_API DatafriendWebStatus datafriend_web_network_detach(DatafriendWebNetwork *, uint32_t channel, DatafriendWebBuffer *error);
DF_API void datafriend_web_network_pump(void *, uint64_t budget_us);
enum { DF_NETWORK_READ = 1, DF_NETWORK_WRITE = 2 };
typedef struct DatafriendWebNetworkWatch {
  int fd;
  unsigned events;
  uint64_t timeout_us; /* Relative; 0 means pending work, UINT64_MAX means no timer. */
} DatafriendWebNetworkWatch;
/* Query on the network's owning thread after pump or state changes. The fd is
 * borrowed and may change at the next pump. Wake on readiness OR the deadline,
 * then pump and refresh this query. Namespace writes/attach/online changes require
 * an explicit owner-thread wake; this function does not install callbacks. */
DF_API DatafriendWebNetworkWatch datafriend_web_network_prepare(DatafriendWebNetwork *);
DF_API int datafriend_web_network_measure(void *, uint64_t heartbeat_ms, DatafriendWebBuffer *error);
DF_API void datafriend_web_network_online(void *, int enabled);
DF_API int datafriend_web_network_connected(void *);
DF_API int datafriend_web_network_settled(void *);
DF_API const char *datafriend_web_network_error(void *);
DF_API const DatafriendWebNetworkStats *datafriend_web_network_statistics(void *);
DF_API const DatafriendWebRequestTiming *datafriend_web_network_samples(void *, size_t *count);
DF_API const uint8_t *datafriend_web_identity_public(void *);
#ifdef __cplusplus
}
#include "datafriend_web_cpp_network.h"
#endif
#endif
