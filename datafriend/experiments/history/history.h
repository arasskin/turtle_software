#pragma once
#include <stdbool.h>
#include <stdint.h>
struct df_database;
struct df_store;
struct ct_map;
extern bool hist_on;
extern uint64_t hist_parent, hist_seq;
extern uint32_t hist_actor;
static inline uint64_t hist_merge(uint64_t a, uint64_t b) {
  return !a ? b : !b || a == b ? a : UINT64_MAX;
}
void hist_start(void);
void hist_phase(unsigned);
void hist_begin(struct df_store *, struct ct_map *, uint64_t);
void hist_finish(bool);
void hist_stop(struct df_database *);
void hist_width(struct df_store *, uint32_t, bool);
void hist_geometry(struct df_store *, uint32_t, uint32_t, bool);
