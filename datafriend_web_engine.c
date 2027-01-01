#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_web_namespace.h"
#include "datafriend_web_core.h"
#include <sys/stat.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
static MDB_val datafriend_web_val(DatafriendWebBytes b) {
  MDB_val v = {b.size, (void *)b.data};
  return v;
}
static void datafriend_web_engine_written(DatafriendWebDatabase *s) {
  if (s->flushing)
    datafriend_web_flush_written(&s->flusher);
}
static bool datafriend_web_writable(DatafriendWebDatabase *s) {
  return (!s->notifying || datafriend_web_fail(s, "cannot edit namespace from its watch callback")) &&
         datafriend_web_healthy(s) && (!s->flushing || datafriend_web_check(s, datafriend_web_flush_check(&s->flusher)));
}
static int datafriend_web_sync_fd(void *ctx) {
  DatafriendWebDatabase *s = ctx;
#ifdef DATAFRIEND_TESTING
  pthread_mutex_lock(&s->test_mutex);
  bool fail = s->fail_flush;
  pthread_mutex_unlock(&s->test_mutex);
  if (fail)
    return EIO;
#endif
  int rc;
  do {
#ifdef __APPLE__
    rc = fcntl(s->fd, F_FULLFSYNC);
#else
    rc = fsync(s->fd);
#endif
  } while (rc < 0 && errno == EINTR);
  return rc < 0 ? errno : 0;
}
static bool datafriend_web_write_counter(DatafriendWebDatabase *s, MDB_txn *tx, uint64_t counter) {
  uint8_t bytes[8];
  datafriend_web_store64(bytes, counter);
  MDB_val k = datafriend_web_val(datafriend_web_text("next_entity")), v = datafriend_web_val(datafriend_web_span(bytes, 8));
  return datafriend_web_check(s, mdb_put(tx, s->meta, &k, &v, 0));
}
static uint64_t datafriend_web_fact_hash(uint64_t key, DatafriendWebBytes bytes) {
  uint8_t k[8];
  datafriend_web_store64(k, key);
  XXH64_state_t state;
  XXH64_reset(&state, 0);
  XXH64_update(&state, k, 8);
  XXH64_update(&state, bytes.data, bytes.size);
  return XXH64_digest(&state);
}
uint64_t datafriend_web_hash_bytes(const void *p, size_t n) { return datafriend_web_hash(datafriend_web_span(p, n)); }
uint64_t datafriend_web_hash_record(uint64_t key, const void *p, size_t n) {
  return datafriend_web_fact_hash(key, datafriend_web_span(p, n));
}
bool datafriend_web_fact_encode(DatafriendWebDatabase *s, uint64_t key, DatafriendWebBytes value, DatafriendWebWriter *w) {
  if (value.size > 65527)
    return datafriend_web_fail(s, "oversized value");
  datafriend_web_u64(w, datafriend_web_fact_hash(key, value));
  datafriend_web_append(w, value.data, value.size);
  return datafriend_web_memory(s, !w->failed);
}
bool datafriend_web_fact_decode(DatafriendWebDatabase *s, uint64_t key, DatafriendWebBytes record, DatafriendWebBytes *out) {
  if (record.size < 8 || record.size > 65535)
    return datafriend_web_fail(s, "invalid fact record size");
  *out = datafriend_web_span(record.data + 8, record.size - 8);
  if (datafriend_web_fact_hash(key, *out) != datafriend_web_integer(record))
    return datafriend_web_fail(s, "fact fingerprint mismatch");
  return true;
}
bool datafriend_web_fingerprint(DatafriendWebDatabase *s, MDB_txn *tx, uint64_t *out) {
  MDB_agg aggregate = {0};
  if (!datafriend_web_check(s, mdb_agg_totals(tx, s->db, &aggregate)))
    return false;
  *out = datafriend_web_integer(datafriend_web_span(aggregate.mv_agg_hashes, 8));
  return true;
}
bool datafriend_web_rebuild(DatafriendWebDatabase *s) {
  datafriend_web_indexes_free(s);
  MDB_txn *tx = NULL;
  MDB_cursor *c = NULL;
  bool ok = false;
  if (!datafriend_web_check(s, mdb_txn_begin(s->env, NULL, MDB_RDONLY, &tx)) ||
      !datafriend_web_check(s, mdb_cursor_open(tx, s->db, &c)))
    goto done;
  MDB_val k, v;
  int rc;
  while (!(rc = mdb_cursor_get(c, &k, &v, MDB_NEXT))) {
    if (k.mv_size != 8) {
      datafriend_web_fail(s, "invalid fact key");
      goto done;
    }
    uint64_t key = datafriend_web_integer(datafriend_web_span(k.mv_data, k.mv_size));
    if (!datafriend_web_attribute_name((uint32_t)key)) {
      datafriend_web_fail(s, "unknown stored attribute");
      goto done;
    }
    if ((key >> 32) >= s->next_entity) {
      datafriend_web_fail(s, "entity counter behind stored IDs");
      goto done;
    }
    DatafriendWebBytes bytes;
    if (!datafriend_web_fact_decode(s, key, datafriend_web_span(v.mv_data, v.mv_size), &bytes))
      goto done;
    DatafriendWebBox *box = datafriend_web_box_new(bytes);
    if (!datafriend_web_memory(s, box != NULL))
      goto done;
    bool indexed = datafriend_web_index(s, key, box);
    datafriend_web_release(box);
    if (!indexed)
      goto done;
  }
  ok = datafriend_web_check(s, rc == MDB_NOTFOUND ? 0 : rc);
done:
  if (c)
    mdb_cursor_close(c);
  if (tx)
    mdb_txn_abort(tx);
  return ok;
}
static bool datafriend_web_directories(DatafriendWebDatabase *s, char *path) {
  for (char *p = path + 1; *p; ++p)
    if (*p == '/') {
      *p = 0;
      int rc = mkdir(path, 0700);
      *p = '/';
      if (rc && errno != EEXIST)
        return datafriend_web_fail(s, strerror(errno));
    }
  if (mkdir(path, 0700) && errno != EEXIST)
    return datafriend_web_fail(s, strerror(errno));
  return true;
}
static bool datafriend_web_initialize_namespace(DatafriendWebDatabase *s, char *path, size_t map_bytes) {
  MDB_txn *tx = NULL;
  bool ok = false;
  if (!datafriend_web_directories(s, path))
    return false;
  size_t n = strlen(path);
  char *lock = DATAFRIEND_WEB_MALLOC(n + 18);
  if (!datafriend_web_memory(s, lock != NULL))
    return false;
  memcpy(lock, path, n);
  memcpy(lock + n, "/datafriend.owner", 18);
  s->lock = open(lock, O_CREAT | O_RDWR, 0600);
  free(lock);
  if (s->lock < 0 || flock(s->lock, LOCK_EX | LOCK_NB))
    return datafriend_web_fail(s, "Datafriend directory already owned or inaccessible");
  if (!datafriend_web_check(s, mdb_env_create(&s->env)) ||
      !datafriend_web_check(s, mdb_env_set_mapsize(s->env, map_bytes)) ||
      !datafriend_web_check(s, mdb_env_set_maxdbs(s->env, 2)) ||
      !datafriend_web_check(s, mdb_env_open(s->env, path, MDB_NOTLS |
#ifdef __EMSCRIPTEN__
                              /* One namespace per directory in a single JS context.
                               * MEMFS mmap is a copy, so commit through the map. */
                              MDB_NOLOCK | MDB_WRITEMAP |
#endif
                              (s->mode == 1 ? 0 : MDB_NOSYNC), 0600)))
    return false;
  if (s->mode == 2) {
    if (!datafriend_web_check(s, mdb_env_get_fd(s->env, &s->fd)) ||
        !datafriend_web_check(s, datafriend_web_flush_init(&s->flusher, datafriend_web_sync_fd, s, 100)))
      return false;
    s->flushing = true;
  }
  if (!datafriend_web_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)) ||
      !datafriend_web_check(s, mdb_dbi_open(tx, "meta", MDB_CREATE, &s->meta)))
    goto done;
  const char *codec = "datafriend/3;xor64;ea32;fact-v1;" DATAFRIEND_SCHEMA;
  const char *old_codec =
      "datafriend/"
      "3;xor64;ea32;fact-v1;6105b134821d2173f88730e7bb22129a95388014580dd34caf7ee8d7062ec667";
  MDB_val k = datafriend_web_val(datafriend_web_text("codec")), v = datafriend_web_val(datafriend_web_text(codec)), existing;
  int rc = mdb_get(tx, s->meta, &k, &existing);
  bool fresh = rc == MDB_NOTFOUND;
  if (fresh) {
    if (!datafriend_web_check(s, mdb_put(tx, s->meta, &k, &v, 0)))
      goto done;
  } else {
    if (!datafriend_web_check(s, rc))
      goto done;
    DatafriendWebBytes stored = datafriend_web_span(existing.mv_data, existing.mv_size);
    if (datafriend_web_equal(stored, datafriend_web_text(old_codec))) {
      if (!datafriend_web_check(s, mdb_put(tx, s->meta, &k, &v, 0)))
        goto done;
    } else if (!datafriend_web_equal(stored, datafriend_web_text(codec))) {
      datafriend_web_fail(s, "incompatible Datafriend codec");
      goto done;
    }
  }
  if (!datafriend_web_check(s,
                mdb_dbi_open(tx, "facts", MDB_CREATE | MDB_AGG_ENTRIES | MDB_AGG_HASHSUM, &s->db)))
    goto done;
  if (fresh) {
    if (!datafriend_web_check(s, mdb_set_hash_offset(tx, s->db, 0)))
      goto done;
  } else {
    int offset;
    if (!datafriend_web_check(s, mdb_get_hash_offset(tx, s->db, &offset)))
      goto done;
    if (offset) {
      datafriend_web_fail(s, "incompatible hash offset");
      goto done;
    }
  }
  k = datafriend_web_val(datafriend_web_text("namespace"));
  rc = mdb_get(tx, s->meta, &k, &existing);
  v = datafriend_web_val(datafriend_web_span(s->scope->name, s->scope->name_size));
  if (rc == MDB_NOTFOUND) {
    if (!datafriend_web_check(s, mdb_put(tx, s->meta, &k, &v, 0)))
      goto done;
  } else if (!datafriend_web_check(s, rc))
    goto done;
  else if (!datafriend_web_equal(datafriend_web_span(existing.mv_data, existing.mv_size), datafriend_web_span(v.mv_data, v.mv_size))) {
    datafriend_web_fail(s, "database directory belongs to another namespace");
    goto done;
  }
  k = datafriend_web_val(datafriend_web_text("next_entity"));
  rc = mdb_get(tx, s->meta, &k, &existing);
  if (rc != MDB_NOTFOUND) {
    if (!datafriend_web_check(s, rc))
      goto done;
    if (existing.mv_size != 8) {
      datafriend_web_fail(s, "invalid entity counter");
      goto done;
    }
    s->next_entity = datafriend_web_integer(datafriend_web_span(existing.mv_data, 8));
  }
  if (s->next_entity < 1 || s->next_entity > UINT64_C(1) + UINT32_MAX) {
    datafriend_web_fail(s, "invalid entity counter");
    goto done;
  }
  {
    MDB_txn *commit = tx;
    tx = NULL;
    if (!datafriend_web_check(s, mdb_txn_commit(commit)))
      goto done;
  }
  datafriend_web_engine_written(s);
  ok = datafriend_web_rebuild(s);
