#ifndef CONTAINERS_RECORD_H
#define CONTAINERS_RECORD_H
/* Shared ordered-index vocabulary. Bounds are [low, high) when bounded.
 * The summary XORs the caller's fingerprints, independent of tree shape. */
#include "containers_base.h"
typedef struct ContainersRecord {
  uint64_t key, value, hash;
} ContainersRecord;
typedef struct ContainersRange {
  uint64_t low, high;
  bool bounded;
} ContainersRange;
typedef struct ContainersSummary {
  uint64_t count, hash;
} ContainersSummary;
#endif
