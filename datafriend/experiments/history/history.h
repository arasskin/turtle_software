#pragma once
#include <stdbool.h>
#include <stdint.h>
struct DatafriendStorage;
struct DatafriendDatabase;
struct ContainersMap;
extern bool hist_on;
extern uint64_t hist_parent, hist_seq;
extern uint32_t hist_actor;
static inline uint64_t hist_merge(uint64_t a, uint64_t b) {
  return !a ? b : !b || a == b ? a : UINT64_MAX;
}
void hist_start(void);
void hist_phase(unsigned);
void hist_begin(struct DatafriendDatabase *, struct ContainersMap *, uint64_t);
void hist_finish(bool);
void hist_stop(struct DatafriendStorage *);
void hist_width(struct DatafriendDatabase *, uint32_t, bool);
void hist_geometry(struct DatafriendDatabase *, uint32_t, uint32_t, bool);
