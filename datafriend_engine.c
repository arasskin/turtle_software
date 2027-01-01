#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_namespace.h"
#include "datafriend_core.h"
#include "datafriend_spaces.h"
#include <sys/stat.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
static MDB_val datafriend_val(DatafriendBytes b) {
  MDB_val v = {b.size, (void *)b.data};
  return v;
}
static DatafriendDatabase *datafriend_owner(DatafriendDatabase *s) { return s->storage ? s->storage->owner : s; }
static void datafriend_engine_written(DatafriendDatabase *s) {
  s = datafriend_owner(s);
  if (s->flushing)
    datafriend_flush_written(&s->flusher);
}
static bool datafriend_writable(DatafriendDatabase *s) {
  DatafriendDatabase *db = datafriend_owner(s);
  return datafriend_healthy(s) && (!db->flushing || datafriend_check(s, datafriend_flush_check(&db->flusher)));
}
static int datafriend_sync_fd(void *ctx) {
  DatafriendDatabase *s = ctx;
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
static MDB_val datafriend_counter_key(DatafriendDatabase *s, uint8_t key[5]) {
  if (!s->namespace_id)
    return datafriend_val(datafriend_text("next_entity"));
  key[0] = 'C';
  datafriend_store32(key + 1, s->namespace_id);
  return datafriend_val(datafriend_span(key, 5));
}
static bool datafriend_read_counter(DatafriendDatabase *s, MDB_txn *tx) {
  uint8_t key[5];
  MDB_val k = datafriend_counter_key(s, key), v;
  int rc = mdb_get(tx, s->meta, &k, &v);
  if (rc == MDB_NOTFOUND)
    return true;
  if (!datafriend_check(s, rc))
    return false;
  if (v.mv_size != 8)
    return datafriend_fail(s, "invalid entity counter");
  s->next_entity = datafriend_integer(datafriend_span(v.mv_data, 8));
  return (s->next_entity >= DF_FIRST_ALLOCATED_ENTITY && s->next_entity <= UINT64_C(1) + UINT32_MAX) ||
         datafriend_fail(s, "invalid entity counter");
}
static bool datafriend_write_counter(DatafriendDatabase *s, MDB_txn *tx, uint64_t counter) {
  uint8_t bytes[8];
  datafriend_store64(bytes, counter);
  uint8_t key[5];
  MDB_val k = datafriend_counter_key(s, key), v = datafriend_val(datafriend_span(bytes, 8));
  return datafriend_check(s, mdb_put(tx, s->meta, &k, &v, 0));
}
static uint64_t datafriend_hash_parts(const uint8_t *k, size_t n, DatafriendBytes bytes) {
  XXH64_state_t state;
  XXH64_reset(&state, 0);
  XXH64_update(&state, k, n);
  XXH64_update(&state, bytes.data, bytes.size);
  return XXH64_digest(&state);
}
static uint64_t datafriend_fact_hash(uint64_t key, DatafriendBytes bytes) {
  uint8_t k[8];
  datafriend_store64(k, key);
  return datafriend_hash_parts(k, sizeof(k), bytes);
}
uint64_t datafriend_hash_bytes(const void *p, size_t n) { return datafriend_hash(datafriend_span(p, n)); }
uint64_t datafriend_hash_record(uint64_t key, const void *p, size_t n) {
  return datafriend_fact_hash(key, datafriend_span(p, n));
}
bool datafriend_fact_encode(DatafriendDatabase *s, uint64_t key, DatafriendBytes value, DatafriendWriter *w) {
  if (value.size > datafriend_attribute_limit(s, (uint32_t)key))
    return datafriend_fail(s, "oversized value");
  datafriend_u64(w, datafriend_fact_hash(key, value));
  datafriend_append(w, value.data, value.size);
  return datafriend_memory(s, !w->failed);
}
bool datafriend_fact_decode(DatafriendDatabase *s, uint64_t key, DatafriendBytes record, DatafriendBytes *out) {
  if (record.size < 8 || record.size - 8 > datafriend_attribute_limit(s, (uint32_t)key))
    return datafriend_fail(s, "invalid fact record size");
  *out = datafriend_span(record.data + 8, record.size - 8);
  if (datafriend_fact_hash(key, *out) != datafriend_integer(record))
    return datafriend_fail(s, "fact fingerprint mismatch");
  return true;
}
bool datafriend_fingerprint(DatafriendDatabase *s, MDB_txn *tx, uint64_t *out) {
  MDB_agg aggregate = {0};
  if (!datafriend_check(s, datafriend_disk_range(tx, s->db, s->namespace_id, 0, 0, &aggregate)))
    return false;
  *out = datafriend_integer(datafriend_span(aggregate.mv_agg_hashes, 8));
  return true;
}
#include "datafriend_attribute_policy.h"
#include "datafriend_persistence.h"
bool datafriend_rebuild(DatafriendDatabase *s) {
  datafriend_indexes_free(s);
  MDB_txn *tx = NULL;
  if (!datafriend_check(s, mdb_txn_begin(s->env, NULL, MDB_RDONLY, &tx)))
    return false;
  bool ok =
      (!s->namespace_id || datafriend_read_counter(s, tx)) && datafriend_load_policy(s, tx) && datafriend_load_table(s, tx, s->db, DF_SHARED) &&
      (!s->scoped || datafriend_load_table(s, tx, s->local, DF_LOCAL));
  mdb_txn_abort(tx);
  for (size_t i = 0; ok && i < s->transient.size; i++) {
    ContainersPair p = s->transient.items[i];
    ok = datafriend_index_fact(s, p.key, (DatafriendBox *)p.value);
  }
  return ok;
}
static bool datafriend_directories(DatafriendDatabase *s, char *path) {
  for (char *p = path + 1; *p; ++p)
    if (*p == '/') {
      *p = 0;
      int rc = mkdir(path, 0700);
      *p = '/';
      if (rc && errno != EEXIST)
        return datafriend_fail(s, strerror(errno));
    }
  if (mkdir(path, 0700) && errno != EEXIST)
    return datafriend_fail(s, strerror(errno));
  return true;
}
static bool datafriend_configure_map(DatafriendDatabase *s, size_t map_bytes) {
  return datafriend_check(s, mdb_env_create(&s->env)) &&
         datafriend_check(s, mdb_env_set_mapsize(s->env, map_bytes)) &&
         datafriend_check(s, mdb_env_set_maxdbs(s->env, 3));
}
static bool datafriend_open_tables(DatafriendDatabase *s, bool multi);
static bool datafriend_initialize_namespace(DatafriendDatabase *s, char *path, size_t map_bytes, bool multi) {
  if (!datafriend_directories(s, path))
    return false;
  size_t n = strlen(path);
  char *lock = DATAFRIEND_MALLOC(n + 18);
  if (!datafriend_memory(s, lock != NULL))
    return false;
  memcpy(lock, path, n);
  memcpy(lock + n, "/datafriend.owner", 18);
  s->lock = open(lock, O_CREAT | O_RDWR, 0600);
  free(lock);
  if (s->lock < 0 || flock(s->lock, LOCK_EX | LOCK_NB))
    return datafriend_fail(s, "Datafriend directory already owned or inaccessible");
  if (!datafriend_configure_map(s, map_bytes) ||
      !datafriend_check(s, mdb_env_open(s->env, path, MDB_NOTLS | (s->mode == 1 ? 0 : MDB_NOSYNC), 0600)))
    return false;
  if (s->mode == 2) {
    if (!datafriend_check(s, mdb_env_get_fd(s->env, &s->fd)) ||
        !datafriend_check(s, datafriend_flush_init(&s->flusher, datafriend_sync_fd, s, 100)))
      return false;
    s->flushing = true;
  }
  return datafriend_open_tables(s, multi);
}
// Older clients infer storage from key bits. Refuse a downgrade once a
// database contains a policy that could redirect a write or publish it.
static const char *datafriend_policy_codec(bool multi) {
#ifdef LB_MEMBER_IDS
  return multi ? "datafriend/9;xor64;ns32;ea32;member64"
               : "datafriend/8;xor64;ea32;member64";
#else
  return multi ? "datafriend/7;xor64;ns32;ea32;attribute-v1"
               : "datafriend/6;xor64;ea32;attribute-v1";
#endif
}
/* A pre-schema writer would interpret descriptor subjects as column IDs.
 * Change the directory codec in the same transaction as the first schema.
 * Other namespaces in the directory must never downgrade it. */
static const char *datafriend_schema_codec(bool multi) {
#ifdef LB_MEMBER_IDS
  return multi ? "datafriend/13;xor64;ns32;ea32;member64;schema"
               : "datafriend/12;xor64;ea32;member64;schema";
#else
  return multi ? "datafriend/11;xor64;ns32;ea32;schema"
               : "datafriend/10;xor64;ea32;schema";
#endif
}
static bool datafriend_open_tables(DatafriendDatabase *s, bool multi) {
  MDB_txn *tx = NULL;
  bool ok = false;
  if (!datafriend_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)) ||
      !datafriend_check(s, mdb_dbi_open(tx, "meta", MDB_CREATE, &s->meta)))
    goto done;
#ifdef LB_MEMBER_IDS
  const char *codec = datafriend_policy_codec(multi);
#else
  const char *codec = multi ? "datafriend/5;xor64;ns32;ea32;fact-v1"
                            : "datafriend/4;xor64;ea32;fact-v1";
  const char *previous_codec =
      "datafriend/3;xor64;ea32;fact-v1;c38a3ce80a9e1f45bceb40cdb20f70059a0d871b6b95c41c7ebe84fbfcf1ac19";
  const char *old_codec =
      "datafriend/"
      "3;xor64;ea32;fact-v1;6105b134821d2173f88730e7bb22129a95388014580dd34caf7ee8d7062ec667";
