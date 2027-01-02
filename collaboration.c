#include "collaboration_internal.h"
#include "datafriend_spaces.h"
#include <stdlib.h>
#include <string.h>

enum {
  COLLABORATION_NAME_BYTES = 256,
  COLLABORATION_PART_BYTES = 48 * 1024,
  COLLABORATION_MAX_BYTES = 16 * 1024 * 1024,
  COLLABORATION_MAX_UPDATES = 1024 * 1024
};

#define COLLABORATION_FIELD(name, kind)                                                                 \
  {.id = COLLABORATION_##name, .type = kind, .lifetime = df_persistent, .distribution = df_published}
static const DatafriendAttribute collaboration_schema[] = {
    COLLABORATION_FIELD(DOCUMENT, df_text_value),
    COLLABORATION_FIELD(GENERATION, df_text_value),
    COLLABORATION_FIELD(ACTOR, df_integer_value),
    COLLABORATION_FIELD(SEED, df_reference),
    COLLABORATION_FIELD(TAIL, df_reference),
    COLLABORATION_FIELD(COUNT, df_integer_value),
    COLLABORATION_FIELD(PREVIOUS, df_reference),
    COLLABORATION_FIELD(SIZE, df_integer_value),
    COLLABORATION_FIELD(CHECKSUM, df_integer_value),
    COLLABORATION_FIELD(PAYLOAD, df_binary),
    COLLABORATION_FIELD(NEXT_PART, df_reference),
    COLLABORATION_FIELD(OWNER, df_reference),
    COLLABORATION_FIELD(HEAD, df_reference),
    COLLABORATION_FIELD(VERSION_TEXT, df_reference),
    COLLABORATION_FIELD(PARENT, df_reference),
    COLLABORATION_FIELD(SECOND_PARENT, df_reference),
    {.id = COLLABORATION_FILE_PATH, .type = df_text_value, .distribution = df_local},
    {.id = COLLABORATION_FILE_DOCUMENT, .type = df_reference, .distribution = df_local},
    {.id = COLLABORATION_FILE_BASE, .type = df_text_value, .distribution = df_local},
    {.id = COLLABORATION_SHARING_MODE, .type = df_integer_value, .distribution = df_local},
    {.id = COLLABORATION_WITHDRAWING, .type = df_integer_value, .distribution = df_local}};
#undef COLLABORATION_FIELD

static bool collaboration_ensure_edit(DatafriendDatabase *db, DatafriendEdit *edit) {
  return db && datafriend_ensure_schema(edit, db, collaboration_schema,
                                        sizeof(collaboration_schema) / sizeof(*collaboration_schema));
}
bool collaboration_ensure(DatafriendDatabase *db) {
  DatafriendEdit edit = {0};
  bool ok = collaboration_ensure_edit(db, &edit) && datafriend_edit_apply(db, &edit) == DF_OK;
  datafriend_edit_free(&edit);
  return ok;
}

// Change only the collaboration columns that can be shared. Paths, checkout
// bases, publisher state and application-specific columns keep their policies.
bool collaboration_distribution(DatafriendDatabase *db, DatafriendEdit *edit, DatafriendDistribution policy) {
  for (size_t i = 0; i < sizeof(collaboration_schema) / sizeof(*collaboration_schema); ++i) {
    const DatafriendAttribute *a = &collaboration_schema[i];
    if (a->distribution != df_published) continue;
    uint32_t row = datafriend_attribute_entity(db, a->id);
    if (!row || !datafriend_set(edit, row, DF_ATTRIBUTE_DISTRIBUTION, datafriend_int(policy))) return false;
  }
  return true;
}

// A log belongs to exactly one publisher. References have meaning only in
// its database. The empty log's tail is the seed itself.
typedef struct CollaborationLog {
  char generation[COLLABORATION_NAME_BYTES];
  uint64_t actor;
  uint32_t root, seed, tail;
  size_t count;
} CollaborationLog;

struct Collaboration {
  DatafriendDatabase *db;
  char document[COLLABORATION_NAME_BYTES];
  CollaborationLog log, seen;
  char *seed;
  Fugue *replica;
};

static bool collaboration_name(const char *s) { return s && *s && strlen(s) < COLLABORATION_NAME_BYTES; }
static bool collaboration_number(DatafriendDatabase *db, uint32_t e, uint32_t a, int64_t *out) {
  DatafriendValue v;
  return datafriend_get_fresh(db, e, a, &v) == DF_OK && datafriend_value_int(v, out) == DF_OK;
}
uint32_t collaboration_ref(DatafriendDatabase *db, uint32_t e, uint32_t a) {
  DatafriendValue v;
  uint32_t ref;
  return datafriend_get_fresh(db, e, a, &v) == DF_OK && datafriend_value_entity(v, &ref) == DF_OK ? ref
                                                                                                  : 0;
}
static bool collaboration_absent(DatafriendDatabase *db, uint32_t e, uint32_t a) {
  DatafriendValue v;
  return datafriend_get_fresh(db, e, a, &v) == DF_ABSENT;
}

static CollaborationResult collaboration_lookup(DatafriendDatabase *db, const char *key,
                                                CollaborationLog *log) {
  if (!db || !collaboration_name(key)) return COLLABORATION_INVALID;
  DatafriendMatch match[] = {
      {datafriend_var(0), COLLABORATION_DOCUMENT, datafriend_string_z(key), true}};
  DatafriendView *view = datafriend_query_once(db, (DatafriendQuerySpec){match, 1, false});
  if (!view) return COLLABORATION_STORAGE;
  size_t n = datafriend_view_size(view);
  uint64_t k = 0;
  if (n == 1) datafriend_view_at(view, 0, &k);
  datafriend_view_release(view);
  if (!n) return COLLABORATION_MISSING;
  uint32_t root = (uint32_t)(k >> 32);
  if (!root || n != 1) return COLLABORATION_INVALID_LOG;
  *log = (CollaborationLog){.root = root};
  DatafriendValue v;
  int64_t actor, count;
  if (!collaboration_number(db, root, COLLABORATION_ACTOR, &actor) || actor <= 0 ||
      !collaboration_number(db, root, COLLABORATION_COUNT, &count) || count < 0 ||
      count > COLLABORATION_MAX_UPDATES ||
      datafriend_get_fresh(db, root, COLLABORATION_GENERATION, &v) != DF_OK ||
      !datafriend_text_without_nul(v) || !datafriend_size(v) ||
      datafriend_size(v) >= sizeof(log->generation) ||
      datafriend_read(v, 0, log->generation, datafriend_size(v)) != DF_OK)
    return COLLABORATION_INVALID_LOG;
  log->actor = (uint64_t)actor;
  log->count = (size_t)count;
  log->seed = collaboration_ref(db, root, COLLABORATION_SEED);
  log->tail = collaboration_ref(db, root, COLLABORATION_TAIL);
  if (!log->seed || !log->tail || (log->tail == log->seed) != (count == 0))
    return COLLABORATION_INVALID_LOG;
  return COLLABORATION_OK;
}

static int64_t collaboration_checksum(const void *bytes, size_t size) {
  return (int64_t)(datafriend_hash_bytes(bytes, size) & INT64_MAX);
}
// Store the common one-part case directly on the record. The size controls
// the exact number and lengths of parts, including a single empty seed.
uint32_t collaboration_blob(DatafriendDatabase *db, DatafriendEdit *edit, uint32_t root,
                            uint32_t previous, const uint8_t *bytes, size_t size) {
  if (size > COLLABORATION_MAX_BYTES) return 0;
  uint32_t first = datafriend_edit_create_entity(edit, db);
  if (!first || !datafriend_set(edit, first, COLLABORATION_SIZE, datafriend_int((int64_t)size)) ||
      !datafriend_set(edit, first, COLLABORATION_CHECKSUM,
                      datafriend_int(collaboration_checksum(bytes, size))) ||
      (previous && !datafriend_set(edit, first, COLLABORATION_PREVIOUS, datafriend_entity(previous))))
    return 0;
  uint32_t part = first;
  for (;;) {
    size_t n = size > COLLABORATION_PART_BYTES ? COLLABORATION_PART_BYTES : size;
    if (!datafriend_set(edit, part, COLLABORATION_OWNER, datafriend_entity(root)) ||
        !datafriend_set(edit, part, COLLABORATION_PAYLOAD, datafriend_bytes_value(bytes, n)))
      return 0;
    if (n == size) return first;
    uint32_t next = datafriend_edit_create_entity(edit, db);
    if (!next || !datafriend_set(edit, part, COLLABORATION_NEXT_PART, datafriend_entity(next))) return 0;
    part = next;
    bytes += n;
    size -= n;
  }
}
uint8_t *collaboration_read_blob(DatafriendDatabase *db, uint32_t root, uint32_t part, size_t *size) {
  int64_t length, checksum;
  if (!collaboration_number(db, part, COLLABORATION_SIZE, &length) || length < 0 ||
      length > COLLABORATION_MAX_BYTES ||
      !collaboration_number(db, part, COLLABORATION_CHECKSUM, &checksum))
    return NULL;
  *size = (size_t)length;
  uint8_t *bytes = malloc(*size + 1);
  if (!bytes) return NULL;
  size_t off = 0;
  for (;;) {
    DatafriendValue v;
    size_t n = *size - off;
    if (n > COLLABORATION_PART_BYTES) n = COLLABORATION_PART_BYTES;
    if (collaboration_ref(db, part, COLLABORATION_OWNER) != root ||
        datafriend_get_fresh(db, part, COLLABORATION_PAYLOAD, &v) != DF_OK ||
        datafriend_value_type(v) != df_binary || datafriend_size(v) != n ||
        (n && datafriend_read(v, 0, bytes + off, n) != DF_OK))
      break;
    off += n;
    if (off == *size) {
      if (!collaboration_absent(db, part, COLLABORATION_NEXT_PART) ||
          collaboration_checksum(bytes, *size) != checksum)
        break;
      bytes[*size] = 0;
      return bytes;
    }
    part = collaboration_ref(db, part, COLLABORATION_NEXT_PART);
    if (!part) break;
  }
  free(bytes);
  return NULL;
}
static char *collaboration_seed(DatafriendDatabase *db, const CollaborationLog *log) {
  if (!collaboration_absent(db, log->seed, COLLABORATION_PREVIOUS)) return NULL;
  size_t n;
  uint8_t *bytes = collaboration_read_blob(db, log->root, log->seed, &n);
  if (bytes && memchr(bytes, 0, n)) {
    free(bytes);
    return NULL;
  }
  return (char *)bytes;
}

// Walk backward to the last observed tail, then deliver in causal order.
// An incomplete or inconsistent published snapshot never gets committed.
static CollaborationResult collaboration_replay(Fugue *replica, DatafriendDatabase *db,
                                                const CollaborationLog *log, size_t skip,
                                                uint32_t base) {
  if (skip > log->count) return COLLABORATION_INVALID_LOG;
  size_t n = log->count - skip;
  uint32_t *ids = n ? malloc(n * sizeof(*ids)) : NULL;
  if (n && !ids) return COLLABORATION_STORAGE;
  uint32_t id = log->tail;
  CollaborationResult result = COLLABORATION_INVALID_LOG;
  for (size_t i = n; i; i--) {
    if (!id || id == log->seed) goto done;
    ids[i - 1] = id;
    id = collaboration_ref(db, id, COLLABORATION_PREVIOUS);
  }
  if (id != base) goto done;
  for (size_t i = 0; i < n; i++) {
    size_t size;
    uint8_t *bytes = collaboration_read_blob(db, log->root, ids[i], &size);
    if (!bytes) goto done;
    bool ok = fugue_receive(replica, (FugueUpdate){bytes, size});
    free(bytes);
    if (!ok && fugue_error(replica) == FUGUE_CONFLICT) result = COLLABORATION_ACTOR_CONFLICT;
    if (!ok || !fugue_complete(replica) || fugue_rejected(replica)) goto done;
  }
  result = COLLABORATION_OK;
done:
  free(ids);
  return result;
}
static Fugue *collaboration_restore(DatafriendDatabase *db, const CollaborationLog *log, uint64_t actor,
                                    const char *seed) {
  Fugue *replica = fugue_open(actor, seed);
  if (replica && (collaboration_replay(replica, db, log, 0, log->seed) != COLLABORATION_OK ||
                  fugue_update_count(replica) != log->count)) {
    fugue_close(replica);
    return NULL;
  }
  return replica;
}

// Clear only this library's fields on the outgoing generation's parts.
static bool collaboration_retire(Collaboration *d, DatafriendEdit *edit) {
  DatafriendMatch m = {datafriend_var(0), COLLABORATION_OWNER, datafriend_entity(d->log.root), true};
  DatafriendView *view = datafriend_query_once(d->db, (DatafriendQuerySpec){&m, 1, false});
  if (!view) return false;
  bool ok = true;
  for (size_t i = 0; ok && i < datafriend_view_size(view); i++) {
    uint64_t key = 0;
    ok = datafriend_view_at(view, i, &key) != NULL;
    for (uint32_t a = COLLABORATION_PREVIOUS; ok && a <= COLLABORATION_OWNER; a++)
      ok = datafriend_unset(edit, (uint32_t)(key >> 32), a);
  }
  datafriend_view_release(view);
  return ok;
}
static bool collaboration_append(DatafriendDatabase *db, DatafriendEdit *edit, CollaborationLog *log,
                                 Fugue *replica) {
  size_t n = fugue_update_count(replica);
  if (n > COLLABORATION_MAX_UPDATES) return false;
  for (; log->count < n; log->count++) {
    FugueUpdate u = fugue_update_at(replica, log->count);
    log->tail = collaboration_blob(db, edit, log->root, log->tail, u.data, u.size);
    if (!log->tail) return false;
  }
  return datafriend_set(edit, log->root, COLLABORATION_TAIL, datafriend_entity(log->tail)) &&
         datafriend_set(edit, log->root, COLLABORATION_COUNT, datafriend_int((int64_t)n));
}
// Creation, join and a coordinated change of generation use the same atomic
// installation. The old replica stays available until apply succeeds.
static bool collaboration_install(Collaboration *d, const char *generation, char *seed, Fugue *replica,
                                  CollaborationBind bind, void *context) {
  DatafriendEdit edit = {0};
  CollaborationLog log = {.actor = d->log.actor, .root = d->log.root};
  strcpy(log.generation, generation);
  bool ok;
  if (!log.root) {
    ok = collaboration_ensure_edit(d->db, &edit);
    log.root = datafriend_edit_create_entity(&edit, d->db);
    ok = ok && log.root &&
         datafriend_set(&edit, log.root, COLLABORATION_DOCUMENT, datafriend_string_z(d->document)) &&
         datafriend_set(&edit, log.root, COLLABORATION_ACTOR, datafriend_int((int64_t)log.actor));
  } else
    ok = collaboration_retire(d, &edit);
  if (ok)
    log.seed = log.tail =
        collaboration_blob(d->db, &edit, log.root, 0, (const uint8_t *)seed, strlen(seed));
  ok = ok && log.seed &&
       datafriend_set(&edit, log.root, COLLABORATION_SEED, datafriend_entity(log.seed)) &&
       datafriend_set(&edit, log.root, COLLABORATION_GENERATION, datafriend_string_z(generation)) &&
       collaboration_append(d->db, &edit, &log, replica) &&
       (!bind || bind(d->db, &edit, log.root, context)) && datafriend_edit_apply(d->db, &edit) == DF_OK;
  datafriend_edit_free(&edit);
  if (!ok) return false;
  free(d->seed);
  fugue_close(d->replica);
  d->log = log;
  d->seed = seed;
  d->replica = replica;
  d->seen = (CollaborationLog){0};
  return true;
}

static Collaboration *collaboration_alloc(DatafriendDatabase *db, const char *key, uint64_t actor) {
  if (!db || !actor || actor > INT64_MAX || !collaboration_name(key)) return NULL;
  Collaboration *d = calloc(1, sizeof(*d));
  if (d) {
    d->db = db;
    d->log.actor = actor;
    strcpy(d->document, key);
  }
  return d;
}
void collaboration_close(Collaboration *d) {
  if (!d) return;
  free(d->seed);
  fugue_close(d->replica);
  free(d);
}
Collaboration *collaboration_open(DatafriendDatabase *db, const char *key) {
  CollaborationLog log;
  if (collaboration_lookup(db, key, &log) != COLLABORATION_OK) return NULL;
  Collaboration *d = collaboration_alloc(db, key, log.actor);
  if (!d) return NULL;
  d->log = log;
  d->seed = collaboration_seed(db, &log);
  if (d->seed) d->replica = collaboration_restore(db, &log, log.actor, d->seed);
  if (d->replica) return d;
  collaboration_close(d);
  return NULL;
}
Collaboration *collaboration_create(DatafriendDatabase *db, const char *key, uint64_t actor,
                                    const char *generation, const char *seed) {
  return collaboration_create_with(db, key, actor, generation, seed, NULL, NULL);
}
Collaboration *collaboration_create_with(DatafriendDatabase *db, const char *key, uint64_t actor,
                                         const char *generation, const char *seed,
                                         CollaborationBind bind, void *context) {
  CollaborationLog existing;
  if (!collaboration_name(generation) || !seed || strlen(seed) > COLLABORATION_MAX_BYTES ||
      collaboration_lookup(db, key, &existing) != COLLABORATION_MISSING)
    return NULL;
  Collaboration *d = collaboration_alloc(db, key, actor);
  if (!d) return NULL;
  char *copy = malloc(strlen(seed) + 1);
  if (copy) strcpy(copy, seed);
  Fugue *replica = fugue_open(actor, seed);
  if (copy && replica && collaboration_install(d, generation, copy, replica, bind, context)) return d;
  free(copy);
  fugue_close(replica);
  collaboration_close(d);
  return NULL;
}
static bool collaboration_current(const Collaboration *d) {
  return d && d->replica && collaboration_ref(d->db, d->log.root, COLLABORATION_TAIL) == d->log.tail;
}
DatafriendDatabase *collaboration_database(const Collaboration *d) { return d ? d->db : NULL; }
uint32_t collaboration_root(const Collaboration *d) {
  return collaboration_current(d) ? d->log.root : 0;
}
CollaborationResult collaboration_catch_up(Collaboration *d) {
  if (!d) return COLLABORATION_INVALID;
  if (collaboration_current(d)) return COLLABORATION_OK;
  CollaborationLog log;
  CollaborationResult status = collaboration_lookup(d->db, d->document, &log);
  if (status != COLLABORATION_OK) return status;
  if (log.root != d->log.root || log.actor != d->log.actor) return COLLABORATION_STALE;
  if (d->replica && log.seed == d->log.seed && !strcmp(log.generation, d->log.generation)) {
    status = collaboration_replay(d->replica, d->db, &log, d->log.count, d->log.tail);
    if (status == COLLABORATION_OK && fugue_update_count(d->replica) == log.count) {
      d->log = log;
      return COLLABORATION_OK;
    }
    // A rejected suffix may have changed the cache. Never expose a partial replay.
    fugue_close(d->replica);
    d->replica = NULL;
  }
  char *seed = collaboration_seed(d->db, &log);
  Fugue *next = seed ? collaboration_restore(d->db, &log, log.actor, seed) : NULL;
  if (!next) {
    free(seed);
    return COLLABORATION_INVALID_LOG;
  }
  free(d->seed);
  fugue_close(d->replica);
  d->seed = seed;
  d->replica = next;
  d->log = log;
  d->seen = (CollaborationLog){0};
  return COLLABORATION_OK;
}

char *collaboration_text(const Collaboration *d) {
  return collaboration_current(d) ? fugue_text(d->replica) : NULL;
}
const char *collaboration_generation(const Collaboration *d) {
  return collaboration_current(d) ? d->log.generation : NULL;
}
size_t collaboration_update_count(const Collaboration *d) {
  return collaboration_current(d) ? d->log.count : 0;
}

// The replica is a cache. An unsuccessful import or write restores the
// committed prefix. If that also fails, the handle is stale until reopened.
static CollaborationResult collaboration_finish(Collaboration *d, CollaborationResult status,
                                                DatafriendEdit *edit) {
  if (status == COLLABORATION_OK) {
    CollaborationLog log = d->log;
    bool ok = log.count == fugue_update_count(d->replica) ||
              collaboration_append(d->db, edit, &log, d->replica);
    if (ok && (!datafriend_edit_pending(edit) || datafriend_edit_apply(d->db, edit) == DF_OK)) {
      d->log = log;
      return COLLABORATION_OK;
    }
    status = COLLABORATION_STORAGE;
  }
  fugue_close(d->replica);
  d->replica = collaboration_restore(d->db, &d->log, d->log.actor, d->seed);
  return d->replica ? status : COLLABORATION_STALE;
}
CollaborationResult collaboration_edit(Collaboration *d, const FugueEdit *edits, size_t count) {
  if (!count) return COLLABORATION_INVALID;
  DatafriendEdit edit = {0};
  CollaborationResult status = collaboration_commit(d, edits, count, &edit);
  datafriend_edit_free(&edit);
  return status;
}
CollaborationResult collaboration_commit(Collaboration *d, const FugueEdit *edits, size_t count,
                                         DatafriendEdit *edit) {
  if (!collaboration_current(d)) return COLLABORATION_STALE;
  if (count && !fugue_edit(d->replica, edits, count).data)
    return fugue_error(d->replica) == FUGUE_INVALID ? COLLABORATION_INVALID : COLLABORATION_STORAGE;
  return collaboration_finish(d, COLLABORATION_OK, edit);
}

CollaborationResult collaboration_pull(Collaboration *d, DatafriendDatabase *peer) {
  if (!collaboration_current(d)) return COLLABORATION_STALE;
  CollaborationLog log;
  CollaborationResult status = collaboration_lookup(peer, d->document, &log);
  if (status != COLLABORATION_OK) return status;
  if (log.actor == d->log.actor) return COLLABORATION_ACTOR_CONFLICT;
  if (strcmp(log.generation, d->log.generation)) return COLLABORATION_GENERATION_MISMATCH;

  // Cache one peer's append-only prefix. Switching peers is safe because
  // Fugue filters duplicates even when publishers relay each other's edits.
  size_t skip = 0;
  uint32_t base = log.seed;
  if (log.actor == d->seen.actor && log.root == d->seen.root && log.seed == d->seen.seed) {
    skip = d->seen.count;
    base = d->seen.tail;
  } else {
    char *seed = collaboration_seed(peer, &log);
    if (!seed) return COLLABORATION_INVALID_LOG;
    bool same = !strcmp(seed, d->seed);
    free(seed);
    if (!same) return COLLABORATION_GENERATION_MISMATCH;
  }
  status = collaboration_replay(d->replica, peer, &log, skip, base);
  DatafriendEdit edit = {0};
  status = collaboration_finish(d, status, &edit);
  datafriend_edit_free(&edit);
  if (status == COLLABORATION_OK) d->seen = log;
  return status;
}

static CollaborationResult collaboration_adopt(Collaboration *d, DatafriendDatabase *peer) {
  CollaborationLog log;
  CollaborationResult status = collaboration_lookup(peer, d->document, &log);
  if (status != COLLABORATION_OK) return status;
  if (log.actor == d->log.actor) return COLLABORATION_ACTOR_CONFLICT;
  if (d->replica && !strcmp(log.generation, d->log.generation)) return COLLABORATION_GENERATION_MISMATCH;
  char *seed = collaboration_seed(peer, &log);
  if (!seed) return COLLABORATION_INVALID_LOG;
  Fugue *replica = collaboration_restore(peer, &log, d->log.actor, seed);
  if (!replica) status = COLLABORATION_INVALID_LOG;
  if (replica && d->replica) {
    char *local = fugue_text(d->replica), *remote = fugue_text(replica);
    if (!local || !remote)
      status = COLLABORATION_STORAGE;
    else if (strcmp(local, remote))
      status = COLLABORATION_GENERATION_MISMATCH;
    free(local);
    free(remote);
  }
  if (status == COLLABORATION_OK) {
    if (collaboration_install(d, log.generation, seed, replica, NULL, NULL)) {
      d->seen = log;
      return COLLABORATION_OK;
    }
    status = COLLABORATION_STORAGE;
  }
  fugue_close(replica);
  free(seed);
  return status;
}
Collaboration *collaboration_join(DatafriendDatabase *db, const char *key, uint64_t actor,
                                  DatafriendDatabase *peer) {
  CollaborationLog existing;
  if (collaboration_lookup(db, key, &existing) != COLLABORATION_MISSING) return NULL;
  Collaboration *d = collaboration_alloc(db, key, actor);
  if (d && collaboration_adopt(d, peer) == COLLABORATION_OK) return d;
  collaboration_close(d);
  return NULL;
}
CollaborationResult collaboration_compact(Collaboration *d, const char *fresh) {
  if (!collaboration_current(d)) return COLLABORATION_STALE;
  if (!collaboration_name(fresh) || !strcmp(d->log.generation, fresh)) return COLLABORATION_INVALID;
  char *seed = fugue_text(d->replica);
  if (!seed) return COLLABORATION_STORAGE;
  Fugue *replica = fugue_open(d->log.actor, seed);
  if (replica && collaboration_install(d, fresh, seed, replica, NULL, NULL)) return COLLABORATION_OK;
  free(seed);
  fugue_close(replica);
  return COLLABORATION_STORAGE;
}
CollaborationResult collaboration_rejoin(Collaboration *d, DatafriendDatabase *peer) {
  if (!collaboration_current(d)) return COLLABORATION_STALE;
  return collaboration_adopt(d, peer);
}