done:
  if (tx)
    mdb_txn_abort(tx);
  return ok;
}
void *datafriend_web_alloc(size_t size) { return DATAFRIEND_WEB_MALLOC(size); }
void datafriend_web_free(void *p) { free(p); }
int datafriend_web_attribute_schema(DatafriendWebBuffer *out) {
  *out = (DatafriendWebBuffer){0};
  DatafriendWebWriter w = {0};
  datafriend_web_append(&w, DATAFRIEND_SCHEMA, sizeof(DATAFRIEND_SCHEMA) - 1);
  return datafriend_web_reply(&w, out);
}
void *datafriend_web_open_sized(const uint8_t *path, size_t n, const uint8_t *name, size_t namesize, int mode,
                    size_t mapsize, DatafriendWebBuffer *out) {
  *out = (DatafriendWebBuffer){0};
  if (!path || !n || n > 32768 || memchr(path, 0, n) || !name || !namesize || namesize > 1024 ||
      mode < 0 || mode > 2) {
    datafriend_web_error(out, "invalid directory, namespace or durability");
    return NULL;
  }
  DatafriendWebDatabase *s = DATAFRIEND_WEB_CALLOC(1, sizeof(*s));
  char *directory = DATAFRIEND_WEB_MALLOC(n + 1);
  DatafriendWebScope *scope = DATAFRIEND_WEB_CALLOC(1, sizeof(*scope) + namesize + 1);
  if (!s || !directory || !scope) {
    free(s);
    free(directory);
    free(scope);
    datafriend_web_error(out, "out of memory");
    return NULL;
  }
  scope->refs = 1;
  scope->name_size = namesize;
  memcpy(scope->name, name, namesize);
  s->scope = scope;
  s->lock = -1;
  s->mode = mode;
  s->next_entity = s->next_view = 1;
#ifdef DATAFRIEND_TESTING
  int rc = pthread_mutex_init(&s->test_mutex, NULL);
  if (rc) {
    free(s);
    free(directory);
    free(scope);
    datafriend_web_error(out, strerror(rc));
    return NULL;
  }
#endif
  memcpy(directory, path, n);
  directory[n] = 0;
  bool ok = datafriend_web_initialize_namespace(s, directory, mapsize);
  free(directory);
  if (!ok) {
    datafriend_web_error(out, s->error);
    datafriend_web_close(s);
    return NULL;
  }
  return s;
}
void *datafriend_web_open_database(const uint8_t *path, size_t n, const uint8_t *name, size_t namesize,
                        int mode, DatafriendWebBuffer *out) {
  return datafriend_web_open_sized(path, n, name, namesize, mode, (size_t)1 << 30, out);
}
void *datafriend_web_open(const uint8_t *path, size_t n, int mode, DatafriendWebBuffer *out) {
  return datafriend_web_open_database(path, n, (const uint8_t *)"default", 7, mode, out);
}
void datafriend_web_close(void *handle) {
  DatafriendWebDatabase *s = handle;
  if (!s)
    return;
  datafriend_web_sync_cancel(s);
  if (s->flushing) {
    int rc = datafriend_web_flush_stop(&s->flusher);
    if (rc)
      fprintf(stderr, "Datafriend final flush failed: %s\n", strerror(rc));
    datafriend_web_flush_destroy(&s->flusher);
  }
  datafriend_web_watches_free(s);
  datafriend_web_queries_free(s);
  datafriend_web_indexes_free(s);
  containers_map_free(&s->journal);
  if (s->env)
    mdb_env_close(s->env);
  if (s->lock >= 0) {
    flock(s->lock, LOCK_UN);
    close(s->lock);
  }
  datafriend_web_scope_release(s->scope);
#ifdef DATAFRIEND_TESTING
  pthread_mutex_destroy(&s->test_mutex);
#endif
  free(s);
}
static bool datafriend_web_flush(DatafriendWebDatabase *s) {
  return datafriend_web_check(s, s->flushing ? datafriend_web_flush_barrier(&s->flusher) : mdb_env_sync(s->env, 1));
}
int datafriend_web_close_checked(void *handle, DatafriendWebBuffer *out) {
  DatafriendWebDatabase *s = handle;
  *out = (DatafriendWebBuffer){0};
  bool ok = !s || datafriend_web_flush(s);
  if (!ok)
    datafriend_web_error(out, s->error);
  datafriend_web_close(s);
  return ok ? 0 : 1;
}
uint64_t datafriend_web_revision(void *p) { return ((DatafriendWebDatabase *)p)->revision; }
uint64_t datafriend_web_recomputed(void *p) { return ((DatafriendWebDatabase *)p)->recomputed; }
void datafriend_web_database_name(void *p, const uint8_t **bytes, size_t *size) {
  DatafriendWebDatabase *s = p;
  *bytes = (const uint8_t *)s->scope->name;
  *size = s->scope->name_size;
}
#ifdef DATAFRIEND_TESTING
void datafriend_web_test_commit_failure(void *p) { ((DatafriendWebDatabase *)p)->fail_commit = true; }
void datafriend_web_test_flush_failure(void *p, int fail) {
  DatafriendWebDatabase *s = p;
  pthread_mutex_lock(&s->test_mutex);
  s->fail_flush = fail != 0;
  pthread_mutex_unlock(&s->test_mutex);
}
uint64_t datafriend_web_test_flush_attempts(void *p) {
  DatafriendWebDatabase *s = p;
  return s->flushing ? datafriend_web_flush_attempts(&s->flusher) : 0;
}
#endif
/* The write transaction remains uncommitted while indexes/results are updated.
 * Any fallible preparation fails before publication; recovery rebuilds existing
 * live handles from the committed database, poisoning them if recovery fails. */