#endif
  MDB_val k = datafriend_val(datafriend_text("codec")), v = datafriend_val(datafriend_text(codec)), existing;
  int rc = mdb_get(tx, s->meta, &k, &existing);
  bool fresh = rc == MDB_NOTFOUND;
  if (fresh) {
    if (!datafriend_check(s, mdb_put(tx, s->meta, &k, &v, 0)))
      goto done;
  } else {
    if (!datafriend_check(s, rc))
      goto done;
    DatafriendBytes stored = datafriend_span(existing.mv_data, existing.mv_size);
#ifndef LB_MEMBER_IDS
    if (!multi && (datafriend_equal(stored, datafriend_text(old_codec)) ||
                   datafriend_equal(stored, datafriend_text(previous_codec)))) {
      if (!datafriend_check(s, mdb_put(tx, s->meta, &k, &v, 0)))
        goto done;
      stored = datafriend_text(codec);
    }
#endif
    if (!datafriend_equal(stored, datafriend_text(codec)) && !datafriend_equal(stored, datafriend_text(datafriend_policy_codec(multi))) &&
        !datafriend_equal(stored, datafriend_text(datafriend_schema_codec(multi)))) {
      datafriend_fail(s, "incompatible Datafriend codec");
      goto done;
    }
  }
  if (!datafriend_check(s,
                mdb_dbi_open(tx, "facts", MDB_CREATE | MDB_AGG_ENTRIES | MDB_AGG_HASHSUM, &s->db)))
    goto done;
  if (fresh) {
    if (!datafriend_check(s, mdb_set_hash_offset(tx, s->db, 0)))
      goto done;
  } else {
    int offset;
    if (!datafriend_check(s, mdb_get_hash_offset(tx, s->db, &offset)))
      goto done;
    if (offset) {
      datafriend_fail(s, "incompatible hash offset");
      goto done;
    }
  }
  /* In legacy namespaces the presence of local is the persistent opt-in marker. */
  rc = mdb_dbi_open(tx, "local", multi ? MDB_CREATE : 0, &s->local);
  if ((multi || rc != MDB_NOTFOUND) && !datafriend_check(s, rc))
    goto done;
  s->scoped = rc == 0;
  if (!multi) {
    k = datafriend_val(datafriend_text("namespace"));
    rc = mdb_get(tx, s->meta, &k, &existing);
    v = datafriend_val(datafriend_span(s->scope->name, s->scope->name_size));
    if (rc == MDB_NOTFOUND) {
      if (!datafriend_check(s, mdb_put(tx, s->meta, &k, &v, 0)))
        goto done;
    } else if (!datafriend_check(s, rc))
      goto done;
    else if (!datafriend_equal(datafriend_span(existing.mv_data, existing.mv_size), datafriend_span(v.mv_data, v.mv_size))) {
      datafriend_fail(s, "database directory belongs to another namespace");
      goto done;
    }
    if (!datafriend_read_counter(s, tx))
      goto done;
  }
  {
    MDB_txn *commit = tx;
    tx = NULL;
    if (!datafriend_check(s, mdb_txn_commit(commit)))
      goto done;
  }
  datafriend_engine_written(s);
  ok = multi || datafriend_rebuild(s);
done:
  if (tx)
    mdb_txn_abort(tx);
  return ok;
}
void *datafriend_alloc(size_t size) { return DATAFRIEND_MALLOC(size); }
void datafriend_free(void *p) { free(p); }
uint32_t datafriend_api_version(void) { return 2; }
DatafriendDatabase *datafriend_new_database(const uint8_t *name, size_t namesize, int mode, DatafriendBuffer *out) {
  DatafriendDatabase *s = DATAFRIEND_CALLOC(1, sizeof(*s));
  DatafriendDatabaseInfo *scope = DATAFRIEND_CALLOC(1, sizeof(*scope) + namesize + 1);
  if (!s || !scope) {
    free(s);
    free(scope);
    datafriend_error(out, "out of memory");
    return NULL;
  }
  scope->refs = 1;
  scope->name_size = namesize;
  memcpy(scope->name, name, namesize);
  s->scope = scope;
  s->lock = -1;
  s->mode = mode;
  s->next_entity = DF_FIRST_ALLOCATED_ENTITY;
  s->entity_end = UINT64_C(1) + UINT32_MAX;
  s->next_view = 1;
#ifdef DATAFRIEND_TESTING
  int rc = pthread_mutex_init(&s->test_mutex, NULL);
  if (rc) {
    free(s);
    free(scope);
    datafriend_error(out, strerror(rc));
    return NULL;
  }
#endif
  return s;
}
static bool datafriend_upgrade_ownership(DatafriendDatabase *);
static DatafriendDatabase *datafriend_open_directory(const uint8_t *path, size_t n, const uint8_t *name,
                                size_t namesize, int mode, size_t mapsize, bool multi,
                                DatafriendBuffer *out) {
  *out = (DatafriendBuffer){0};
  if (!path || !n || n > 32768 || memchr(path, 0, n) || !name || !namesize || namesize > 1024 ||
      mode < 0 || mode > 2) {
    datafriend_error(out, "invalid directory, namespace or durability");
    return NULL;
  }
  DatafriendDatabase *s = datafriend_new_database(name, namesize, mode, out);
  if (!s)
    return NULL;
  char *directory = DATAFRIEND_MALLOC(n + 1);
  if (!directory) {
    datafriend_error(out, "out of memory");
    datafriend_close(s);
    return NULL;
  }
  memcpy(directory, path, n);
  directory[n] = 0;
  bool ok = datafriend_initialize_namespace(s, directory, mapsize, multi) && (multi || datafriend_upgrade_ownership(s));
  free(directory);
  if (!ok) {
    datafriend_error(out, s->error);
    datafriend_close(s);
    return NULL;
  }
  return s;
}
void *datafriend_open_sized(const uint8_t *path, size_t n, const uint8_t *name, size_t namesize, int mode,
                    size_t mapsize, DatafriendBuffer *out) {
  return datafriend_open_directory(path, n, name, namesize, mode, mapsize, false, out);
}
DatafriendStorage *datafriend_open_pages(size_t capacity, unsigned page_size, const MDB_page_io *io, DatafriendBuffer *out) {
  *out = (DatafriendBuffer){0};
  DatafriendStorage *db = DATAFRIEND_CALLOC(1, sizeof(*db));
  if (!db) {
    datafriend_error(out, "out of memory");
    return NULL;
  }
  DatafriendDatabase *s = db->owner = datafriend_new_database((const uint8_t *)"database", 8, DF_BUFFERED, out);
  if (s && datafriend_configure_map(s, capacity) &&
      datafriend_check(s, mdb_env_open_memory(s->env, page_size, io)) && datafriend_open_tables(s, true))
    return db;
  if (s) {
    datafriend_error(out, s->error);
    datafriend_close(s);
  }
  free(db);
  return NULL;
}
DatafriendStorage *datafriend_storage_open(const char *path, DatafriendDurability mode, size_t mapsize, DatafriendBuffer *out) {
  DatafriendStorage *db = DATAFRIEND_CALLOC(1, sizeof(*db));
  if (!db) {
    datafriend_error(out, "out of memory");
    return NULL;
  }
  db->owner = datafriend_open_directory((const uint8_t *)path, path ? strlen(path) : 0,
                             (const uint8_t *)"database", 8, mode,
                             mapsize ? mapsize : (size_t)1 << 30, true, out);
  if (!db->owner) {
    free(db);
    return NULL;
  }
  return db;
}
DatafriendDatabase *datafriend_database_open_scoped(const DatafriendOptions *options, DatafriendBuffer *out) {
  DatafriendDatabase *s = datafriend_database_open_standalone(options, out);
  if (!s || s->scoped)
    return s;
  DF_COLUMNS(s, column)
    if (column.key & DF_SCOPE_MASK) {
      datafriend_fail(s, "existing shared attribute uses reserved storage bits");
      goto failed;
    }
  MDB_txn *tx = NULL;
  if (!datafriend_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)))
    goto failed;
  if (!datafriend_check(s, mdb_dbi_open(tx, "local", MDB_CREATE, &s->local))) {
    mdb_txn_abort(tx);
    goto failed;
  }
  if (!datafriend_check(s, mdb_txn_commit(tx)))
    goto failed;
  s->scoped = true;
  datafriend_engine_written(s);
  return s;
