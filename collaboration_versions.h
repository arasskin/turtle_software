#ifndef COLLABORATION_VERSIONS_H
#define COLLABORATION_VERSIONS_H
#include "collaboration.h"

#ifdef __cplusplus
extern "C" {
#endif

// Version handles are local Datafriend entities. Zero denotes no version.
typedef uint32_t CollaborationVersion;
CollaborationVersion collaboration_versions_head(const Collaboration *doc);
CollaborationVersion collaboration_versions_snapshot(Collaboration *doc);
char *collaboration_versions_text(DatafriendDatabase *db, CollaborationVersion id);
Collaboration *collaboration_versions_fork(DatafriendDatabase *db, CollaborationVersion from,
                                           const char *document, uint64_t actor, const char *generation);

// Snapshot the target first. On conflict, the optional preview is caller-owned.
// Resolution names both reviewed parents so a later head cannot be overwritten.
CollaborationResult collaboration_versions_merge(Collaboration *target, CollaborationVersion source,
                                                 char **preview);
CollaborationResult collaboration_versions_resolve(Collaboration *target,
                                                   CollaborationVersion expected_head,
                                                   CollaborationVersion source, const char *resolution);
#ifdef __cplusplus
}
#endif
#endif
