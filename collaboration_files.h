#ifndef COLLABORATION_FILES_H
#define COLLABORATION_FILES_H
#include "collaboration.h"

#ifdef __cplusplus
extern "C" {
#endif

// POSIX adapter. Parent directories must already exist. Only the binding and
// its last exchanged text are local. The document itself can have many writers.
Collaboration *collaboration_files_track(DatafriendDatabase *db, const char *document, uint64_t actor,
                                         const char *generation, const char *path);
CollaborationResult collaboration_files_checkout(Collaboration *doc, const char *new_path);
// Attach an existing file only if its bytes exactly match the live document.
CollaborationResult collaboration_files_attach(Collaboration *doc, const char *path);
// Save never rewrites the file. Refresh refuses unsaved changes. On conflict,
// save leaves both versions intact and optionally returns a free()-owned preview.
CollaborationResult collaboration_files_save(Collaboration *doc, const char *path, char **preview);
CollaborationResult collaboration_files_refresh(Collaboration *doc, const char *path);
// After review, use the entire edited file as the resolution only if live text
// still equals the reviewed text.
CollaborationResult collaboration_files_resolve(Collaboration *doc, const char *path,
                                                const char *expected_live);
#ifdef __cplusplus
}
#endif
#endif