failed:
  datafriend_error(out, s->error);
  datafriend_close(s);
  return NULL;
}
DatafriendStorage *datafriend_storage_open_wire(const char *path, DatafriendDurability mode, size_t size, DatafriendBuffer *out) {
  DatafriendStorage *db = datafriend_storage_open(path, mode, size, out);
  if (db) db->owner->wire_keys = true;
  return db;
}
DatafriendDatabase *datafriend_database_open_wire(const DatafriendOptions *options, DatafriendBuffer *out) {
  DatafriendDatabase *s = datafriend_database_open_scoped(options, out);
  if (s) s->wire_keys = true;
  return s;
}
void *datafriend_open_database(const uint8_t *path, size_t n, const uint8_t *name, size_t namesize,
                        int mode, DatafriendBuffer *out) {
  return datafriend_open_sized(path, n, name, namesize, mode, (size_t)1 << 30, out);
}
void *datafriend_open(const uint8_t *path, size_t n, int mode, DatafriendBuffer *out) {
  return datafriend_open_database(path, n, (const uint8_t *)"default", 7, mode, out);
}
static void datafriend_recover_views(DatafriendDatabase *s) {
  const char *failure = s->error;
  bool recovered = datafriend_rebuild(s);
  for (size_t i = 0; recovered && i < s->groups.size; ++i)
    for (DatafriendQuery *q = (DatafriendQuery *)s->groups.items[i].value; q; q = q->next) {
#ifdef DATAFRIEND_IPC
      datafriend_host_reset(q);
#endif
      datafriend_boxes_clear(&q->result->facts);
      datafriend_changes_clear(q->result);
      q->result->reset = true;
      if (!datafriend_evaluate(s, q, false, 0, false) || !datafriend_ranges_update(q, NULL)) {
        recovered = false;
        break;
      }
    }
  if (!recovered)
    s->scope->poisoned = true;
  else if (s->view)
    datafriend_union_rebuild(s);
  s->error = failure;
}
/* Consumes the writer, if any. */
static bool datafriend_finish_write(DatafriendDatabase *s, MDB_txn *tx) {
#ifdef DATAFRIEND_TESTING
  if (s->fail_commit) {
    s->fail_commit = false;
    if (tx)
      mdb_txn_abort(tx);
    return datafriend_fail(s, "injected commit failure");
  }
#endif
  if (tx) {
    if (!datafriend_check(s, mdb_txn_commit(tx)))
      return false;
    datafriend_engine_written(s);
  }
  return true;
}
static bool datafriend_commit_local(DatafriendDatabase *s) {
  MDB_txn *tx = s->local_tx;
  s->local_tx = NULL;
  if (!tx || datafriend_finish_write(s, tx))
    return true;
  const char *failure = s->error;
  datafriend_recover_views(s);
  datafriend_notify_reset(s);
  s->error = failure;
  return false;
}
/* AELMDB has one writer per environment. A nested edit in another namespace
 * may arrive from a watch before the outer local batch has ended. */
static bool datafriend_commit_pending(DatafriendDatabase *s) {
  DatafriendDatabase *batch = s->storage ? s->storage->batch : s;
  return !batch || datafriend_commit_local(batch) || datafriend_fail(s, batch->error);
}
DatafriendStatus datafriend_local_batch_begin(DatafriendDatabase *s) {
  if (!s || !datafriend_writable(s))
    return DF_ERROR;
  if (s->client || !s->scoped || s->batching_local || s->notifying || (s->storage && s->storage->batch)) {
    datafriend_fail(s, "local batch requires an idle scoped namespace");
    return DF_ERROR;
  }
  if (s->storage)
    s->storage->batch = s;
  s->batching_local = true;
  return DF_OK;
}
DatafriendStatus datafriend_local_batch_end(DatafriendDatabase *s) {
  if (!s)
    return DF_ERROR;
  if (!s->batching_local || s->notifying) {
    datafriend_fail(s, "cannot end local batch outside its owning scope");
    return DF_ERROR;
  }
  s->batching_local = false;
  if (s->storage)
    s->storage->batch = NULL;
  return datafriend_commit_local(s) ? DF_OK : DF_ERROR;
}
static void datafriend_destroy_namespace(DatafriendDatabase *s) {
  s->batching_local = false;
  if (!datafriend_commit_local(s))
    fprintf(stderr, "Datafriend final local commit failed: %s\n", s->error);
  datafriend_sync_cancel(s);
  if (s->flushing) {
    int rc = datafriend_flush_stop(&s->flusher);
    if (rc)
      fprintf(stderr, "Datafriend final flush failed: %s\n", strerror(rc));
    datafriend_flush_destroy(&s->flusher);
  }
  datafriend_writer_free(&s->resume);
  datafriend_watches_free(s);
  datafriend_queries_free(s);
  datafriend_indexes_free(s);
  datafriend_boxes_free(&s->transient);
  containers_map_free(&s->policies);
  datafriend_records_free(&s->journal);
  if (s->env && !s->storage)
    mdb_env_close(s->env);
  if (s->lock >= 0) {
    flock(s->lock, LOCK_UN);
    close(s->lock);
  }
#ifdef DATAFRIEND_IPC
  if (s->client)
    datafriend_client_close(s);
#endif
  datafriend_database_info_release(s->scope);
#ifdef DATAFRIEND_TESTING
  pthread_mutex_destroy(&s->test_mutex);
#endif
  free(s);
}
void datafriend_close(void *handle) {
  DatafriendDatabase *s = handle;
  if (s && !s->notifying && !s->storage && !s->namespace_users && !s->draining && !s->queued)
    datafriend_destroy_namespace(s);
}
static bool datafriend_flush(DatafriendDatabase *s) {
  DatafriendDatabase *db = datafriend_owner(s);
  return datafriend_commit_pending(s) &&
         datafriend_check(s, db->flushing ? datafriend_flush_barrier(&db->flusher) : mdb_env_sync(db->env, 1));
}
int datafriend_close_checked(void *handle, DatafriendBuffer *out) {
  DatafriendDatabase *s = handle;
  *out = (DatafriendBuffer){0};
  if (s && s->storage) {
    datafriend_error(out, "namespace belongs to its database");
    return 1;
  }
  if (s && (s->queued || s->draining)) {
    datafriend_error(out, "drain pending edits before closing database");
    return 1;
  }
  if (s && (s->notifying || s->namespace_users)) {
    datafriend_error(out, s->namespace_users ? "remove namespace watches before close"
                                     : "cannot close namespace during notification");
    return 1;
  }
  bool ok = !s || s->client || datafriend_flush(s);
  if (!ok)
    datafriend_error(out, s->error);
  datafriend_close(s);
  return ok ? 0 : 1;
}
DatafriendStatus datafriend_storage_close(DatafriendStorage *db, DatafriendBuffer *out) {
  *out = (DatafriendBuffer){0};
  if (!db)
    return DF_OK;
  if (db->batch) {
    datafriend_error(out, "finish local batch before closing database");
    return DF_ERROR;
  }
  for (size_t i = 0; i < db->namespaces.size; ++i) {
    DatafriendDatabase *s = (DatafriendDatabase *)db->namespaces.items[i].value;
    if (s->queued || s->draining) {
      datafriend_error(out, "drain pending edits before closing storage");
      return DF_ERROR;
    }
    if (s->notifying || s->network_owner || s->namespace_users) {
      datafriend_error(out, "detach namespaces, remove namespace watches and finish callbacks before closing database");
      return DF_ERROR;
    }
  }
#ifdef DATAFRIEND_IPC
  datafriend_host_close(db);
#endif
  for (size_t i = 0; i < db->namespaces.size; ++i)
    datafriend_destroy_namespace((DatafriendDatabase *)db->namespaces.items[i].value);
  containers_map_free(&db->namespaces);
  DatafriendStatus status = datafriend_database_close(db->owner, out);
  free(db);
  return status;
}

/* N + name -> local ID, C + local ID -> next entity. Zero denotes legacy
 * keys. Allocate the name and advance the high water mark atomically. */