static bool datafriend_web_engine_commit(DatafriendWebDatabase *s, ContainersMap *changes, const uint64_t *expected, DatafriendWebWriter *out,
                   bool *mismatch, uint64_t reserved) {
  if (mismatch)
    *mismatch = false;
  if (!datafriend_web_writable(s))
    return false;
  s->recomputed = 0;
  MDB_txn *tx = NULL;
  DatafriendWebWriter encoded = {0};
  bool ok = false, mutated = false;
  uint64_t counter = reserved > s->next_entity ? reserved : s->next_entity;
  if (!datafriend_web_memory(s, datafriend_web_reserve(out, 4 + 8 * s->views.size)) ||
      !datafriend_web_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)))
    goto done;
  for (size_t i = 0; i < changes->size;) {
    ContainersPair p = changes->items[i];
    DatafriendWebBox *next = (DatafriendWebBox *)p.value, *old = datafriend_web_current(s, p.key);
    if (!datafriend_web_attribute_name((uint32_t)p.key)) {
      datafriend_web_fail(s, "unknown shared attribute");
      goto done;
    }
    if (datafriend_web_box_equal(old, next)) {
      datafriend_web_release(next);
      containers_map_erase(changes, p.key);
      continue;
    }
    uint8_t kb[8];
    datafriend_web_store64(kb, p.key);
    MDB_val k = datafriend_web_val(datafriend_web_span(kb, 8));
    if (next) {
      encoded.size = 0;
      if (!datafriend_web_fact_encode(s, p.key, datafriend_web_box_bytes(next), &encoded))
        goto done;
      MDB_val v = datafriend_web_val(datafriend_web_written(&encoded));
      if (!datafriend_web_check(s, mdb_put(tx, s->db, &k, &v, 0)))
        goto done;
    } else if (!datafriend_web_check(s, mdb_del(tx, s->db, &k, NULL)))
      goto done;
    if (counter < (p.key >> 32) + 1)
      counter = (p.key >> 32) + 1;
    ++i;
  }
  if (counter != s->next_entity && !datafriend_web_write_counter(s, tx, counter))
    goto done;
  if (expected) {
    uint64_t hash;
    if (!datafriend_web_fingerprint(s, tx, &hash))
      goto done;
    if (hash != *expected) {
      if (mismatch)
        *mismatch = true;
      ok = true;
      goto done;
    }
  }
  if (!changes->size && counter == s->next_entity) {
    datafriend_web_u32(out, 0);
    ok = true;
    goto done;
  }
  datafriend_web_routes_reset(s);
  if (!datafriend_web_route_changes(s, changes, false))
    goto done;
  mutated = true;
  for (size_t i = 0; i < changes->size; ++i)
    if (!datafriend_web_index(s, changes->items[i].key, (DatafriendWebBox *)changes->items[i].value))
      goto done;
  if (!datafriend_web_route_changes(s, changes, true))
    goto done;
  uint64_t recomputed = 0;
  for (size_t i = 0; i < s->affected.size; ++i) {
    DatafriendWebQuery *q = (DatafriendWebQuery *)(uintptr_t)s->affected.items[i].key;
    ++recomputed;
    datafriend_web_changes_clear(q->result);
    if (q->local) {
      for (size_t j = 0; j < q->affected.size; ++j)
        if (!datafriend_web_evaluate(s, q, true, (uint32_t)q->affected.items[j].key, true))
          goto done;
    } else if (!datafriend_web_evaluate(s, q, false, 0, true))
      goto done;
  }
  /* Emit sorted subscription IDs without allocating after the commit. */
  uint32_t count = 0;
  datafriend_web_u32(out, 0);
  for (size_t i = 0; i < s->views.size; ++i) {
    ContainersPair p = s->views.items[i];
    if (((DatafriendWebQuery *)p.value)->scheduled && ((DatafriendWebQuery *)p.value)->updated) {
      datafriend_web_u64(out, p.key);
      ++count;
    }
  }
  /* Dense view entries are usually insertion ordered; deletions can move them. */
  for (size_t i = 1; i < count; ++i) {
    uint8_t *at = out->data + 4 + 8 * i;
    uint64_t key = datafriend_web_integer(datafriend_web_span(at, 8));
    size_t j = i;
    while (j && datafriend_web_integer(datafriend_web_span(out->data + 4 + 8 * (j - 1), 8)) > key) {
      memcpy(out->data + 4 + 8 * j, out->data + 4 + 8 * (j - 1), 8);
      --j;
    }
    datafriend_web_store64(out->data + 4 + 8 * j, key);
  }
  for (unsigned i = 0; i < 4; ++i)
    out->data[i] = (uint8_t)(count >> (24 - 8 * i));
