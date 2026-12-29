#ifndef DRAWDO_SNAPSHOT_H
#define DRAWDO_SNAPSHOT_H
#include "datafriend/db.h"
#include <stdio.h>

/* Same-machine development handoff. Save every transient fact. Restore
 * in one edit, optionally skipping facts invalidated by the new process. */
bool drawdo_snapshot_write(FILE *, df_store *);
bool drawdo_snapshot_read(FILE *, df_store *,
                      bool (*accept)(uint32_t entity, uint32_t attribute, df_slice value));
#endif