static bool datafriend_namespace_id(DatafriendStorage *db, MDB_val name, uint32_t *id, bool create) {
  DatafriendDatabase *s = db->owner;
  MDB_txn *tx = NULL;
  if (!datafriend_check(s, mdb_txn_begin(s->env, NULL, MDB_RDONLY, &tx)))
    return false;
  MDB_val v;
  int rc = mdb_get(tx, s->meta, &name, &v);
  if (!rc) {
    DatafriendReader r = {datafriend_span(v.mv_data, v.mv_size), false};
    *id = datafriend_read32(&r);
    bool valid = *id && datafriend_end(&r);
    mdb_txn_abort(tx);
    return valid || datafriend_fail(s, "invalid namespace ID");
  }
  mdb_txn_abort(tx);
  if (rc != MDB_NOTFOUND)
    return datafriend_check(s, rc);
  if (!create)
    return datafriend_fail(s, "unknown namespace");
  if (!datafriend_writable(s))
    return false;
  DatafriendDatabase *batch = db->batch;
  if (batch && !datafriend_commit_local(batch))
    return datafriend_fail(s, batch->error);
  if (!datafriend_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)))
    return false;
  MDB_val last = datafriend_val(datafriend_text("last_namespace"));
  rc = mdb_get(tx, s->meta, &last, &v);
  *id = 0;
  if (!rc) {
    DatafriendReader r = {datafriend_span(v.mv_data, v.mv_size), false};
    *id = datafriend_read32(&r);
    if (!*id || !datafriend_end(&r) || *id == UINT32_MAX) {
      mdb_txn_abort(tx);
      return datafriend_fail(s, "invalid or exhausted namespace counter");
    }
  } else if (rc != MDB_NOTFOUND) {
    mdb_txn_abort(tx);
    return datafriend_check(s, rc);
  }
  uint8_t bytes[4];
  ++*id;
  datafriend_store32(bytes, *id);
  v = datafriend_val(datafriend_span(bytes, 4));
  if (!datafriend_check(s, mdb_put(tx, s->meta, &last, &v, 0)) ||
      !datafriend_check(s, mdb_put(tx, s->meta, &name, &v, MDB_NOOVERWRITE))) {
    mdb_txn_abort(tx);
    return false;
  }
  if (!datafriend_check(s, mdb_txn_commit(tx)))
    return false;
  datafriend_engine_written(s);
  return true;
}
static DatafriendDatabase *datafriend_open_namespace(DatafriendStorage *db, const char *name, DatafriendBuffer *out, bool create) {
  *out = (DatafriendBuffer){0};
  size_t n = name ? strlen(name) : 0;
  uint8_t key[1025];
  key[0] = 'N';
  if (!db || !n || n >= sizeof(key) || n >= (size_t)mdb_env_get_maxkeysize(db->owner->env)) {
    datafriend_error(out, "invalid database or namespace name");
    return NULL;
  }
  memcpy(key + 1, name, n);
  uint32_t id;
  DatafriendDatabase *root = db->owner;
  if (!datafriend_namespace_id(db, datafriend_val(datafriend_span(key, n + 1)), &id, create)) {
    datafriend_error(out, root->error);
    return NULL;
  }
  ContainersPair *cached = containers_map_get(&db->namespaces, id);
  if (cached)
    return (DatafriendDatabase *)cached->value;
  DatafriendDatabase *s = datafriend_new_database((const uint8_t *)name, n, root->mode, out);
  if (!s)
    return NULL;
  s->storage = db;
  s->wire_keys = root->wire_keys;
  s->host = db->host;
  s->namespace_id = id;
  s->env = root->env;
  s->db = root->db;
  s->meta = root->meta;
  s->local = root->local;
  s->scoped = true;
  if (!datafriend_rebuild(s) || !datafriend_upgrade_ownership(s) || !datafriend_memory(s, containers_map_put(&db->namespaces, id, (uintptr_t)s))) {
    datafriend_error(out, s->error);
    datafriend_destroy_namespace(s);
    return NULL;
  }
  return s;
}
DatafriendDatabase *datafriend_database_open(DatafriendStorage *db, const char *name, DatafriendBuffer *out) {
  return datafriend_open_namespace(db, name, out, true);
}
DatafriendDatabase *datafriend_database_find(DatafriendStorage *db, const char *name, DatafriendBuffer *out) {
  return datafriend_open_namespace(db, name, out, false);
}
uint64_t datafriend_revision(void *p) { return ((DatafriendDatabase *)p)->revision; }
uint64_t datafriend_recomputed(void *p) { return ((DatafriendDatabase *)p)->recomputed; }
void datafriend_database_name(void *p, const uint8_t **bytes, size_t *size) {
  DatafriendDatabase *s = p;
  *bytes = (const uint8_t *)s->scope->name;
  *size = s->scope->name_size;
}
#ifdef DATAFRIEND_TESTING
uint64_t datafriend_test_transaction_id(void *p) {
  MDB_envinfo info;
  DatafriendDatabase *s = p;
  return !s->env || mdb_env_info(s->env, &info) ? UINT64_MAX : info.me_last_txnid;
}
void datafriend_test_commit_failure(void *p) { ((DatafriendDatabase *)p)->fail_commit = true; }
void datafriend_test_flush_failure(void *p, int fail) {
  DatafriendDatabase *s = datafriend_owner(p);
  pthread_mutex_lock(&s->test_mutex);
  s->fail_flush = fail != 0;
  pthread_mutex_unlock(&s->test_mutex);
}
uint64_t datafriend_test_flush_attempts(void *p) {
  DatafriendDatabase *s = datafriend_owner(p);
  return s->flushing ? datafriend_flush_attempts(&s->flusher) : 0;
}
#endif
/* Subscription IDs are encoded most significant byte first. */
static int datafriend_compare_subscription(const void *a, const void *b) { return memcmp(a, b, 8); }

/* The normalized map has discarded idempotent writes. Resolve attribution
 * against that map while the original values are still indexed. */
static void datafriend_trace_writes(DatafriendDatabase *s, const ContainersMap *changes) {
  DatafriendTraceContext *t = s->trace;
  DatafriendEditTrace *out = t->out;
  t->changes = changes;
  out->unavailable = false;
  out->truncated = changes->size > DF_TRACE_WRITES;
  out->count = out->truncated ? DF_TRACE_WRITES : (unsigned)changes->size;
  for (unsigned i = 0; i < out->count; ++i) {
    ContainersPair p = changes->items[i];
    out->writes[i] = (DatafriendTraceWrite){p.key, SIZE_MAX, !p.value};
  }
  const DatafriendEditItem *items = t->edit.items;
  for (size_t i = 0; i < t->edit.count; ++i) {
    DatafriendEditItem item = items[i];
    if (s->scoped && (item.op == EDIT_OUTPUTS || item.op == EDIT_DELETE)) {
      /* Attribute implicit withdrawals to the producer execution in the trace. */
      for (uint32_t field = DF_OUTPUTS; field <= DF_INSTANCE_OUTPUTS; ++field) {
        DatafriendBox *old = datafriend_current(s, datafriend_pair_key(item.entity, field));
        if (!old) continue;
        DatafriendValue keys = datafriend_box_ref(old);
        for (unsigned j = 0; j < out->count; ++j) {
          DatafriendTraceWrite *w = &out->writes[j];
          if (w->removed && w->item == SIZE_MAX && datafriend_contains(keys, datafriend_int((int64_t)w->key)))
            w->item = i;
        }
      }
    }
    if (item.op == EDIT_DELETE) {
      for (unsigned j = 0; j < out->count; ++j)
        if (out->writes[j].key >> 32 == item.entity)
          out->writes[j].item = i;
      continue;
    }
    if (item.op == EDIT_OUTPUTS) {
      for (unsigned j = 0; j < out->count; ++j)
        if (out->writes[j].key >> 32 == item.entity && datafriend_output_field((uint32_t)out->writes[j].key))
          out->writes[j].item = i;
      continue;
    }
    uint64_t key = datafriend_pair_key(item.entity, item.attribute);
    const ContainersPair *p = containers_map_get(changes, key);
    if (!p || (size_t)(p - changes->items) >= out->count)
      continue;
    DatafriendTraceWrite *w = &out->writes[p - changes->items];
    if (item.op == EDIT_RETRACT) {
      DatafriendBytes prior;
      if (w->item == SIZE_MAX) {
        DatafriendBox *old = datafriend_current(s, key);
        if (!old)
          continue;
        prior = datafriend_box_bytes(old);
      } else {
        DatafriendEditItem prev = items[w->item];
        if (prev.op != EDIT_SET)
          continue;
        prior = datafriend_span(t->edit.data + prev.offset, prev.size);
      }
      if (!datafriend_equal(prior, datafriend_span(t->edit.data + item.offset, item.size)))
        continue;
    }
    w->item = i;
  }
}

/* Each edit updates indexes and views before publication. Local batches
 * keep the writer open between edits. On failure all local views are
 * reconstructed from the last successful storage commit. */
static DatafriendValues *datafriend_integer_rows(DatafriendColumn *owners, uint64_t key) {
  if (!owners) return NULL;
  uint8_t data[9] = {df_integer_value};
  datafriend_store64(data + 1, key);
  DatafriendBytes b = datafriend_span(data, sizeof(data));
  return datafriend_values_find(owners, b, datafriend_hash(b));
}

/* Only producer planning and instance replacement need the logical lifetime.
 * Ordinary column reads continue to route directly by attribute ID. */
static uint32_t datafriend_ownership_field(const DatafriendDatabase *s, const ContainersMap *policies, uint32_t a) {
  uint32_t bits = datafriend_policy_bits(s, policies, a);
  if (!(bits & DF_TRANSIENT)) return DF_OUTPUTS;
  if (bits & POLICY_INSTANCE) return DF_INSTANCE_OUTPUTS;
#ifdef DF_DEFAULT_INSTANCE
  if (!containers_map_get(policies, a) && DF_DEFAULT_INSTANCE(a)) return DF_INSTANCE_OUTPUTS;
#endif
  return DF_SESSION_OUTPUTS;
}

/* Check before pruning unchanged ownership rows. A producer can change a
 * set without changing its output keys. Ordinary edits have no such row. */
static bool datafriend_protect_sets(DatafriendDatabase *s, ContainersMap *changes) {
  if (!datafriend_column_get(s, DF_OUTPUTS) && !datafriend_column_get(s, DF_SESSION_OUTPUTS) &&
      !datafriend_column_get(s, DF_INSTANCE_OUTPUTS)) return true;
  for (size_t i = 0; i < changes->size; ++i) {
    ContainersPair p = changes->items[i];
    uint32_t a = (uint32_t)p.key;
    // A policy edit cannot turn a worker-local claim into a durable one.
    // An explicit release or re-execution can accompany the policy change.
    if (s->prior_policies && datafriend_policy_field(a)) {
      uint32_t attr = datafriend_policy_attribute(s, changes, p.key >> 32);
      if (!attr) continue;
      uint32_t before = datafriend_ownership_field(s, s->prior_policies, attr);
      if (before != datafriend_ownership_field(s, &s->policies, attr)) {
        DatafriendColumn *owners = datafriend_column_get(s, before);
        DatafriendColumn *column = datafriend_column_get(s, attr);
        if (owners && column) DF_TREE_EACH(&column->entities, fact) {
          DatafriendValues *v = datafriend_integer_rows(owners, datafriend_pair_key(fact.key, attr));
          if (v && !containers_map_get(changes, datafriend_pair_key(v->single, before)))
            return datafriend_fail(s, "release or reapply the producer before changing output lifetime");
        }
      }
    }
    if (datafriend_output_field(a) || !(datafriend_policy_bits(s, &s->policies, a) & POLICY_MANY)) continue;
    uint32_t field = datafriend_ownership_field(s, s->prior_policies ? s->prior_policies : &s->policies, a);
    DatafriendValues *v = datafriend_integer_rows(datafriend_column_get(s, field), p.key);
    if (v && !containers_map_get(changes, datafriend_pair_key(v->single, field)) &&
        !datafriend_box_equal(datafriend_current(s, p.key), (DatafriendBox *)p.value))
      return datafriend_fail(s, "cannot edit a producer-owned set");
  }
  return true;
}

