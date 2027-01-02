#ifndef COLLABORATION_H
#define COLLABORATION_H
#include "datafriend_db.h"
#include "fugue.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Collaboration Collaboration;
typedef enum CollaborationResult {
  COLLABORATION_OK,
  COLLABORATION_INVALID,
  COLLABORATION_STORAGE,
  COLLABORATION_STALE,
  COLLABORATION_MISSING,
  COLLABORATION_GENERATION_MISMATCH,
  COLLABORATION_ACTOR_CONFLICT,
  COLLABORATION_INVALID_LOG,
  COLLABORATION_CONFLICT,
  COLLABORATION_DIRTY,
  COLLABORATION_IO,
  COLLABORATION_UNRELATED
} CollaborationResult;

// Published attributes, available for inspection and subscriptions.
// TAIL changes on every successful edit, pull with new updates or reset.
typedef enum CollaborationAttribute {
  COLLABORATION_DOCUMENT = 2000,
  COLLABORATION_GENERATION = 2002,
  COLLABORATION_ACTOR,
  COLLABORATION_SEED,
  COLLABORATION_TAIL,
  COLLABORATION_COUNT,
  COLLABORATION_PREVIOUS,
  COLLABORATION_SIZE,
  COLLABORATION_CHECKSUM,
  COLLABORATION_PAYLOAD,
  COLLABORATION_NEXT_PART,
  COLLABORATION_OWNER,
  COLLABORATION_HEAD,
  COLLABORATION_VERSION_TEXT,
  COLLABORATION_PARENT,
  COLLABORATION_SECOND_PARENT,
  // The following fields are local, never published.
  COLLABORATION_FILE_PATH,
  COLLABORATION_FILE_DOCUMENT,
  COLLABORATION_FILE_BASE,
  // Database-wide publication policy on entity zero. 2020 is the Genesis path.
  COLLABORATION_SHARING_MODE = 2021,
  COLLABORATION_WITHDRAWING
} CollaborationAttribute;

// Install the schema on a scoped mirror before applying published deltas.
// Creation and join install it automatically on the writing database.
bool collaboration_ensure(DatafriendDatabase *db);

// Borrow scoped Datafriend databases. Serialize access on their owner thread.
// Document names and generations are nonempty strings of up to 255 bytes. Each publisher
// supplies a unique actor in 1..INT64_MAX. Open restores it from local facts.
Collaboration *collaboration_create(DatafriendDatabase *db, const char *document, uint64_t actor,
                                    const char *generation, const char *seed);
Collaboration *collaboration_join(DatafriendDatabase *db, const char *document, uint64_t actor,
                                  DatafriendDatabase *peer);
Collaboration *collaboration_open(DatafriendDatabase *db, const char *document);
void collaboration_close(Collaboration *doc);
// Adopt commits to the same document made through other handles. Replay
// only the missing suffix when possible. No writes or network operations.
CollaborationResult collaboration_catch_up(Collaboration *doc);
DatafriendDatabase *collaboration_database(const Collaboration *doc);
uint32_t collaboration_root(const Collaboration *doc); // local ID, zero when stale

// Each operation commits at most one Datafriend edit. Reopen a stale handle.
CollaborationResult collaboration_edit(Collaboration *doc, const FugueEdit *edits, size_t count);
CollaborationResult collaboration_pull(Collaboration *doc, DatafriendDatabase *peer);
char *collaboration_text(const Collaboration *doc);             // free() the result
const char *collaboration_generation(const Collaboration *doc); // borrowed
size_t collaboration_update_count(const Collaboration *doc);

// Explicit generation boundaries. Compact reseeds the current text and
// removes the old local log. Rejoin requires identical visible text.
CollaborationResult collaboration_compact(Collaboration *doc, const char *fresh_generation);
CollaborationResult collaboration_rejoin(Collaboration *doc, DatafriendDatabase *peer);

#ifdef __cplusplus
}
#endif
#endif
