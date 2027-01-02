#ifndef GENESIS_COLLABORATION_H
#define GENESIS_COLLABORATION_H
#include "collaboration.h"
#include "genesis.h"

#ifdef __cplusplus
extern "C" {
#endif
// Local path on a live document. No copy of its source is stored.
enum { GENESIS_COLLABORATION_PATH = 2020 };
typedef struct GenesisDocument {
  const char *name; // compiler path, for example "main.c"
  Collaboration *document;
} GenesisDocument;

// Replace one program's complete source membership in one edit. Documents
// belong to program. Handles are only borrowed for the duration of this call.
bool genesis_collaboration_bind(DatafriendDatabase *program, const GenesisDocument *files, size_t count);
// Use only trusted code. Peer edits can run as native code on the next frame.
// Same lifetime and frame API as genesis_open. No filesystem required.
Genesis *genesis_collaboration_open(GenesisConfig config);

#ifdef __cplusplus
}
#endif
#endif
