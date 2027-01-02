#ifndef COLLABORATION_SHARING_H
#define COLLABORATION_SHARING_H
#include "collaboration.h"
#include "datafriend_network.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CollaborationSharing {
  COLLABORATION_PRIVATE = 1,
  COLLABORATION_SHARING,
  COLLABORATION_PAUSED
} CollaborationSharing;

typedef struct CollaborationPublisher CollaborationPublisher;

// One publisher per dedicated source database. Borrow all three arguments.
// The database name must match the signing key. Initial intent is private.
// Run on the owner thread outside callbacks. Following peers is independent.
CollaborationPublisher *collaboration_publisher_open(DatafriendDatabase *program,
                                                     DatafriendNetwork *network, void *identity);
CollaborationSharing collaboration_sharing(const CollaborationPublisher *);
bool collaboration_withdrawing(const CollaborationPublisher *);
// Pausing requires an existing publication. Sharing publishes all retained
// history. Private immediately localizes it and requests withdrawal.
bool collaboration_set_sharing(CollaborationPublisher *, CollaborationSharing);
// Call after network_pump. A pending withdrawal survives close and restart.
bool collaboration_publisher_update(CollaborationPublisher *);
// Detach without changing the durable policy. On failure retain and retry.
bool collaboration_publisher_close(CollaborationPublisher *);

#ifdef __cplusplus
}
#endif
#endif