#ifdef DATAFRIEND_TESTING
  if (s->fail_commit) {
    s->fail_commit = false;
    datafriend_web_fail(s, "injected commit failure");
    goto done;
  }
#endif
  {
    MDB_txn *commit = tx;
    tx = NULL;
    if (!datafriend_web_check(s, mdb_txn_commit(commit)))
      goto done;
  }
  datafriend_web_engine_written(s);
  s->next_entity = counter;
  ++s->revision;
  s->recomputed = recomputed;
  if (s->tracking) {
    for (size_t i = 0; i < changes->size; ++i)
      if (!containers_map_put(&s->journal, changes->items[i].key, (uintptr_t)s->revision) ||
          s->journal.size > 4096) {
        containers_map_clear(&s->journal);
        s->journal_floor = s->revision;
        break;
      }
  }
  ok = true;
done:
  if (tx)
    mdb_txn_abort(tx);
  datafriend_web_writer_free(&encoded);
  if (!ok && mutated) {
    const char *failure = s->error;
    bool recovered = datafriend_web_rebuild(s);
    for (size_t i = 0; recovered && i < s->groups.size; ++i)
      for (DatafriendWebQuery *q = (DatafriendWebQuery *)s->groups.items[i].value; q; q = q->next) {
        datafriend_web_boxes_clear(&q->result->facts);
        datafriend_web_changes_clear(q->result);
        q->result->reset = true;
        if (!datafriend_web_evaluate(s, q, false, 0, false)) {
          recovered = false;
          break;
        }
      }
    if (!recovered)
      s->scope->poisoned = true;
    s->error = failure;
  }
  return ok;
}
bool datafriend_web_commit(DatafriendWebDatabase *s, ContainersMap *changes, const uint64_t *expected, DatafriendWebWriter *out,
               bool *mismatch) {
  return datafriend_web_engine_commit(s, changes, expected, out, mismatch, 0);
}
static bool datafriend_web_change(DatafriendWebDatabase *s, ContainersMap *changes, uint64_t key, DatafriendWebBytes bytes, bool present) {
  DatafriendWebBox *box = present ? datafriend_web_box_new(bytes) : NULL;
  if (present && !datafriend_web_memory(s, box != NULL))
    return false;
  ContainersPair *old = containers_map_get(changes, key);
  DatafriendWebBox *previous = old ? (DatafriendWebBox *)old->value : NULL;
  if (!datafriend_web_memory(s, containers_map_put(changes, key, (uintptr_t)box))) {
    datafriend_web_release(box);
    return false;
  }
  datafriend_web_release(previous);
  return true;
}
static bool datafriend_web_triples(DatafriendWebDatabase *s, DatafriendWebReader *r, ContainersMap *changes, bool add) {
  uint32_t count = datafriend_web_count(r, 16);
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t id = datafriend_web_read64(r);
    DatafriendWebBytes name = datafriend_web_read_blob(r), value = datafriend_web_read_blob(r);
    uint32_t attr = datafriend_web_attribute_id(name.data, name.size);
    if (r->failed)
      return datafriend_web_fail(s, "truncated triples");
    if (id > UINT32_MAX || !attr || value.size > 65527)
      return datafriend_web_fail(s, "invalid triple");
    uint64_t key = datafriend_web_pair_key((uint32_t)id, attr);
    if (add) {
      if (!datafriend_web_change(s, changes, key, value, true))
        return false;
    } else {
      ContainersPair *pending = containers_map_get(changes, key);
      DatafriendWebBox *old = pending ? (DatafriendWebBox *)pending->value : datafriend_web_current(s, key);
      if (old && datafriend_web_equal(datafriend_web_box_bytes(old), value) && !datafriend_web_change(s, changes, key, value, false))
        return false;
    }
  }
  return !r->failed || datafriend_web_fail(s, "truncated triples");
}
static bool datafriend_web_decode_entity(DatafriendWebDatabase *s, uint64_t id, DatafriendWebBytes input, ContainersMap *changes) {
  if (id > UINT32_MAX || input.size > 64 * 1024 * 1024)
    return datafriend_web_fail(s, "invalid entity record");
  DatafriendWebReader r = {input, false};
  uint64_t expected = datafriend_web_read64(&r);
  if (r.failed || datafriend_web_fact_hash(id, r.data) != expected)
    return datafriend_web_fail(s, "entity fingerprint mismatch");
  if (datafriend_web_read8(&r) != 1)
    return datafriend_web_fail(s, "unsupported entity codec");
  uint32_t n = datafriend_web_count(&r, 8);
  DatafriendWebBytes previous = {0};
  for (uint32_t i = 0; i < n; ++i) {
    DatafriendWebBytes a = datafriend_web_read_blob(&r), v = datafriend_web_read_blob(&r);
    uint32_t attr = datafriend_web_attribute_id(a.data, a.size);
    if (!attr || v.size > 65527 || (i && datafriend_web_compare(a, previous) <= 0))
      return datafriend_web_fail(s, "noncanonical entity attributes");
    previous = a;
    if (!datafriend_web_change(s, changes, datafriend_web_pair_key((uint32_t)id, attr), v, true))
      return false;
  }
  return datafriend_web_end(&r) || datafriend_web_fail(s, "invalid entity record");
}
static bool datafriend_web_imports(DatafriendWebDatabase *s, DatafriendWebReader *r, ContainersMap *changes, bool entities) {
  uint32_t count = datafriend_web_count(r, 9);
  ContainersMap seen = {0};
  bool ok = false;
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t key = datafriend_web_read64(r);
    unsigned present = datafriend_web_read8(r);
    DatafriendWebBytes value = {0};
    if (present)
      value = datafriend_web_read_blob(r);
    if (r->failed || present > 1 || containers_map_get(&seen, key)) {
      datafriend_web_fail(s, "invalid or duplicate imported record");
      goto done;
    }
    if (!datafriend_web_memory(s, containers_map_put(&seen, key, 0)))
      goto done;
    if (entities) {
      if (key > UINT32_MAX) {
        datafriend_web_fail(s, "entity ID exceeds uint32 range");
        goto done;
      }
      for (size_t a = 0; a < DF_ATTRIBUTE_COUNT; ++a) {
        uint64_t fact = datafriend_web_pair_key((uint32_t)key, df_attributes[a].id);
        if (datafriend_web_current(s, fact) && !datafriend_web_change(s, changes, fact, datafriend_web_span(NULL, 0), false))
          goto done;
      }
      if (present && !datafriend_web_decode_entity(s, key, value, changes))
        goto done;
    } else {
      DatafriendWebBytes bytes = {0};
      if (present && !datafriend_web_fact_decode(s, key, value, &bytes))
        goto done;
      if (!datafriend_web_change(s, changes, key, bytes, present != 0))
        goto done;
    }
  }
  ok = !r->failed;