static bool datafriend_engine_commit(DatafriendDatabase *s, ContainersMap *changes, const uint64_t *expected, DatafriendWriter *out,
                   bool *mismatch, uint64_t reserved, const uint64_t *handled, size_t n) {
  if (mismatch)
    *mismatch = false;
  if (!datafriend_writable(s))
    return false;
  if (reserved > s->entity_end && reserved > s->next_entity)
    return datafriend_fail(s, "entity IDs exhausted in namespace");
  /* Only derived facts on existing entities can share the writer. A mixed
   * edit keeps its own atomic commit, including any ID counter change. */
  bool defer = s->batching_local && !expected && !reserved;
  for (size_t i = 0; defer && i < changes->size; ++i) {
    uint64_t key = changes->items[i].key;
    uint32_t storage = datafriend_fact_storage(s, key);
    defer = !datafriend_policy_field((uint32_t)key) &&
            ((storage & DF_TRANSIENT) != 0 || (storage == DF_LOCAL && (key >> 32) < s->next_entity));
  }
  if (!defer && !datafriend_commit_pending(s))
    return false;
  s->recomputed = 0;
  MDB_txn *tx = s->local_tx;
  s->local_tx = NULL;
  DatafriendDiskEdit disk = {0};
  bool ok = false, mutated = tx != NULL;
  uint64_t counter = reserved > s->next_entity ? reserved : s->next_entity;
  size_t transient_adds = 0;
  int64_t presence_bytes = (int64_t)s->presence_bytes;
  bool shared = false;
  ContainersMap previous = {0};
  if (!datafriend_plan_policy(s, changes, &previous, !s->env) || (s->scoped && !datafriend_protect_sets(s, changes)) ||
      !datafriend_memory(s, datafriend_reserve(out, 4)))
    goto done;
  for (size_t i = 0; i < changes->size;) {
    ContainersPair p = changes->items[i];
    DatafriendBox *next = (DatafriendBox *)p.value, *old = datafriend_current(s, p.key);
    uint32_t storage = datafriend_fact_storage(s, p.key);
    uint32_t prior = s->prior_policies ? datafriend_previous_storage(s, p.key) : storage;
    unsigned type = datafriend_member_type(s, &s->policies, (uint32_t)p.key);
    unsigned old_type = s->prior_policies ? datafriend_member_type(s, s->prior_policies, (uint32_t)p.key) : type;
    bool moved = old && (storage != prior || type != old_type);
    if (!datafriend_value_fits(s, (uint32_t)p.key, next, true)) goto done;
    if (s->scoped && p.key == DF_SCHEMA_VERSION && next && counter < DF_SCHEMA_ENTITY_START)
      counter = DF_SCHEMA_ENTITY_START;
    if (storage == DF_PRESENCE && (!s->namespace_id ||
        (!((uint32_t)p.key & ~DF_SCOPE_MASK) && !containers_map_get(&s->policies, (uint32_t)p.key)))) {
      datafriend_fail(s, "reserved storage class");
      goto done;
    }
    if ((uint32_t)p.key < DF_FIRST_ATTRIBUTE) {
      datafriend_fail(s, "attribute zero is reserved");
      goto done;
    }
    if (!moved && datafriend_box_equal(old, next)) {
      datafriend_release(next);
      containers_map_erase(changes, p.key);
      continue;
    }
    ++i;
    if (old && prior == DF_PRESENCE) presence_bytes -= 12 + (int64_t)old->size;
    if (next && storage == DF_PRESENCE) presence_bytes += 12 + (int64_t)next->size;
    if (moved && !(prior & DF_TRANSIENT) && s->env) {
      if (!tx && !datafriend_check(s, mdb_txn_begin(s->env, NULL, 0, &tx))) goto done;
      if (!datafriend_write_fact(s, tx, prior == DF_LOCAL ? s->local : s->db, &disk, p.key,
                      old_type, old, NULL)) goto done;
      shared |= prior == DF_SHARED;
    }
    if (moved && !next) continue;
    if (storage & DF_TRANSIENT) {
      if (next && (!old || !(prior & DF_TRANSIENT)))
        ++transient_adds;
      continue;
    }
    if ((p.key >> 32) < s->entity_end && counter <= (p.key >> 32) &&
        !(s->scoped && datafriend_policy_field((uint32_t)p.key) && (uint32_t)p.key != DF_ATTRIBUTE_ID))
      counter = (p.key >> 32) + 1;
    if (!tx && !datafriend_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)))
      goto done;
    shared |= storage == DF_SHARED;
    MDB_dbi table = storage == DF_LOCAL ? s->local : s->db;
    if (!datafriend_write_fact(s, tx, table, &disk, p.key, type, moved ? NULL : old, next))
      goto done;
  }
  if (tx && s->prior_policies) {
    bool multi = s->namespace_id != 0;
    MDB_val k = datafriend_val(datafriend_text("codec")), v;
    if (!datafriend_check(s, mdb_get(tx, s->meta, &k, &v))) goto done;
    if (!datafriend_equal(datafriend_span(v.mv_data, v.mv_size), datafriend_text(datafriend_schema_codec(multi)))) {
      v = datafriend_val(datafriend_text(containers_map_get(&s->policies, 0) ? datafriend_schema_codec(multi) : datafriend_policy_codec(multi)));
      if (!datafriend_check(s, mdb_put(tx, s->meta, &k, &v, 0))) goto done;
    }
  }
  if (presence_bytes > 65536 - 4) {
    datafriend_fail(s, "presence image exceeds 64 KiB");
    goto done;
  }
  if (transient_adds &&
      !datafriend_memory(s, containers_map_reserve(&s->transient, s->transient.size + transient_adds)))
    goto done;
  if (!tx && (counter != s->next_entity || expected) &&
      !datafriend_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)))
    goto done;
  if (counter != s->next_entity && !datafriend_write_counter(s, tx, counter))
    goto done;
  if (expected) {
    uint64_t hash;
    if (!datafriend_fingerprint(s, tx, &hash))
      goto done;
    if (hash != *expected) {
      if (mismatch)
        *mismatch = true;
      ok = true;
      goto done;
    }
  }
  if (s->trace)
    datafriend_trace_writes(s, changes);
  if (!changes->size && counter == s->next_entity) {
    datafriend_u32(out, 0);
    ok = true;
    goto done;
  }
  datafriend_routes_reset(s);
  if (!datafriend_route_changes(s, changes, false))
    goto done;
  mutated = true;
  for (size_t i = 0; i < changes->size; ++i)
    if (!datafriend_index_fact(s, changes->items[i].key, (DatafriendBox *)changes->items[i].value))
      goto done;
  if (!datafriend_route_changes(s, changes, true))
    goto done;
  uint64_t recomputed = 0;
  for (size_t i = 0; i < s->affected.size; ++i) {
    DatafriendQuery *q = (DatafriendQuery *)(uintptr_t)s->affected.items[i].key;
    ++recomputed;
    datafriend_changes_clear(q->result);
    if (q->local) {
      for (size_t j = 0; j < q->affected.size; ++j)
        if (!datafriend_evaluate(s, q, true, (uint32_t)q->affected.items[j].key, true))
          goto done;
    } else if (!datafriend_evaluate(s, q, false, 0, true))
      goto done;
  }
  /* A point edit should only visit subscribers of the affected queries.
   * Direct views and range IDs are sorted together below. */
  datafriend_u32(out, 0);
  for (size_t i = 0; i < s->affected.size; ++i) {
    DatafriendQuery *q = (DatafriendQuery *)(uintptr_t)s->affected.items[i].key;
    if (!q->updated)
      continue;
#ifdef DATAFRIEND_IPC
    if (q->subscribers && q->result->membership)
      datafriend_host_membership(q);
#endif
    if (q->view_id)
      datafriend_u64(out, q->view_id);
    for (size_t j = 0; j < q->extra_views.size; ++j)
      datafriend_u64(out, q->extra_views.items[j].key);
    if (q->indexes && !datafriend_ranges_update(q, out))
      goto done;
  }
  if (!datafriend_memory(s, !out->failed))
    goto done;
  uint32_t count = (uint32_t)((out->size - 4) / 8);
  /* Dense views are usually ordered. Ranges can add many IDs in arbitrary order. */
  uint8_t *ids = out->data + 4;
  /* Filter this publication before it is sorted or deferred. Never mute a
   * live watch: nested edits can still change the same result. */
  if (n) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < count; ++i) {
      uint64_t id = datafriend_integer(datafriend_span(ids + i * 8, 8));
      size_t j = 0;
      while (j < n && handled[j] != id)
        ++j;
      if (j == n) {
        if (kept != i)
          memcpy(ids + kept * 8, ids + i * 8, 8);
        ++kept;
      }
    }
    count = kept;
    out->size = 4 + (size_t)count * 8;
  }
  for (size_t i = 1; i < count; ++i)
    if (datafriend_compare_subscription(ids + 8 * (i - 1), ids + 8 * i) > 0) {
      qsort(ids, count, 8, datafriend_compare_subscription);
      break;
    }
  for (unsigned i = 0; i < 4; ++i)
    out->data[i] = (uint8_t)(count >> (24 - 8 * i));
  if (!defer) {
    MDB_txn *writer = tx;
    tx = NULL;
    if (!datafriend_finish_write(s, writer))
      goto done;
  }
  /* Publication cannot fail. Capacity was reserved before touching the indexes. */
  if (s->scoped)
    for (size_t i = 0; i < changes->size; i++) {
      ContainersPair p = changes->items[i];
      uint32_t current = datafriend_fact_storage(s, p.key);
      uint32_t prior = s->prior_policies ? datafriend_previous_storage(s, p.key) : current;
      if (!((current | prior) & DF_TRANSIENT)) continue;
      if (current == DF_PRESENCE || prior == DF_PRESENCE)
        ++s->presence_revision;
      ContainersPair *old = containers_map_get(&s->transient, p.key);
      if (old)
        datafriend_release((DatafriendBox *)old->value);
      if (p.value && (current & DF_TRANSIENT))
        containers_map_put(&s->transient, p.key, (uintptr_t)datafriend_retain((DatafriendBox *)p.value));
      else
        containers_map_erase(&s->transient, p.key);
    }
  s->presence_bytes = (size_t)presence_bytes;
  s->next_entity = counter;
  if (shared || !s->scoped)
    ++s->revision;
  s->recomputed = recomputed;
  if (s->tracking && shared) datafriend_publish_records(s, &disk);
  ok = true;
