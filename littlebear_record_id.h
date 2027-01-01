#ifndef LITTLEBEAR_RECORD_ID_H
#define LITTLEBEAR_RECORD_ID_H
#include "containers_base.h"

/* The server and client must select the same protocol at build time.
 * A primary alone denotes (primary, 0). All 2^64 member IDs are usable.
 * Only IDs and bounds are wide. Counts, hashes and file locations stay u64. */
#ifdef LB_MEMBER_IDS
typedef __uint128_t LittlebearRecordId __attribute__((aligned(8)));
static inline LittlebearRecordId littlebear_pair(uint64_t primary, uint64_t member) {
  return ((LittlebearRecordId)primary << 64) | member;
}
#else
typedef uint64_t LittlebearRecordId;
#endif
#endif
