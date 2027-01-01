#ifndef LITTLEBEAR_NAMESPACE_CHANNELS_H
#define LITTLEBEAR_NAMESPACE_CHANNELS_H
#include "littlebear_models.h"
// One channel carries durable records and presence for the published store.
static inline LittlebearChannel *littlebear_namespace_channel(LittlebearPeer *peer) {
  return peer->active == SIZE_MAX ? NULL : &peer->channels[peer->active];
}
static inline bool littlebear_namespace_channel_bind(LittlebearPeer *peer, uint32_t id, const uint8_t name[LB_NAMESPACE_BYTES]) {
  ContainersPair *found;
  found = containers_map_get(&peer->channel_index, id);
  if (found) peer->active = (size_t)found->value;
  else {
    if (!containers_array_reserve_limit(&peer->channels, &peer->channel_capacity, peer->channel_count + 1,
                                sizeof(*peer->channels), UINT32_MAX) ||
        !containers_map_put(&peer->channel_index, id, peer->channel_count)) return false;
    peer->active = peer->channel_count++;
    memset(&peer->channels[peer->active], 0, sizeof(LittlebearChannel));
    peer->channels[peer->active].id = id;
    memcpy(peer->channels[peer->active].name, name, LB_NAMESPACE_BYTES);
  }
  return !memcmp(littlebear_namespace_channel(peer)->name, name, LB_NAMESPACE_BYTES);
}
static inline void littlebear_namespace_channel_release(LittlebearPeer *peer) {
  LittlebearChannel *ch = littlebear_namespace_channel(peer);
  assert(ch);
  containers_map_erase(&peer->channel_index, ch->id);
  --peer->channel_count;
  if (peer->active != peer->channel_count) {
    *ch = peer->channels[peer->channel_count];
    containers_map_get(&peer->channel_index, ch->id)->value = peer->active;
  }
  peer->active = SIZE_MAX;
}
#endif
