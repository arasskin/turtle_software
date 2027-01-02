#include "genesis_collaboration.h"
#include "datafriend_spaces.h"
#include "genesis_internal.h"
#include <stdlib.h>

typedef struct GenesisSourceCache {
  uint32_t entity;
  Collaboration *doc;
} GenesisSourceCache;

bool genesis_collaboration_bind(DatafriendDatabase *db, const GenesisDocument *files, size_t count) {
  if (!db || !files || !count || count > FileLimit) return false;
  uint32_t ids[FileLimit];
  bool entry = false;
  size_t bytes = 0;
  for (size_t i = 0; i < count; i++) {
    Collaboration *doc = files[i].document;
    ids[i] = collaboration_root(doc);
    if (!ids[i] || collaboration_database(doc) != db) return false;
    char *text = collaboration_text(doc);
    GenesisFile file = {files[i].name, text};
    bool valid = genesis_valid(&file, &bytes);
    free(text);
    if (!valid) return false;
    if (!strcmp(file.name, "main.c")) entry = true;
    for (size_t j = 0; j < i; j++)
      if (ids[i] == ids[j] || !strcmp(file.name, files[j].name)) return false;
  }
  if (!entry) return false;
  DatafriendMatch path = {datafriend_var(0), GENESIS_COLLABORATION_PATH, datafriend_var(1), true};
  DatafriendView *old = datafriend_query_once(db, (DatafriendQuerySpec){&path, 1, false});
  if (!old) return false;
  DatafriendEdit edit = {0};
  bool ok = datafriend_ensure_attribute(&edit, db,
                                        (DatafriendAttribute){.id = GENESIS_COLLABORATION_PATH,
                                                              .type = df_text_value,
                                                              .lifetime = df_persistent,
                                                              .distribution = df_local}) != 0;
  for (size_t i = 0; ok && i < datafriend_view_size(old); i++) {
    uint64_t key;
    if (!datafriend_view_at(old, i, &key)) {
      ok = false;
      break;
    }
    uint32_t id = (uint32_t)(key >> 32);
    size_t j = 0;
    while (j < count && ids[j] != id) ++j;
    if (j == count) ok = datafriend_unset(&edit, id, GENESIS_COLLABORATION_PATH);
  }
  datafriend_view_release(old);
  for (size_t i = 0; ok && i < count; i++)
    ok = datafriend_set(&edit, ids[i], GENESIS_COLLABORATION_PATH, datafriend_string_z(files[i].name));
  ok = ok && datafriend_edit_apply(db, &edit) == DF_OK;
  datafriend_edit_free(&edit);
  return ok;
}

static void genesis_collaboration_free(void *context) {
  GenesisSourceCache *cache = context;
  for (size_t i = 0; i < FileLimit; i++) collaboration_close(cache[i].doc);
  free(cache);
}

static GenesisSources *genesis_collaboration_snapshot(void *context, DatafriendDatabase *db,
                                                      DatafriendView *view) {
  GenesisSourceCache *cache = context;
  GenesisSources *s = calloc(1, sizeof(*s));
  if (!s) return NULL;
  for (size_t i = 0; i < datafriend_view_size(view); i++) {
    uint64_t key;
    if (!datafriend_view_at(view, i, &key)) goto fail;
    if ((uint32_t)key != GENESIS_COLLABORATION_PATH) continue;
    uint32_t id = (uint32_t)(key >> 32);
    DatafriendValue path, name;
    if (s->count >= FileLimit ||
        datafriend_view_get(view, id, GENESIS_COLLABORATION_PATH, &path) != DF_OK ||
        datafriend_view_get(view, id, COLLABORATION_DOCUMENT, &name) != DF_OK ||
        !datafriend_text_without_nul(path) || !datafriend_text_without_nul(name))
      goto fail;
    GenesisSourceCache *item = &cache[s->count];
    if (item->entity != id || !item->doc) {
      collaboration_close(item->doc);
      item->doc = collaboration_open(db, datafriend_value_text_z(name));
      item->entity = id;
    }
    if (!item->doc || collaboration_catch_up(item->doc) != COLLABORATION_OK ||
        collaboration_root(item->doc) != id)
      goto fail;
    GenesisFile file = {datafriend_value_text_z(path), collaboration_text(item->doc)};
    if (!genesis_valid(&file, &s->bytes) || genesis_source(s, file.name)) {
      free((void *)file.raw_source);
      goto fail;
    }
    GenesisFile *copy = &s->files[s->count++];
    *copy = (GenesisFile){strdup(file.name), file.raw_source};
    if (!copy->name) goto fail;
  }
  for (size_t i = s->count; i < FileLimit && cache[i].doc; i++) {
    collaboration_close(cache[i].doc);
    cache[i] = (GenesisSourceCache){0};
  }
  if (genesis_source(s, "main.c")) return s;
fail:
  genesis_free_sources(s);
  return NULL;
}

Genesis *genesis_collaboration_open(GenesisConfig config) {
  // Restrict wakeups to bound documents. Snapshots, checkout bookkeeping
  // and edits to other experiments leave the running program asleep.
  DatafriendMatch clauses[] = {{datafriend_var(0), GENESIS_COLLABORATION_PATH, datafriend_var(1), true},
                               {datafriend_var(0), COLLABORATION_DOCUMENT, datafriend_var(2), true},
                               {datafriend_var(0), COLLABORATION_TAIL, datafriend_var(3), true}};
  GenesisSourceCache *cache = calloc(FileLimit, sizeof(*cache));
  if (!cache) return NULL;
  return genesis_open_watched(
      config, (DatafriendQuerySpec){clauses, 3, false},
      (GenesisReader){cache, genesis_collaboration_snapshot, genesis_collaboration_free});
}
