#ifndef GENESIS_FILES_H
#define GENESIS_FILES_H

#include "genesis.h"

typedef enum {
  GENESIS_FILES_ERROR = -1,
  GENESIS_FILES_UNCHANGED,
  GENESIS_FILES_UPDATED,
  GENESIS_FILES_BUSY,
  GENESIS_FILES_CONFLICT
} GenesisFilesResult;

// Write the installed program to a new directory. Never overwrite an existing path.
bool genesis_files_export(DatafriendDatabase *program, const char *directory);

// Load a trusted source directory on the database thread. Leaves disk untouched.
GenesisFilesResult genesis_files_import(DatafriendDatabase *program, const char *directory);

#endif
