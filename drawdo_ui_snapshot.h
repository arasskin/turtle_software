#ifndef DRAWDO_UI_SNAPSHOT_H
#define DRAWDO_UI_SNAPSHOT_H
#include "datafriend_db.h"
#include <stdio.h>

/* Same-machine development handoff. Save every transient fact. Restore
 * in one edit, optionally skipping facts invalidated by the new process. */
bool drawdo_ui_snapshot_write(FILE *, DatafriendDatabase *);
bool drawdo_ui_snapshot_read(FILE *, DatafriendDatabase *,
                      bool (*accept)(uint32_t entity, uint32_t attribute, DatafriendSlice value));
#endif