done:
  if (tx && ok && defer)
    s->local_tx = tx;
  else if (tx)
    mdb_txn_abort(tx);
  datafriend_writer_free(&disk.encoded);
  datafriend_records_free(&disk.changed);
  datafriend_finish_policy(s, ok && !(mismatch && *mismatch));
  if (!ok && mutated)
    datafriend_recover_views(s);
  return ok;
}
bool datafriend_commit(DatafriendDatabase *s, ContainersMap *changes, const uint64_t *expected, DatafriendWriter *out,
               bool *mismatch) {
  return datafriend_engine_commit(s, changes, expected, out, mismatch, 0, NULL, 0);
}
static bool datafriend_change(DatafriendDatabase *s, ContainersMap *changes, uint64_t key, DatafriendBytes bytes, bool present) {
  DatafriendBox *box = present ? datafriend_fact_box(s, bytes) : NULL;
  if (present && !datafriend_memory(s, box != NULL))
    return false;
  ContainersPair *old = containers_map_get(changes, key);
  DatafriendBox *previous = old ? (DatafriendBox *)old->value : NULL;
  if (!datafriend_memory(s, containers_map_put(changes, key, (uintptr_t)box))) {
    datafriend_release(box);
    return false;
  }
  datafriend_release(previous);
  return true;
}
static bool datafriend_triples(DatafriendDatabase *s, DatafriendReader *r, ContainersMap *changes, bool add) {
  uint32_t count = datafriend_count(r, 16);
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t id = datafriend_read64(r);
    uint32_t attr = datafriend_read32(r);
    DatafriendBytes value = datafriend_read_blob(r);
    if (r->failed)
      return datafriend_fail(s, "truncated triples");
    if (id > UINT32_MAX || !attr || (s->scoped && datafriend_output_field(attr)) || value.size > DF_LOCAL_VALUE_MAX)
      return datafriend_fail(s, "invalid triple");
    uint64_t key = datafriend_pair_key((uint32_t)id, attr);
    if (add) {
      if (!datafriend_change(s, changes, key, value, true))
        return false;
    } else {
      ContainersPair *pending = containers_map_get(changes, key);
      DatafriendBox *old = pending ? (DatafriendBox *)pending->value : datafriend_current(s, key);
      if (old && datafriend_equal(datafriend_box_bytes(old), value) && !datafriend_change(s, changes, key, value, false))
        return false;
    }
  }
  return !r->failed || datafriend_fail(s, "truncated triples");
}
static bool datafriend_decode_entity(DatafriendDatabase *s, uint64_t id, DatafriendBytes input, ContainersMap *changes) {
  if (id > UINT32_MAX || input.size > 64 * 1024 * 1024)
    return datafriend_fail(s, "invalid entity record");
  DatafriendReader r = {input, false};
  uint64_t expected = datafriend_read64(&r);
  if (r.failed || datafriend_fact_hash(id, r.data) != expected)
    return datafriend_fail(s, "entity fingerprint mismatch");
  if (datafriend_read8(&r) != 2)
    return datafriend_fail(s, "unsupported entity codec");
  uint32_t n = datafriend_count(&r, 8);
  uint32_t previous = 0;
  for (uint32_t i = 0; i < n; ++i) {
    uint32_t attr = datafriend_read32(&r);
    DatafriendBytes v = datafriend_read_blob(&r);
    if (!attr || datafriend_fact_storage(s, attr) != DF_SHARED || v.size > datafriend_attribute_limit(s, attr) ||
        (i && attr <= previous))
      return datafriend_fail(s, "noncanonical entity attributes");
    previous = attr;
    if (!datafriend_change(s, changes, datafriend_pair_key((uint32_t)id, attr), v, true))
      return false;
  }
  return datafriend_end(&r) || datafriend_fail(s, "invalid entity record");
}
static bool datafriend_imports(DatafriendDatabase *s, DatafriendReader *r, ContainersMap *changes, bool entities) {
  uint32_t count = datafriend_count(r, 9);
  ContainersMap seen = {0};
  bool ok = false;
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t key = datafriend_read64(r);
    unsigned present = datafriend_read8(r);
    DatafriendBytes value = {0};
    if (present)
      value = datafriend_read_blob(r);
    if (r->failed || present > 1 || containers_map_get(&seen, key)) {
      datafriend_fail(s, "invalid or duplicate imported record");
      goto done;
    }
    if (!datafriend_memory(s, containers_map_put(&seen, key, 0)))
      goto done;
    if (entities) {
      if (key > UINT32_MAX) {
        datafriend_fail(s, "entity ID exceeds uint32 range");
        goto done;
      }
      DF_COLUMNS(s, column) {
        uint64_t fact = datafriend_pair_key((uint32_t)key, (uint32_t)column.key);
        if (datafriend_fact_storage(s, fact) == DF_SHARED && datafriend_current(s, fact) &&
            !datafriend_change(s, changes, fact, datafriend_span(NULL, 0), false))
          goto done;
      }
      if (present && !datafriend_decode_entity(s, key, value, changes))
        goto done;
    } else {
      if (datafriend_fact_storage(s, key) != DF_SHARED) {
        datafriend_fail(s, "cannot import private attribute");
        goto done;
      }
      DatafriendBytes bytes = {0};
      if (present && !datafriend_fact_decode(s, key, value, &bytes))
        goto done;
      if (!datafriend_change(s, changes, key, bytes, present != 0))
        goto done;
    }
  }
  ok = !r->failed;
