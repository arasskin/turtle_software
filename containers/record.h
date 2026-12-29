#ifndef CT_RECORD_H
#define CT_RECORD_H
/* Shared ordered-index vocabulary. Bounds are [low, high) when bounded.
 * The summary XORs the caller's fingerprints, independent of tree shape. */
#include "base.h"
typedef struct ct_record {
  uint64_t key, value, hash;
} ct_record;
typedef struct ct_range {
  uint64_t low, high;
  bool bounded;
} ct_range;
typedef struct ct_summary {
  uint64_t count, hash;
} ct_summary;
#endif