done:
  containers_map_free(&seen);
  return ok;
}
static int datafriend_web_attr_compare(const void *a, const void *b) {
  const DatafriendWebAttributeDefinition *const *x = a, *const *y = b;
  return strcmp((*x)->name, (*y)->name);
}
static bool datafriend_web_export_entity(DatafriendWebDatabase *s, uint32_t id, DatafriendWebWriter *out) {
  const DatafriendWebAttributeDefinition *attrs[DF_ATTRIBUTE_COUNT];
  size_t n = 0;
  for (size_t i = 0; i < DF_ATTRIBUTE_COUNT; ++i)
    if (datafriend_web_current(s, datafriend_web_pair_key(id, df_attributes[i].id)))
      attrs[n++] = df_attributes + i;
  qsort(attrs, n, sizeof(*attrs), datafriend_web_attr_compare);
  DatafriendWebWriter body = {0};
  datafriend_web_u8(&body, 1);
  datafriend_web_u32(&body, (uint32_t)n);
  for (size_t i = 0; i < n; ++i) {
    datafriend_web_blob(&body, datafriend_web_text(attrs[i]->name));
    datafriend_web_blob(&body, datafriend_web_box_bytes(datafriend_web_current(s, datafriend_web_pair_key(id, attrs[i]->id))));
  }
  if (!datafriend_web_memory(s, !body.failed)) {
    datafriend_web_writer_free(&body);
    return false;
  }
  datafriend_web_u64(out, datafriend_web_fact_hash(id, datafriend_web_written(&body)));
  datafriend_web_append(out, body.data, body.size);
  datafriend_web_writer_free(&body);
  return datafriend_web_memory(s, !out->failed);
}
static bool datafriend_web_exports(DatafriendWebDatabase *s, bool entities, DatafriendWebWriter *out) {
  MDB_txn *tx = NULL;
  MDB_cursor *cursor = NULL;
  bool ok = false;
  uint32_t count = 0;
  DatafriendWebWriter record = {0};
  if (!datafriend_web_healthy(s) || !datafriend_web_check(s, mdb_txn_begin(s->env, NULL, MDB_RDONLY, &tx)) ||
      !datafriend_web_check(s, mdb_cursor_open(tx, s->db, &cursor)))
    goto done;
  datafriend_web_u32(out, 0);
  MDB_val k, v;
  int rc;
  uint64_t previous = UINT64_MAX;
  while (!(rc = mdb_cursor_get(cursor, &k, &v, MDB_NEXT))) {
    if (k.mv_size != 8) {
      datafriend_web_fail(s, "invalid fact key");
      goto done;
    }
    uint64_t key = datafriend_web_integer(datafriend_web_span(k.mv_data, 8));
    if (entities) {
      key >>= 32;
      if (key == previous)
        continue;
      previous = key;
      record.size = 0;
      if (!datafriend_web_export_entity(s, (uint32_t)key, &record))
        goto done;
      datafriend_web_u64(out, key);
      datafriend_web_blob(out, datafriend_web_written(&record));
    } else {
      datafriend_web_u64(out, key);
      datafriend_web_blob(out, datafriend_web_span(v.mv_data, v.mv_size));
    }
    ++count;
  }
  if (!datafriend_web_check(s, rc == MDB_NOTFOUND ? 0 : rc) || !datafriend_web_memory(s, !out->failed))
    goto done;
  for (unsigned i = 0; i < 4; ++i)
    out->data[i] = (uint8_t)(count >> (24 - 8 * i));
  ok = true;
done:
  datafriend_web_writer_free(&record);
  if (cursor)
    mdb_cursor_close(cursor);
  if (tx)
    mdb_txn_abort(tx);
  return ok;
}
static bool datafriend_web_view_exists(DatafriendWebDatabase *s, uint64_t id) {
  return containers_map_get(&s->views, id) != NULL || datafriend_web_fail(s, "unknown view");
}
int datafriend_web_call(void *handle, const uint8_t *input, size_t size, DatafriendWebBuffer *out) {
  DatafriendWebDatabase *s = handle;
  *out = (DatafriendWebBuffer){0};
  if (!s || !input || size > 64 * 1024 * 1024) {
    datafriend_web_error(out, "invalid request");
    return 1;
  }
  s->error = NULL;
  DatafriendWebReader r = {datafriend_web_span(input, size), false};
  DatafriendWebWriter w = {0};
  ContainersMap changes = {0}, adds = {0};
  bool ok = false;
  unsigned op = 0;
  if (datafriend_web_read8(&r) != 1) {
    datafriend_web_fail(s, "unsupported API version");
    goto done;
  }
  op = datafriend_web_read8(&r);
  if (!datafriend_web_healthy(s) && op != 11)
    goto done;
  switch (op) {
  case 1: {
    uint64_t id;
    if (!datafriend_web_memory(s, datafriend_web_reserve(&w, 8)) || !datafriend_web_subscribe(s, r.data, &id))
      goto done;
    datafriend_web_u64(&w, id);
    ok = true;
    break;
  }
  case 2: {
    uint64_t id = datafriend_web_read64(&r);
    if (!datafriend_web_end(&r) || !datafriend_web_view_exists(s, id))
      goto done;
    ok = datafriend_web_view_encode(s, ((DatafriendWebQuery *)containers_map_get(&s->views, id)->value)->result, &w);
    break;
  }
  case 3:
  case 10: {
    if (op == 3) {
      uint64_t id = datafriend_web_read64(&r);
      if (!datafriend_web_view_exists(s, id))
        goto done;
    }
    if (!datafriend_web_triples(s, &r, &changes, false) || !datafriend_web_triples(s, &r, &changes, true) || !datafriend_web_end(&r))
      goto done;
    ok = datafriend_web_commit(s, &changes, NULL, &w, NULL);
    break;
  }
  case 4: {
    uint64_t id = datafriend_web_read64(&r);
    if (!datafriend_web_end(&r))
      goto done;
    datafriend_web_unsubscribe(s, id);
    ok = true;
    break;
  }
  case 5: {
    if (!datafriend_web_end(&r) || !datafriend_web_writable(s) || !datafriend_web_memory(s, datafriend_web_reserve(&w, 8)))
      goto done;
    if (s->next_entity > UINT32_MAX) {
      datafriend_web_fail(s, "entity IDs exhausted in namespace");
      goto done;
    }
    MDB_txn *tx = NULL;
    if (!datafriend_web_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)))
      goto done;
    if (!datafriend_web_write_counter(s, tx, s->next_entity + 1)) {
      mdb_txn_abort(tx);
      goto done;
    }
    if (!datafriend_web_check(s, mdb_txn_commit(tx)))
      goto done;
    datafriend_web_engine_written(s);
    datafriend_web_u64(&w, s->next_entity++);
    ok = true;
    break;
  }
  case 6:
  case 12:
    if (datafriend_web_end(&r))
      ok = datafriend_web_exports(s, op == 6, &w);
    break;
  case 7:
  case 13:
    if (datafriend_web_imports(s, &r, &changes, op == 7) && datafriend_web_end(&r))
      ok = datafriend_web_commit(s, &changes, NULL, &w, NULL);
    break;
  case 8: {
    uint32_t n = datafriend_web_count(&r, 16);
    for (uint32_t i = 0; i < n; ++i) {
      uint64_t id = datafriend_web_read64(&r);
      if (!datafriend_web_view_exists(s, id) || !datafriend_web_triples(s, &r, &changes, false) || !datafriend_web_triples(s, &r, &adds, true))
        goto done;
    }
    if (!datafriend_web_end(&r))
      goto done;
    for (size_t i = 0; i < adds.size; ++i) {
      ContainersPair p = adds.items[i];
      if (!datafriend_web_change(s, &changes, p.key, datafriend_web_box_bytes((DatafriendWebBox *)p.value), true))
        goto done;
    }
    ok = datafriend_web_commit(s, &changes, NULL, &w, NULL);
    break;
  }
  case 9: {
    uint64_t id = datafriend_web_read64(&r), entity = datafriend_web_read64(&r);
    DatafriendWebBytes attr = datafriend_web_read_blob(&r);
    if (!datafriend_web_end(&r) || !datafriend_web_view_exists(s, id) || entity > UINT32_MAX)
      goto done;
    uint32_t a = datafriend_web_attribute_id(attr.data, attr.size);
    DatafriendWebView *v = ((DatafriendWebQuery *)containers_map_get(&s->views, id)->value)->result;
    ContainersPair *p = containers_map_get(&v->facts, datafriend_web_pair_key((uint32_t)entity, a));
    datafriend_web_u8(&w, p != NULL);
    if (p) {
      datafriend_web_u64(&w, entity);
      datafriend_web_blob(&w, attr);
      datafriend_web_blob(&w, datafriend_web_box_bytes((DatafriendWebBox *)p->value));
    }
    ok = true;
    break;
  }
  case 11:
    if (datafriend_web_end(&r))
      ok = datafriend_web_flush(s);
    break;
  case 14: {
    unsigned command = datafriend_web_read8(&r);
    DatafriendWebBytes packet = datafriend_web_read_blob(&r);
    if (datafriend_web_end(&r))
      ok = datafriend_web_sync(s, command, packet, &w);
    break;
  }
  case 15: {
    DatafriendWebBytes packet = datafriend_web_read_blob(&r);
    if (datafriend_web_end(&r))
      ok = datafriend_web_sync_apply(s, packet, &w);
    break;
  }
  default:
    datafriend_web_fail(s, "unknown operation");
    break;
  }
