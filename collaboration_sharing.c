#include "collaboration_sharing.h"
#include "collaboration_internal.h"
#include <stdlib.h>

struct CollaborationPublisher {
  DatafriendDatabase *program;
  DatafriendNetwork *network;
  void *identity;
  uint32_t channel;
  CollaborationSharing mode;
  bool withdrawing;
};

static bool collaboration_channel(CollaborationPublisher *p, bool attach) {
  if (!!p->channel == attach) return true;
  DatafriendBuffer error = {0};
  if (attach)
    p->channel = datafriend_network_push(p->network, p->program, p->identity, &error);
  else if (datafriend_network_detach(p->network, p->channel, &error) == DF_OK)
    p->channel = 0;
  datafriend_free(error.data);
  return !!p->channel == attach;
}

// A crash must never lose the withdrawal request while changing distribution.
static bool collaboration_policy(CollaborationPublisher *p, CollaborationSharing mode,
                                 bool withdrawing) {
  DatafriendEdit edit = {0};
  DatafriendDistribution distribution = mode == COLLABORATION_PRIVATE ? df_local : df_published;
  bool change = !p->mode || (p->mode == COLLABORATION_PRIVATE) != (mode == COLLABORATION_PRIVATE);
  bool ok = (!change || collaboration_distribution(p->program, &edit, distribution)) &&
            datafriend_set(&edit, 0, COLLABORATION_SHARING_MODE, datafriend_int(mode)) &&
            datafriend_set(&edit, 0, COLLABORATION_WITHDRAWING, datafriend_int(withdrawing)) &&
            datafriend_edit_apply(p->program, &edit) == DF_OK;
  datafriend_edit_free(&edit);
  if (ok) {
    p->mode = mode;
    p->withdrawing = withdrawing;
  }
  return ok;
}

CollaborationPublisher *collaboration_publisher_open(DatafriendDatabase *program,
                                                     DatafriendNetwork *network, void *identity) {
  if (!network || !identity || !collaboration_ensure(program)) return NULL;
  CollaborationPublisher *p = calloc(1, sizeof(*p));
  if (!p) return NULL;
  p->program = program;
  p->network = network;
  p->identity = identity;

  DatafriendValue v;
  int64_t mode, pending;
  DatafriendStatus status = datafriend_get_fresh(program, 0, COLLABORATION_SHARING_MODE, &v);
  if (status == DF_ABSENT) {
    if (!collaboration_policy(p, COLLABORATION_PRIVATE, false)) goto fail;
  } else {
    if (status != DF_OK || datafriend_value_int(v, &mode) != DF_OK || mode < COLLABORATION_PRIVATE ||
        mode > COLLABORATION_PAUSED ||
        datafriend_get_fresh(program, 0, COLLABORATION_WITHDRAWING, &v) != DF_OK ||
        datafriend_value_int(v, &pending) != DF_OK || (pending != 0 && pending != 1) ||
        (pending && mode != COLLABORATION_PRIVATE))
      goto fail;
    p->mode = (CollaborationSharing)mode;
    p->withdrawing = pending != 0;
  }
  if (!collaboration_channel(p, p->mode == COLLABORATION_SHARING || p->withdrawing)) goto fail;
  return p;
fail:
  free(p);
  return NULL;
}

CollaborationSharing collaboration_sharing(const CollaborationPublisher *p) { return p->mode; }
bool collaboration_withdrawing(const CollaborationPublisher *p) { return p->withdrawing; }

bool collaboration_set_sharing(CollaborationPublisher *p, CollaborationSharing mode) {
  if (!p || mode < COLLABORATION_PRIVATE || mode > COLLABORATION_PAUSED) return false;
  if (p->mode == mode) return true;
  if (p->mode == COLLABORATION_PRIVATE && mode == COLLABORATION_PAUSED) return false;

  // Reserve the channel before committing. No network I/O runs until the next pump.
  // Even a paused publisher needs a channel to withdraw its last public image.
  bool attached = p->channel != 0;
  if (!collaboration_channel(p, mode != COLLABORATION_PAUSED)) return false;
  if (collaboration_policy(p, mode, mode == COLLABORATION_PRIVATE)) return true;
  collaboration_channel(p, attached);
  return false;
}

bool collaboration_publisher_update(CollaborationPublisher *p) {
  if (!p) return false;
  if (!p->withdrawing) return true;
  if (p->channel && !datafriend_network_confirm_push(p->network, p->channel)) return true;
  return collaboration_channel(p, false) && collaboration_policy(p, COLLABORATION_PRIVATE, false);
}

bool collaboration_publisher_close(CollaborationPublisher *p) {
  if (!p) return true;
  if (!collaboration_channel(p, false)) return false;
  free(p);
  return true;
}
