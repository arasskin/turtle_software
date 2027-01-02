#ifndef FUGUE_H
#define FUGUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A single-writer replica of one generation of a plain UTF-8 document.
// Every replica starts with identical seed bytes. The caller routes packets
// by document and generation and assigns distinct, nonzero writer IDs.
typedef struct Fugue Fugue;
typedef struct FugueUpdate {
  const uint8_t *data;
  size_t size;
} FugueUpdate;

typedef struct FugueEdit {
  size_t at, remove;  // UTF-8 byte positions at code point boundaries
  const char *insert; // NUL-terminated, use "" for a deletion
} FugueEdit;

typedef struct FugueLimits {
  size_t memory, packet, pending; // zero selects 256 MiB, 16 MiB, 65536 respectively
} FugueLimits;

typedef enum FugueError {
  FUGUE_OK,
  FUGUE_INVALID,
  FUGUE_INCOMPLETE,
  FUGUE_CONFLICT,
  FUGUE_LIMIT,
  FUGUE_NOMEM
} FugueError;

bool fugue_valid_text(const char *text);
Fugue *fugue_open(uint64_t actor, const char *seed);
Fugue *fugue_open_with_limits(uint64_t actor, const char *seed, FugueLimits limits);
void fugue_close(Fugue *doc);

// All edits use original coordinates, sorted by strictly increasing start
// with no overlap. One atomic update, borrowed until close. NULL data on error.
FugueUpdate fugue_edit(Fugue *doc, const FugueEdit *edits, size_t count);
FugueUpdate fugue_splice(Fugue *doc, size_t at, size_t remove, const char *insert);

// Copies the packet. Duplicates succeed. Dependencies may arrive later.
// An update rejected during deferred validation increments fugue_rejected.
// Check it after receive when replaying a log or accepting peer data.
bool fugue_receive(Fugue *doc, FugueUpdate update);
FugueError fugue_error(const Fugue *doc); // last edit or receive
size_t fugue_rejected(const Fugue *doc);  // deferred rejections only
bool fugue_complete(const Fugue *doc);    // no pending dependencies
char *fugue_text(const Fugue *doc);       // free() result, NULL on incomplete or allocation failure

// Integrated packets in replay order, excluding the seed. Borrowed until close.
// To resume a writer replay its entire history before making local edits.
size_t fugue_update_count(const Fugue *doc);
FugueUpdate fugue_update_at(const Fugue *doc, size_t index);
size_t fugue_memory(const Fugue *doc); // retained bytes excluding allocator overhead
#ifdef __cplusplus
}
#endif
#endif