done:
  datafriend_web_boxes_free(&changes);
  datafriend_web_boxes_free(&adds);
  if (ok) {
    if (op == 3 || op == 7 || op == 8 || op == 10 || op == 13 || op == 15)
      datafriend_web_notify(s, datafriend_web_written(&w));
    return datafriend_web_reply(&w, out);
  }
  const char *failure = s->error;
  if (op == 3 || op == 7 || op == 8 || op == 10 || op == 13 || op == 15)
    datafriend_web_notify_reset(s);
  s->error = failure;
  datafriend_web_writer_free(&w);
  datafriend_web_error(out, s->error ? s->error : "invalid request packet");
  return 1;
}

/* Native edits carry numeric keys and one owned copy of encoded values. */
typedef struct DatafriendWebEditItem {
  uint32_t entity, attribute;
  size_t offset, size;
  unsigned op;
} DatafriendWebEditItem;
enum { EDIT_SET, EDIT_UNSET, EDIT_RETRACT, EDIT_DELETE };
static bool datafriend_web_edit_append(DatafriendWebEdit *e, uint32_t entity, uint32_t attribute, DatafriendWebValue value,
                        unsigned op) {
  if (e->failed)
    return false;
  if ((op != EDIT_DELETE && !datafriend_web_attribute_name(attribute)) ||
      !containers_array_reserve(&e->items, &e->capacity, e->count + 1, sizeof(DatafriendWebEditItem)))
    goto fail;
  size_t offset = e->size;
  if (op == EDIT_SET || op == EDIT_RETRACT) {
    DatafriendWebWriter w = {e->data, e->size, e->bytes_capacity, false};
    bool ok = datafriend_web_encode_value(&w, value);
    e->data = w.data;
    e->size = w.size;
    e->bytes_capacity = w.capacity;
    if (!ok)
      goto fail;
  }
  ((DatafriendWebEditItem *)e->items)[e->count++] =
      (DatafriendWebEditItem){entity, attribute, offset, e->size - offset, op};
  return true;
fail:
  e->failed = true;
  return false;
}
bool datafriend_web_edit_set(DatafriendWebEdit *e, uint32_t id, uint32_t a, DatafriendWebValue v) {
  return datafriend_web_edit_append(e, id, a, v, EDIT_SET);
}
bool datafriend_web_edit_unset(DatafriendWebEdit *e, uint32_t id, uint32_t a) {
  return datafriend_web_edit_append(e, id, a, datafriend_web_encoded(NULL, 0), EDIT_UNSET);
}
bool datafriend_web_edit_retract(DatafriendWebEdit *e, uint32_t id, uint32_t a, DatafriendWebValue v) {
  return datafriend_web_edit_append(e, id, a, v, EDIT_RETRACT);
}
bool datafriend_web_edit_delete(DatafriendWebEdit *e, uint32_t id) {
  return datafriend_web_edit_append(e, id, 0, datafriend_web_encoded(NULL, 0), EDIT_DELETE);
}
uint32_t datafriend_web_edit_create_entity(DatafriendWebEdit *e, DatafriendWebDatabase *s) {
  if (!s || e->failed || (e->ns && e->ns != s) || !datafriend_web_writable(s))
    goto fail;
  if (!e->ns) {
    e->ns = s;
    e->first_entity = e->next_entity = s->next_entity;
  }
  if (e->next_entity > UINT32_MAX)
    goto fail;
  return (uint32_t)e->next_entity++;
fail:
  e->failed = true;
  return 0;
}
void datafriend_web_edit_clear(DatafriendWebEdit *e) {
  e->count = e->size = 0;
  e->failed = false;
  e->ns = NULL;
  e->first_entity = e->next_entity = 0;
}
void datafriend_web_edit_free(DatafriendWebEdit *e) {
  free(e->items);
  free(e->data);
  memset(e, 0, sizeof(*e));
}
DatafriendWebStatus datafriend_web_edit_apply(DatafriendWebDatabase *s, DatafriendWebEdit *e) {
  ContainersMap changes = {0};
  DatafriendWebWriter out = {0};
  bool ok = false;
  if (!s) {
    datafriend_web_edit_clear(e);
    return DF_ERROR;
  }
  s->error = NULL;
  if (!datafriend_web_writable(s))
    goto done;
  if (e->failed) {
    datafriend_web_fail(s, "invalid edit or allocation failure");
    goto done;
  }
  if (e->ns && (e->ns != s || e->first_entity != s->next_entity)) {
    datafriend_web_fail(s, "entity allocation changed while building batch");
    goto done;
  }
  for (size_t i = 0; i < e->count; ++i) {
    DatafriendWebEditItem item = ((DatafriendWebEditItem *)e->items)[i];
    uint64_t key = datafriend_web_pair_key(item.entity, item.attribute);
    DatafriendWebBytes bytes = datafriend_web_span(e->data ? e->data + item.offset : NULL, item.size);
    if (item.op == EDIT_DELETE) {
      for (size_t a = 0; a < DF_ATTRIBUTE_COUNT; ++a) {
        key = datafriend_web_pair_key(item.entity, df_attributes[a].id);
        ContainersPair *p = containers_map_get(&changes, key);
        if ((p ? p->value != 0 : datafriend_web_current(s, key) != NULL) &&
            !datafriend_web_change(s, &changes, key, datafriend_web_span(NULL, 0), false))
          goto done;
      }
    } else if (item.op == EDIT_RETRACT) {
      ContainersPair *p = containers_map_get(&changes, key);
      DatafriendWebBox *old = p ? (DatafriendWebBox *)p->value : datafriend_web_current(s, key);
      if (old && datafriend_web_equal(datafriend_web_box_bytes(old), bytes) && !datafriend_web_change(s, &changes, key, bytes, false))
        goto done;
    } else if (!datafriend_web_change(s, &changes, key, bytes, item.op == EDIT_SET))
      goto done;
  }
  ok = datafriend_web_engine_commit(s, &changes, NULL, &out, NULL, e->next_entity);
done:
  datafriend_web_boxes_free(&changes);
  datafriend_web_edit_clear(e);
  const char *failure = s->error;
  if (ok)
    datafriend_web_notify(s, datafriend_web_written(&out));
  else
    datafriend_web_notify_reset(s);
  if (!ok)
    s->error = failure;
  datafriend_web_writer_free(&out);
  return ok ? DF_OK : DF_ERROR;
}
DatafriendWebStatus datafriend_web_database_flush(DatafriendWebDatabase *s) { return s && datafriend_web_flush(s) ? DF_OK : DF_ERROR; }
