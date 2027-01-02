#pragma once
#include "genesis.h"

enum { FileLimit = 256, SourceLimit = 4 << 20 };
typedef struct {
  GenesisFile files[FileLimit];
  size_t count, bytes;
} GenesisSources;

typedef struct GenesisImage GenesisImage;
typedef struct {
  GenesisImage *image;
  void (*init)(Genesis *, DatafriendDatabase *);
  void (*frame)(const GenesisFrame *);
  void (*shutdown)(void);
} GenesisProgram;

// The compiler takes ownership of the snapshot in every case.
GenesisReload genesis_compile(GenesisProgram *program, GenesisSources *sources);
void genesis_unload(GenesisProgram *program);
void genesis_free_sources(GenesisSources *sources);
const char *genesis_source(const GenesisSources *sources, const char *name);
GenesisSources *genesis_snapshot(DatafriendView *view);

typedef struct {
  void *context;
  GenesisSources *(*snapshot)(void *, DatafriendDatabase *, DatafriendView *);
  void (*close)(void *);
} GenesisReader;

Genesis *genesis_open_watched(GenesisConfig config, DatafriendQuerySpec query, GenesisReader reader);
bool genesis_valid(const GenesisFile *file, size_t *bytes);
