#ifndef COLLABORATION_INTERNAL_H
#define COLLABORATION_INTERNAL_H
#include "collaboration.h"

bool collaboration_distribution(DatafriendDatabase *, DatafriendEdit *, DatafriendDistribution);
typedef bool (*CollaborationBind)(DatafriendDatabase *, DatafriendEdit *, uint32_t, void *);
Collaboration *collaboration_create_with(DatafriendDatabase *, const char *, uint64_t, const char *,
                                         const char *, CollaborationBind, void *);
uint32_t collaboration_ref(DatafriendDatabase *, uint32_t, uint32_t);
uint32_t collaboration_blob(DatafriendDatabase *, DatafriendEdit *, uint32_t, uint32_t, const uint8_t *,
                            size_t);
uint8_t *collaboration_read_blob(DatafriendDatabase *, uint32_t, uint32_t, size_t *);
CollaborationResult collaboration_commit(Collaboration *, const FugueEdit *, size_t, DatafriendEdit *);

// Shared text operations used by both adapters.
bool collaboration_markers(const char *);
CollaborationResult collaboration_merge_text(const char *base, const char *live, const char *incoming,
                                             char **merged, char **preview);
CollaborationResult collaboration_patch(Collaboration *, const char *live, const char *next,
                                        DatafriendEdit *);
CollaborationResult collaboration_checkout_commit(Collaboration *, const char *, const char *,
                                                  const char *, char **, DatafriendEdit *);
CollaborationResult collaboration_checkout_read(Collaboration *, const char *, const char *, char **);
CollaborationResult collaboration_files_bound(Collaboration *, const char *, char *);
#endif