done:
  containers_map_free(&seen);
  return ok;
}
static bool datafriend_export_entity(DatafriendDatabase *s, uint32_t id, DatafriendWriter *out) {
  ContainersMap attrs = {0};
  DatafriendWriter body = {0};
  bool ok = false;
  DF_COLUMNS(s, column) {
    uint32_t a = (uint32_t)column.key;
    if (datafriend_fact_storage(s, a) != DF_SHARED)
      continue;
    DatafriendBox *box = datafriend_current(s, datafriend_pair_key(id, a));
    if (box && !datafriend_memory(s, containers_map_put(&attrs, a, (uintptr_t)box)))
      goto done;
  }
  if (attrs.size > 1)
    qsort(attrs.items, attrs.size, sizeof(*attrs.items), containers_key_compare);
  datafriend_u8(&body, 2);
  datafriend_u32(&body, (uint32_t)attrs.size);
  for (size_t i = 0; i < attrs.size; ++i) {
    datafriend_u32(&body, (uint32_t)attrs.items[i].key);
    datafriend_blob(&body, datafriend_box_bytes((DatafriendBox *)attrs.items[i].value));
  }
  if (!datafriend_memory(s, !body.failed))
    goto done;
  datafriend_u64(out, datafriend_fact_hash(id, datafriend_written(&body)));
  datafriend_append(out, body.data, body.size);
  ok = datafriend_memory(s, !out->failed);
done:
  containers_map_free(&attrs);
  datafriend_writer_free(&body);
  return ok;
}
static bool datafriend_exports(DatafriendDatabase *s, bool entities, DatafriendWriter *out) {
  MDB_txn *tx = NULL;
  MDB_cursor *cursor = NULL;
  bool ok = false;
  uint32_t count = 0;
  DatafriendWriter record = {0};
  if (!datafriend_healthy(s) || !datafriend_check(s, mdb_txn_begin(s->env, NULL, MDB_RDONLY, &tx)) ||
      !datafriend_check(s, mdb_cursor_open(tx, s->db, &cursor)))
    goto done;
  datafriend_u32(out, 0);
  MDB_val v;
  int rc;
  uint64_t previous = 0;
  LittlebearRecordId id = 0;
  for (MDB_cursor_op op = s->namespace_id ? MDB_SET_RANGE : MDB_FIRST;; op = MDB_NEXT) {
    rc = datafriend_disk_next(cursor, s->namespace_id, op, &id, &v);
    if (rc) break;
    uint64_t key = datafriend_primary(id);
    if (entities) key >>= 32;
    if (count && previous == key) continue;
    previous = key;
    record.size = 0;
    if (entities) {
      if (!datafriend_export_entity(s, (uint32_t)key, &record)) goto done;
    } else {
      DatafriendBox *box = datafriend_current(s, key);
      if (!box || !datafriend_fact_encode(s, key, datafriend_box_bytes(box), &record)) goto done;
    }
    datafriend_u64(out, key);
    datafriend_blob(out, datafriend_written(&record));
    ++count;
  }
  if (!datafriend_check(s, rc == MDB_NOTFOUND ? 0 : rc) || !datafriend_memory(s, !out->failed))
    goto done;
  for (unsigned i = 0; i < 4; ++i)
    out->data[i] = (uint8_t)(count >> (24 - 8 * i));
  ok = true;
done:
  datafriend_writer_free(&record);
  if (cursor)
    mdb_cursor_close(cursor);
  if (tx)
    mdb_txn_abort(tx);
  return ok;
}
static bool datafriend_view_exists(DatafriendDatabase *s, uint64_t id) {
  return containers_map_get(&s->views, id) != NULL || datafriend_fail(s, "unknown view");
}
int datafriend_call(void *handle, const uint8_t *input, size_t size, DatafriendBuffer *out) {
  DatafriendDatabase *s = handle;
  *out = (DatafriendBuffer){0};
  if (!s || s->client || !input || size > 64 * 1024 * 1024) {
    datafriend_error(out, "invalid request");
    return 1;
  }
  s->error = NULL;
  DatafriendReader r = {datafriend_span(input, size), false};
  DatafriendWriter w = {0};
  ContainersMap changes = {0}, adds = {0};
  bool ok = false;
  unsigned op = 0;
  if (datafriend_read8(&r) != 2) {
    datafriend_fail(s, "unsupported API version");
    goto done;
  }
  op = datafriend_read8(&r);
  if (!datafriend_healthy(s) && op != 11)
    goto done;
  switch (op) {
  case 1: {
    uint64_t id;
    if (!datafriend_memory(s, datafriend_reserve(&w, 8)) || !datafriend_wire_subscribe(s, r.data, &id))
      goto done;
    datafriend_u64(&w, id);
    ok = true;
    break;
  }
  case 2: {
    uint64_t id = datafriend_read64(&r);
    if (!datafriend_end(&r) || !datafriend_view_exists(s, id))
      goto done;
    ok = datafriend_view_encode(s, ((DatafriendQuery *)containers_map_get(&s->views, id)->value)->result, &w);
    break;
  }
  case 3:
  case 10: {
    if (op == 3) {
      uint64_t id = datafriend_read64(&r);
      if (!datafriend_view_exists(s, id))
        goto done;
    }
    if (!datafriend_triples(s, &r, &changes, false) || !datafriend_triples(s, &r, &changes, true) || !datafriend_end(&r))
      goto done;
    ok = datafriend_commit(s, &changes, NULL, &w, NULL);
    break;
  }
  case 4: {
    uint64_t id = datafriend_read64(&r);
    if (!datafriend_end(&r))
      goto done;
    datafriend_wire_unsubscribe(s, id);
    ok = true;
    break;
  }
  case 5: {
    if (!datafriend_end(&r) || !datafriend_writable(s) || !datafriend_commit_pending(s) || !datafriend_memory(s, datafriend_reserve(&w, 8)))
      goto done;
    if (s->next_entity >= s->entity_end) {
      datafriend_fail(s, "entity IDs exhausted in namespace");
      goto done;
    }
    MDB_txn *tx = NULL;
    if (!datafriend_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)))
      goto done;
    if (!datafriend_write_counter(s, tx, s->next_entity + 1)) {
      mdb_txn_abort(tx);
      goto done;
    }
    if (!datafriend_check(s, mdb_txn_commit(tx)))
      goto done;
    datafriend_engine_written(s);
    datafriend_u64(&w, s->next_entity++);
    ok = true;
    break;
  }
  case 6:
  case 12:
    if (datafriend_end(&r))
      ok = datafriend_exports(s, op == 6, &w);
    break;
  case 7:
  case 13:
    if (datafriend_imports(s, &r, &changes, op == 7) && datafriend_end(&r))
      ok = datafriend_commit(s, &changes, NULL, &w, NULL);
    break;
  case 8: {
    uint32_t n = datafriend_count(&r, 16);
    for (uint32_t i = 0; i < n; ++i) {
      uint64_t id = datafriend_read64(&r);
      if (!datafriend_view_exists(s, id) || !datafriend_triples(s, &r, &changes, false) || !datafriend_triples(s, &r, &adds, true))
        goto done;
    }
    if (!datafriend_end(&r))
      goto done;
    for (size_t i = 0; i < adds.size; ++i) {
      ContainersPair p = adds.items[i];
      if (!datafriend_change(s, &changes, p.key, datafriend_box_bytes((DatafriendBox *)p.value), true))
        goto done;
    }
    ok = datafriend_commit(s, &changes, NULL, &w, NULL);
    break;
  }
  case 9: {
    uint64_t id = datafriend_read64(&r), entity = datafriend_read64(&r);
    uint32_t a = datafriend_read32(&r);
    if (!datafriend_end(&r) || !datafriend_view_exists(s, id) || entity > UINT32_MAX)
      goto done;
    DatafriendView *v = ((DatafriendQuery *)containers_map_get(&s->views, id)->value)->result;
    ContainersPair *p = containers_map_get(&v->facts, datafriend_pair_key((uint32_t)entity, a));
    datafriend_u8(&w, p != NULL);
    if (p) {
      datafriend_u64(&w, entity);
      datafriend_u32(&w, a);
      datafriend_blob(&w, datafriend_box_bytes((DatafriendBox *)p->value));
    }
    ok = true;
    break;
  }
  case 11:
    if (datafriend_end(&r))
      ok = datafriend_flush(s);
    break;
  case 14: {
    unsigned command = datafriend_read8(&r);
    DatafriendBytes packet = datafriend_read_blob(&r);
    if (datafriend_end(&r))
      ok = datafriend_sync(s, command, packet, &w);
    break;
  }
  case 15: {
    DatafriendBytes packet = datafriend_read_blob(&r);
    if (datafriend_end(&r))
      ok = datafriend_sync_apply(s, packet, &w);
    break;
  }
  default:
    datafriend_fail(s, "unknown operation");
    break;
  }
done:
  datafriend_boxes_free(&changes);
  datafriend_boxes_free(&adds);
  if (ok) {
    if (op == 3 || op == 7 || op == 8 || op == 10 || op == 13 || op == 15)
      datafriend_notify(s, datafriend_written(&w));
    return datafriend_reply(&w, out);
  }
  const char *failure = s->error;
  if (op == 3 || op == 7 || op == 8 || op == 10 || op == 13 || op == 15)
    datafriend_notify_reset(s);
  s->error = failure;
  datafriend_writer_free(&w);
  datafriend_error(out, s->error ? s->error : "invalid request packet");
  return 1;
}

/* The edit is independent of the caller as soon as append returns.
 * Retain immutable sets until we need their wire image. Scalar edits and
 * caller spans keep their existing storage in the reusable byte buffer. */
static bool datafriend_edit_encode(DatafriendEdit *e, DatafriendEditItem *item, DatafriendValue value) {
  DatafriendWriter w = {e->data, e->size, e->bytes_capacity, false};
  item->offset = w.size;
  bool ok = datafriend_encode_value(&w, value, DF_LOCAL_VALUE_MAX);
  item->size = w.size - item->offset;
  e->data = w.data;
  e->size = w.size;
  e->bytes_capacity = w.capacity;
  return ok;
}
static bool datafriend_edit_append(DatafriendEdit *e, uint32_t entity, uint32_t attribute, DatafriendValue value,
                        unsigned op) {
  if (e->failed) return false;
  if ((op != EDIT_DELETE && !attribute) ||
      !containers_array_reserve(&e->items, &e->capacity, e->count + 1, sizeof(DatafriendEditItem)))
    goto fail;
  DatafriendEditItem item = {.entity = entity, .attribute = attribute, .op = op};
  if (op == EDIT_SET || op == EDIT_RETRACT || (op == EDIT_OUTPUTS && !datafriend_is_empty(value))) {
    if (datafriend_defer_value(value)) {
      item.deferred = true;
      item.retained = datafriend_value_retain(value);
    } else if (!datafriend_edit_encode(e, &item, value))
      goto fail;
  }
  ((DatafriendEditItem *)e->items)[e->count++] = item;
  return true;
fail:
  e->failed = true;
  return false;
}
#include "datafriend_producers.h"

#ifdef DATAFRIEND_IPC
bool datafriend_edit_outputs(DatafriendEdit *e, uint32_t id, uint32_t field, DatafriendValue outputs) {
  if (field != DF_OUTPUTS && field != DF_INSTANCE_OUTPUTS) return false;
  return datafriend_edit_append(e, id, field, outputs, EDIT_OUTPUTS);
}
#endif
bool datafriend_set(DatafriendEdit *e, uint32_t id, uint32_t a, DatafriendValue v) {
  if (datafriend_is_empty(v)) return datafriend_unset(e, id, a);
  return datafriend_edit_append(e, id, a, v, EDIT_SET);
}
bool datafriend_unset(DatafriendEdit *e, uint32_t id, uint32_t a) {
  return datafriend_edit_append(e, id, a, datafriend_encoded(NULL, 0), EDIT_UNSET);
}
bool datafriend_edit_retract(DatafriendEdit *e, uint32_t id, uint32_t a, DatafriendValue v) {
  return datafriend_edit_append(e, id, a, v, EDIT_RETRACT);
}
bool datafriend_edit_delete(DatafriendEdit *e, uint32_t id) {
  return datafriend_edit_append(e, id, 0, datafriend_encoded(NULL, 0), EDIT_DELETE);
}
uint32_t datafriend_edit_reserve_entities(DatafriendEdit *e, DatafriendDatabase *s, uint32_t count) {
  if (!s || !count || e->failed || (e->ns && e->ns != s) || !datafriend_writable(s))
    goto fail;
  if (!e->first_entity) {
#ifdef DATAFRIEND_IPC
    if (s->client && !datafriend_client_counter(s))
      goto fail;
#endif
    e->ns = s;
    e->first_entity = e->next_entity = s->next_entity;
  }
  if (e->next_entity >= s->entity_end || count > s->entity_end - e->next_entity)
    goto fail;
  uint32_t first = (uint32_t)e->next_entity;
  e->next_entity += count;
  return first;
fail:
  e->failed = true;
  return 0;
}
uint32_t datafriend_edit_create_entity(DatafriendEdit *e, DatafriendDatabase *s) {
  return datafriend_edit_reserve_entities(e, s, 1);
}
#include "datafriend_schema.h"
void datafriend_edit_clear(DatafriendEdit *e) {
  DatafriendEditItem *items = e->items;
  for (size_t i = 0; i < e->count; ++i)
    if (items[i].deferred) datafriend_value_release(&items[i].retained);
  e->count = e->size = 0;
  e->failed = false;
  e->ns = NULL;
  e->first_entity = e->next_entity = 0;
}
void datafriend_edit_free(DatafriendEdit *e) {
  datafriend_edit_clear(e);
  free(e->items);
  free(e->data);
  memset(e, 0, sizeof(*e));
}
DatafriendStatus datafriend_edit_apply_traced(DatafriendDatabase *s, DatafriendEdit *e, DatafriendEditTrace *out) {
  if (!out)
    return datafriend_edit_apply(s, e);
  out->count = 0;
  out->unavailable = true;
  out->truncated = false;
  if (!s || out->view_count > DF_TRACE_VIEWS)
    return datafriend_edit_apply(s, e);
  for (unsigned i = 0; i < out->view_count; ++i)
    out->views[i] = (DatafriendTraceView){.view = out->views[i].view};
  DatafriendTraceContext context = {*e, out, NULL};
  s->trace = &context;
  DatafriendStatus status = datafriend_edit_apply(s, e);
  s->trace = NULL;
  return status;
}

