#include "genesis_internal.h"
#include "datafriend_spaces.h"
#include <stdlib.h>

enum { Name = 1, Body };
static const DatafriendAttribute schema[] = {
    {.id = Name, .type = df_text_value, .lifetime = df_persistent, .distribution = df_local},
    {.id = Body, .type = df_text_value, .lifetime = df_persistent, .distribution = df_local},
};

const char *genesis_source(const GenesisSources *sources, const char *name) {
  for (size_t i = 0; i < sources->count; ++i)
    if (!strcmp(sources->files[i].name, name)) return sources->files[i].raw_source;
  return NULL;
}

void genesis_free_sources(GenesisSources *sources) {
  if (!sources) return;
  for (size_t i = 0; i < sources->count; ++i) {
    free((void *)sources->files[i].name);
    free((void *)sources->files[i].raw_source);
  }
  free(sources);
}

static bool genesis_valid(const GenesisFile *f, size_t *bytes) {
  if (!f->name || !*f->name || !f->raw_source || *f->name == '/' || strstr(f->name, "..")) return false;
  size_t length = strlen(f->name);
  if (length > 255 || length + 2 > SourceLimit - *bytes) return false;
  *bytes += length + 2;
  length = strlen(f->raw_source);
  if (length > SourceLimit - *bytes) return false;
  *bytes += length;
  return true;
}

static const char *genesis_text(DatafriendView *v, uint32_t id, unsigned attr) {
  DatafriendValue value;
  if (datafriend_view_get(v, id, attr, &value) != DF_OK || !datafriend_text_without_nul(value)) return NULL;
  return datafriend_value_text_z(value);
}

// Copy before entering the compiler. A program can edit its own next revision.
GenesisSources *genesis_snapshot(DatafriendView *view) {
  GenesisSources *s = calloc(1, sizeof *s);
  if (!s) return NULL;
  size_t bodies = 0;
  for (size_t i = 0; i < datafriend_view_size(view); ++i) {
    uint64_t key;
    if (!datafriend_view_at(view, i, &key)) goto fail;
    if ((uint32_t)key == Body) ++bodies;
    if ((uint32_t)key != Name) continue;
    uint32_t id = key >> 32;
    GenesisFile f = {genesis_text(view, id, Name), genesis_text(view, id, Body)};
    if (s->count == FileLimit || !genesis_valid(&f, &s->bytes) || genesis_source(s, f.name)) goto fail;
    GenesisFile *copy = &s->files[s->count++];
    *copy = (GenesisFile){strdup(f.name), strdup(f.raw_source)};
    if (!copy->name || !copy->raw_source) goto fail;
  }
  if (bodies == s->count && genesis_source(s, "main.c")) return s;
fail:
  genesis_free_sources(s);
  return NULL;
}

char *genesis_read_source(DatafriendDatabase *program, const char *name) {
  if (!program || !name) return NULL;
  DatafriendView *view = datafriend_query_once(program, (DatafriendQuerySpec){.all = true});
  if (!view) return NULL;
  char *copy = NULL;
  for (size_t i = 0; i < datafriend_view_size(view); ++i) {
    uint64_t key;
    if (!datafriend_view_at(view, i, &key)) break;
    if ((uint32_t)key != Name) continue;
    uint32_t id = key >> 32;
    const char *path = genesis_text(view, id, Name);
    if (path && !strcmp(path, name)) {
      const char *body = genesis_text(view, id, Body);
      if (body) copy = strdup(body);
      break;
    }
  }
  datafriend_view_release(view);
  return copy;
}

bool genesis_write_program(DatafriendDatabase *db, const GenesisFile *files, size_t count) {
  if (!db || !files || !count || count > FileLimit) return false;
  bool entry = false;
  size_t bytes = 0;
  for (size_t i = 0; i < count; ++i) {
    if (!genesis_valid(files + i, &bytes)) return false;
    if (!strcmp(files[i].name, "main.c")) entry = true;
    for (size_t j = 0; j < i; ++j)
      if (!strcmp(files[i].name, files[j].name)) return false;
  }
  if (!entry) return false;
  DatafriendView *view = datafriend_query_once(db, (DatafriendQuerySpec){.all = true});
  if (!view) return false;
  DatafriendEdit edit = {0};
  uint32_t ids[FileLimit] = {0};
  bool ok = datafriend_ensure_schema(&edit, db, schema, 2);
  for (size_t i = 0; ok && i < datafriend_view_size(view); ++i) {
    uint64_t key;
    if (!datafriend_view_at(view, i, &key)) {
      ok = false;
      break;
    }
    if ((uint32_t)key != Name) continue;
    uint32_t id = key >> 32;
    const char *name = genesis_text(view, id, Name);
    if (!name) {
      ok = false;
      break;
    }
    size_t j = 0;
    while (j < count && strcmp(files[j].name, name))
      ++j;
    if (j == count || ids[j])
      ok = datafriend_unset(&edit, id, Name) && datafriend_unset(&edit, id, Body);
    else
      ids[j] = id;
  }
  datafriend_view_release(view);
  for (size_t i = 0; ok && i < count; ++i) {
    uint32_t id = ids[i] ? ids[i] : datafriend_edit_create_entity(&edit, db);
    ok = id && datafriend_set(&edit, id, Name, datafriend_string_z(files[i].name)) &&
         datafriend_set(&edit, id, Body, datafriend_string_z(files[i].raw_source));
  }
  ok = ok && datafriend_edit_apply(db, &edit) == DF_OK;
  datafriend_edit_free(&edit);
  return ok;
}