typedef struct DatafriendSubmission {
  DatafriendEdit edit;
  DatafriendFailure failure;
  struct DatafriendSubmission *next;
} DatafriendSubmission;

DatafriendStatus datafriend_edit_apply_async(DatafriendDatabase *s, DatafriendEdit *e, DatafriendFailure failure) {
  if (!s) return DF_ERROR;
  s->error = NULL;
  if (!e || e->failed || (e->ns && e->ns != s)) {
    datafriend_fail(s, "invalid or mismatched edit");
    return DF_ERROR;
  }
  if (!datafriend_healthy(s)) return DF_ERROR;
#ifdef DATAFRIEND_IPC
  if (s->client && !s->remote_writable) {
    datafriend_fail(s, "read-only database");
    return DF_ERROR;
  }
#endif
  if (s->queued >= 256) {
    datafriend_fail(s, "edit queue full");
    return DF_ERROR;
  }
  DatafriendSubmission *item = DATAFRIEND_MALLOC(sizeof *item);
  if (!datafriend_memory(s, item != NULL)) return DF_ERROR;
  *item = (DatafriendSubmission){*e, failure, NULL};
  *e = (DatafriendEdit){0};
  if (s->last) s->last->next = item;
  else s->first = item;
  s->last = item;
  ++s->queued;
  return DF_OK;
}

bool datafriend_database_drain(DatafriendDatabase *s) {
  if (!s || !s->queued) return false;
  if (s->draining || s->notifying || s->batching_local) return true;
  s->draining = true;
  unsigned count = s->queued;
  while (count-- && !s->batching_local) {
    DatafriendSubmission *item = s->first;
    s->first = item->next;
    if (!s->first) s->last = NULL;
    --s->queued;
    bool connected = s->client && !s->scope->poisoned;
    DatafriendStatus status = datafriend_edit_apply(s, &item->edit);
    datafriend_edit_free(&item->edit);
    DatafriendFailure failure = item->failure;
    free(item);
    if (status != DF_OK && failure.callback) {
      if (connected && s->scope->poisoned) status = DF_UNKNOWN;
      failure.callback(failure.context, status);
    }
  }
  s->draining = false;
  return s->queued != 0;
}

DatafriendStatus datafriend_edit_apply(DatafriendDatabase *s, DatafriendEdit *e) {
  return datafriend_edit_apply_except(s, e, NULL, 0);
}
DatafriendStatus datafriend_edit_apply_except(DatafriendDatabase *s, DatafriendEdit *e, const uint64_t *handled, size_t count) {
  ContainersMap changes = {0};
  DatafriendWriter out = {0};
  bool ok = false;
  bool *skip = NULL;
  if (!s) {
    datafriend_edit_clear(e);
    return DF_ERROR;
  }
  s->error = NULL;
  if (!datafriend_writable(s))
    goto done;
  if (e->failed || (count && !handled)) {
    datafriend_fail(s, "invalid edit or allocation failure");
    goto done;
  }
  if (e->ns && e->ns != s) {
    datafriend_fail(s, "edit belongs to a different namespace");
    goto done;
  }
  bool outputs = false, patches = false;
  /* Both the local engine and IPC consume the same prepared bytes. */
  DatafriendEditItem *items = e->items;
  for (size_t i = 0; i < e->count; ++i) {
    if (items[i].op == EDIT_PRODUCER_OPEN) {
      datafriend_fail(s, "unfinished producer");
      goto done;
    }
    if (items[i].op == EDIT_OUTPUTS) {
      if (!s->scoped) {
        datafriend_fail(s, "producer requires a scoped namespace");
        goto done;
      }
      outputs = true;
      patches |= items[i].patch;
    } else if (s->scoped && datafriend_output_field(items[i].attribute)) {
      datafriend_fail(s, "producer outputs are read-only");
      goto done;
    }
    if (items[i].deferred &&
        !datafriend_edit_encode(e, &items[i], datafriend_borrow(&items[i].retained))) {
      datafriend_fail(s, "oversized value or allocation failure");
      goto done;
    }
  }
  if (s->trace) s->trace->edit = *e;
#ifdef DATAFRIEND_IPC
  if (s->client)
    return datafriend_client_edit(s, e, handled, count);
#endif
  if (e->first_entity && e->first_entity != s->next_entity) {
    datafriend_fail(s, "entity allocation changed while building batch");
    goto done;
  }
  if (outputs && !patches && (skip = datafriend_instance_diff(s, e, false))) outputs = false;
  for (size_t i = 0; i < e->count; ++i) {
    if (skip && skip[i]) continue;
    DatafriendEditItem item = items[i];
    uint64_t key = datafriend_pair_key(item.entity, item.attribute);
    DatafriendBytes bytes = datafriend_span(e->data ? e->data + item.offset : NULL, item.size);
    if (bytes.size > DF_LOCAL_VALUE_MAX) {
      datafriend_fail(s, "oversized value");
      goto done;
    }
    if (item.op == EDIT_OUTPUTS) {
      if (containers_map_get(&changes, datafriend_pair_key(item.entity, DF_INSTANCE_OUTPUTS)) ||
          containers_map_get(&changes, datafriend_pair_key(item.entity, DF_OUTPUTS))) {
        datafriend_fail(s, "producer applied more than once in one edit");
        goto done;
      }
      if (!datafriend_change(s, &changes, key, bytes, bytes.size != 0)) goto done;
    } else if (item.op == EDIT_DELETE) {
      for (uint32_t field = DF_OUTPUTS; s->scoped && field <= DF_INSTANCE_OUTPUTS; ++field) {
        uint64_t owned = datafriend_pair_key(item.entity, field);
        ContainersPair *pending = containers_map_get(&changes, owned);
        if (pending && pending->value) {
          datafriend_fail(s, "cannot delete a producer with pending outputs");
          goto done;
        }
        if (datafriend_current(s, owned)) outputs = true;
      }
      DF_COLUMNS(s, column) {
        key = datafriend_pair_key(item.entity, (uint32_t)column.key);
        ContainersPair *p = containers_map_get(&changes, key);
        if ((p ? p->value != 0 : datafriend_current(s, key) != NULL) &&
            !datafriend_change(s, &changes, key, datafriend_span(NULL, 0), false))
          goto done;
      }
      for (size_t a = 0; a < changes.size; ++a) {
        ContainersPair *p = &changes.items[a];
        if (p->key >> 32 == item.entity) {
          datafriend_release((DatafriendBox *)p->value);
          p->value = 0;
        }
      }
    } else if (item.op == EDIT_RETRACT) {
      ContainersPair *p = containers_map_get(&changes, key);
      DatafriendBox *old = p ? (DatafriendBox *)p->value : datafriend_current(s, key);
      if (old && datafriend_equal(datafriend_box_bytes(old), bytes) && !datafriend_change(s, &changes, key, bytes, false))
        goto done;
    } else if (!datafriend_change(s, &changes, key, bytes, item.op == EDIT_SET))
      goto done;
  }
  if (outputs && !(patches ? datafriend_plan_instance_patches(s, &changes, e) : datafriend_plan_outputs(s, &changes, e)))
    goto done;
  ok = datafriend_engine_commit(s, &changes, NULL, &out, NULL, e->next_entity, handled, count);
done:
  free(skip);
  s->trace = NULL; /* never attribute reentrant writes to the enclosing edit */
  datafriend_boxes_free(&changes);
  datafriend_edit_clear(e);
  const char *failure = s->error;
  if (ok)
    datafriend_notify(s, datafriend_written(&out));
  else
    datafriend_notify_reset(s);
  if (!ok)
    s->error = failure;
  datafriend_writer_free(&out);
  return ok ? DF_OK : DF_ERROR;
}
DatafriendStatus datafriend_database_flush(DatafriendDatabase *s) {
#ifdef DATAFRIEND_IPC
  if (s && s->client)
    return datafriend_client_flush(s) ? DF_OK : DF_ERROR;
#endif
  return s && datafriend_flush(s) ? DF_OK : DF_ERROR;
}
