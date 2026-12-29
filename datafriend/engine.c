#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "store.h"
#include "core.h"
#include <sys/stat.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
static MDB_val val(df_bytes b) {
  MDB_val v = {b.size, (void *)b.data};
  return v;
}
static df_store *owner(df_store *s) { return s->database ? s->database->owner : s; }
static void written(df_store *s) {
  s = owner(s);
  if (s->flushing)
    df_flush_written(&s->flusher);
}
static bool writable(df_store *s) {
  df_store *db = owner(s);
  return df_healthy(s) && (!db->flushing || df_check(s, df_flush_check(&db->flusher)));
}
static int sync_fd(void *ctx) {
  df_store *s = ctx;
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
static MDB_val counter_key(df_store *s, uint8_t key[5]) {
  if (!s->namespace_id)
    return val(df_text("next_entity"));
  key[0] = 'C';
  df_store32(key + 1, s->namespace_id);
  return val(df_span(key, 5));
}
static bool read_counter(df_store *s, MDB_txn *tx) {
  uint8_t key[5];
  MDB_val k = counter_key(s, key), v;
  int rc = mdb_get(tx, s->meta, &k, &v);
  if (rc == MDB_NOTFOUND)
    return true;
  if (!df_check(s, rc))
    return false;
  if (v.mv_size != 8)
    return df_fail(s, "invalid entity counter");
  s->next_entity = df_integer(df_span(v.mv_data, 8));
  return (s->next_entity >= DF_FIRST_ALLOCATED_ENTITY && s->next_entity <= UINT64_C(1) + UINT32_MAX) ||
         df_fail(s, "invalid entity counter");
}
static bool write_counter(df_store *s, MDB_txn *tx, uint64_t counter) {
  uint8_t bytes[8];
  df_store64(bytes, counter);
  uint8_t key[5];
  MDB_val k = counter_key(s, key), v = val(df_span(bytes, 8));
  return df_check(s, mdb_put(tx, s->meta, &k, &v, 0));
}
static uint64_t hash_parts(const uint8_t *k, size_t n, df_bytes bytes) {
  XXH64_state_t state;
  XXH64_reset(&state, 0);
  XXH64_update(&state, k, n);
  XXH64_update(&state, bytes.data, bytes.size);
  return XXH64_digest(&state);
}
static uint64_t fact_hash(uint64_t key, df_bytes bytes) {
  uint8_t k[8];
  df_store64(k, key);
  return hash_parts(k, sizeof(k), bytes);
}
uint64_t df_hash_bytes(const void *p, size_t n) { return df_hash(df_span(p, n)); }
uint64_t df_hash_record(uint64_t key, const void *p, size_t n) {
  return fact_hash(key, df_span(p, n));
}
bool df_fact_encode(df_store *s, uint64_t key, df_bytes value, df_writer *w) {
  if (value.size > df_attribute_limit(s, (uint32_t)key))
    return df_fail(s, "oversized value");
  df_u64(w, fact_hash(key, value));
  df_append(w, value.data, value.size);
  return df_memory(s, !w->failed);
}
bool df_fact_decode(df_store *s, uint64_t key, df_bytes record, df_bytes *out) {
  if (record.size < 8 || record.size - 8 > df_attribute_limit(s, (uint32_t)key))
    return df_fail(s, "invalid fact record size");
  *out = df_span(record.data + 8, record.size - 8);
  if (fact_hash(key, *out) != df_integer(record))
    return df_fail(s, "fact fingerprint mismatch");
  return true;
}
bool df_fingerprint(df_store *s, MDB_txn *tx, uint64_t *out) {
  MDB_agg aggregate = {0};
  if (!df_check(s, df_disk_range(tx, s->db, s->namespace_id, 0, 0, &aggregate)))
    return false;
  *out = df_integer(df_span(aggregate.mv_agg_hashes, 8));
  return true;
}
#include "attribute_policy.inc"
#include "persistence.inc"
bool df_rebuild(df_store *s) {
  df_indexes_free(s);
  MDB_txn *tx = NULL;
  if (!df_check(s, mdb_txn_begin(s->env, NULL, MDB_RDONLY, &tx)))
    return false;
  bool ok =
      (!s->namespace_id || read_counter(s, tx)) && load_policy(s, tx) && load_table(s, tx, s->db, DF_SHARED) &&
      (!s->scoped || load_table(s, tx, s->local, DF_LOCAL));
  mdb_txn_abort(tx);
  for (size_t i = 0; ok && i < s->transient.size; i++) {
    ct_pair p = s->transient.items[i];
    ok = df_index_fact(s, p.key, (df_box *)p.value);
  }
  return ok;
}
static bool directories(df_store *s, char *path) {
  for (char *p = path + 1; *p; ++p)
    if (*p == '/') {
      *p = 0;
      int rc = mkdir(path, 0700);
      *p = '/';
      if (rc && errno != EEXIST)
        return df_fail(s, strerror(errno));
    }
  if (mkdir(path, 0700) && errno != EEXIST)
    return df_fail(s, strerror(errno));
  return true;
}
static bool configure_map(df_store *s, size_t map_bytes) {
  return df_check(s, mdb_env_create(&s->env)) &&
         df_check(s, mdb_env_set_mapsize(s->env, map_bytes)) &&
         df_check(s, mdb_env_set_maxdbs(s->env, 3));
}
static bool open_tables(df_store *s, bool multi);
static bool open_store(df_store *s, char *path, size_t map_bytes, bool multi) {
  if (!directories(s, path))
    return false;
  size_t n = strlen(path);
  char *lock = malloc(n + 18);
  if (!df_memory(s, lock != NULL))
    return false;
  memcpy(lock, path, n);
  memcpy(lock + n, "/datafriend.owner", 18);
  s->lock = open(lock, O_CREAT | O_RDWR, 0600);
  free(lock);
  if (s->lock < 0 || flock(s->lock, LOCK_EX | LOCK_NB))
    return df_fail(s, "Datafriend directory already owned or inaccessible");
  if (!configure_map(s, map_bytes) ||
      !df_check(s, mdb_env_open(s->env, path, MDB_NOTLS | (s->mode == 1 ? 0 : MDB_NOSYNC), 0600)))
    return false;
  if (s->mode == 2) {
    if (!df_check(s, mdb_env_get_fd(s->env, &s->fd)) ||
        !df_check(s, df_flush_init(&s->flusher, sync_fd, s, 100)))
      return false;
    s->flushing = true;
  }
  return open_tables(s, multi);
}
// Older clients infer storage from key bits. Refuse a downgrade once a
// database contains a policy that could redirect a write or publish it.
static const char *policy_codec(bool multi) {
#ifdef LB_MEMBER_IDS
  return multi ? "datafriend/9;xor64;ns32;ea32;member64"
               : "datafriend/8;xor64;ea32;member64";
#else
  return multi ? "datafriend/7;xor64;ns32;ea32;attribute-v1"
               : "datafriend/6;xor64;ea32;attribute-v1";
#endif
}
static bool open_tables(df_store *s, bool multi) {
  MDB_txn *tx = NULL;
  bool ok = false;
  if (!df_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)) ||
      !df_check(s, mdb_dbi_open(tx, "meta", MDB_CREATE, &s->meta)))
    goto done;
#ifdef LB_MEMBER_IDS
  const char *codec = policy_codec(multi);
#else
  const char *codec = multi ? "datafriend/5;xor64;ns32;ea32;fact-v1"
                            : "datafriend/4;xor64;ea32;fact-v1";
  const char *previous_codec =
      "datafriend/3;xor64;ea32;fact-v1;c38a3ce80a9e1f45bceb40cdb20f70059a0d871b6b95c41c7ebe84fbfcf1ac19";
  const char *old_codec =
      "datafriend/"
      "3;xor64;ea32;fact-v1;6105b134821d2173f88730e7bb22129a95388014580dd34caf7ee8d7062ec667";
#endif
  MDB_val k = val(df_text("codec")), v = val(df_text(codec)), existing;
  int rc = mdb_get(tx, s->meta, &k, &existing);
  bool fresh = rc == MDB_NOTFOUND;
  if (fresh) {
    if (!df_check(s, mdb_put(tx, s->meta, &k, &v, 0)))
      goto done;
  } else {
    if (!df_check(s, rc))
      goto done;
    df_bytes stored = df_span(existing.mv_data, existing.mv_size);
#ifndef LB_MEMBER_IDS
    if (!multi && (df_equal(stored, df_text(old_codec)) ||
                   df_equal(stored, df_text(previous_codec)))) {
      if (!df_check(s, mdb_put(tx, s->meta, &k, &v, 0)))
        goto done;
      stored = df_text(codec);
    }
#endif
    if (!df_equal(stored, df_text(codec)) && !df_equal(stored, df_text(policy_codec(multi)))) {
      df_fail(s, "incompatible Datafriend codec");
      goto done;
    }
  }
  if (!df_check(s,
                mdb_dbi_open(tx, "facts", MDB_CREATE | MDB_AGG_ENTRIES | MDB_AGG_HASHSUM, &s->db)))
    goto done;
  if (fresh) {
    if (!df_check(s, mdb_set_hash_offset(tx, s->db, 0)))
      goto done;
  } else {
    int offset;
    if (!df_check(s, mdb_get_hash_offset(tx, s->db, &offset)))
      goto done;
    if (offset) {
      df_fail(s, "incompatible hash offset");
      goto done;
    }
  }
  /* In legacy stores the presence of local is the persistent opt-in marker. */
  rc = mdb_dbi_open(tx, "local", multi ? MDB_CREATE : 0, &s->local);
  if ((multi || rc != MDB_NOTFOUND) && !df_check(s, rc))
    goto done;
  s->scoped = rc == 0;
  if (!multi) {
    k = val(df_text("namespace"));
    rc = mdb_get(tx, s->meta, &k, &existing);
    v = val(df_span(s->scope->name, s->scope->name_size));
    if (rc == MDB_NOTFOUND) {
      if (!df_check(s, mdb_put(tx, s->meta, &k, &v, 0)))
        goto done;
    } else if (!df_check(s, rc))
      goto done;
    else if (!df_equal(df_span(existing.mv_data, existing.mv_size), df_span(v.mv_data, v.mv_size))) {
      df_fail(s, "store belongs to another namespace");
      goto done;
    }
    if (!read_counter(s, tx))
      goto done;
  }
  {
    MDB_txn *commit = tx;
    tx = NULL;
    if (!df_check(s, mdb_txn_commit(commit)))
      goto done;
  }
  written(s);
  ok = multi || df_rebuild(s);
done:
  if (tx)
    mdb_txn_abort(tx);
  return ok;
}
void *df_alloc(size_t size) { return malloc(size); }
void df_free(void *p) { free(p); }
uint32_t df_api_version(void) { return 2; }
df_store *df_new_store(const uint8_t *name, size_t namesize, int mode, df_buffer *out) {
  df_store *s = calloc(1, sizeof(*s));
  df_namespace_info *scope = calloc(1, sizeof(*scope) + namesize + 1);
  if (!s || !scope) {
    free(s);
    free(scope);
    df_error(out, "out of memory");
    return NULL;
  }
  scope->refs = 1;
  scope->name_size = namesize;
  memcpy(scope->name, name, namesize);
  s->scope = scope;
  s->lock = -1;
  s->mode = mode;
  s->next_entity = DF_FIRST_ALLOCATED_ENTITY;
  s->next_view = 1;
#ifdef DATAFRIEND_TESTING
  int rc = pthread_mutex_init(&s->test_mutex, NULL);
  if (rc) {
    free(s);
    free(scope);
    df_error(out, strerror(rc));
    return NULL;
  }
#endif
  return s;
}
static bool upgrade_ownership(df_store *);
static df_store *open_directory(const uint8_t *path, size_t n, const uint8_t *name,
                                size_t namesize, int mode, size_t mapsize, bool multi,
                                df_buffer *out) {
  *out = (df_buffer){0};
  if (!path || !n || n > 32768 || memchr(path, 0, n) || !name || !namesize || namesize > 1024 ||
      mode < 0 || mode > 2) {
    df_error(out, "invalid directory, namespace or durability");
    return NULL;
  }
  df_store *s = df_new_store(name, namesize, mode, out);
  if (!s)
    return NULL;
  char *directory = malloc(n + 1);
  if (!directory) {
    df_error(out, "out of memory");
    df_close(s);
    return NULL;
  }
  memcpy(directory, path, n);
  directory[n] = 0;
  bool ok = open_store(s, directory, mapsize, multi) && (multi || upgrade_ownership(s));
  free(directory);
  if (!ok) {
    df_error(out, s->error);
    df_close(s);
    return NULL;
  }
  return s;
}
void *df_open_sized(const uint8_t *path, size_t n, const uint8_t *name, size_t namesize, int mode,
                    size_t mapsize, df_buffer *out) {
  return open_directory(path, n, name, namesize, mode, mapsize, false, out);
}
df_database *df_open_pages(size_t capacity, unsigned page_size, const MDB_page_io *io, df_buffer *out) {
  *out = (df_buffer){0};
  df_database *db = calloc(1, sizeof(*db));
  if (!db) {
    df_error(out, "out of memory");
    return NULL;
  }
  df_store *s = db->owner = df_new_store((const uint8_t *)"database", 8, DF_BUFFERED, out);
  if (s && configure_map(s, capacity) &&
      df_check(s, mdb_env_open_memory(s->env, page_size, io)) && open_tables(s, true))
    return db;
  if (s) {
    df_error(out, s->error);
    df_close(s);
  }
  free(db);
  return NULL;
}
df_database *df_database_open(const char *path, df_durability mode, size_t mapsize, df_buffer *out) {
  df_database *db = calloc(1, sizeof(*db));
  if (!db) {
    df_error(out, "out of memory");
    return NULL;
  }
  db->owner = open_directory((const uint8_t *)path, path ? strlen(path) : 0,
                             (const uint8_t *)"database", 8, mode,
                             mapsize ? mapsize : (size_t)1 << 30, true, out);
  if (!db->owner) {
    free(db);
    return NULL;
  }
  return db;
}
df_store *df_store_open_scoped(const df_options *options, df_buffer *out) {
  df_store *s = df_store_open(options, out);
  if (!s || s->scoped)
    return s;
  DF_COLUMNS(s, column)
    if (column.key & DF_SCOPE_MASK) {
      df_fail(s, "existing shared attribute uses reserved storage bits");
      goto failed;
    }
  MDB_txn *tx = NULL;
  if (!df_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)))
    goto failed;
  if (!df_check(s, mdb_dbi_open(tx, "local", MDB_CREATE, &s->local))) {
    mdb_txn_abort(tx);
    goto failed;
  }
  if (!df_check(s, mdb_txn_commit(tx)))
    goto failed;
  s->scoped = true;
  written(s);
  return s;
failed:
  df_error(out, s->error);
  df_close(s);
  return NULL;
}
void *df_open_namespace(const uint8_t *path, size_t n, const uint8_t *name, size_t namesize,
                        int mode, df_buffer *out) {
  return df_open_sized(path, n, name, namesize, mode, (size_t)1 << 30, out);
}
void *df_open(const uint8_t *path, size_t n, int mode, df_buffer *out) {
  return df_open_namespace(path, n, (const uint8_t *)"default", 7, mode, out);
}
static void recover_views(df_store *s) {
  const char *failure = s->error;
  bool recovered = df_rebuild(s);
  for (size_t i = 0; recovered && i < s->groups.size; ++i)
    for (df_query *q = (df_query *)s->groups.items[i].value; q; q = q->next) {
#ifdef DATAFRIEND_IPC
      df_host_reset(q);
#endif
      df_boxes_clear(&q->result->facts);
      df_changes_clear(q->result);
      q->result->reset = true;
      if (!df_evaluate(s, q, false, 0, false) || !df_ranges_update(q, NULL)) {
        recovered = false;
        break;
      }
    }
  if (!recovered)
    s->scope->poisoned = true;
  else if (s->view)
    df_union_rebuild(s);
  s->error = failure;
}
/* Consumes the writer, if any. */
static bool finish_write(df_store *s, MDB_txn *tx) {
#ifdef DATAFRIEND_TESTING
  if (s->fail_commit) {
    s->fail_commit = false;
    if (tx)
      mdb_txn_abort(tx);
    return df_fail(s, "injected commit failure");
  }
#endif
  if (tx) {
    if (!df_check(s, mdb_txn_commit(tx)))
      return false;
    written(s);
  }
  return true;
}
static bool commit_local(df_store *s) {
  MDB_txn *tx = s->local_tx;
  s->local_tx = NULL;
  if (!tx || finish_write(s, tx))
    return true;
  const char *failure = s->error;
  recover_views(s);
  df_notify_reset(s);
  s->error = failure;
  return false;
}
/* AELMDB has one writer per environment. A nested edit in another store
 * may arrive from a watch before the outer local batch has ended. */
static bool commit_pending(df_store *s) {
  df_store *batch = s->database ? s->database->batch : s;
  return !batch || commit_local(batch) || df_fail(s, batch->error);
}
df_status df_local_batch_begin(df_store *s) {
  if (!s || !writable(s))
    return DF_ERROR;
  if (s->client || !s->scoped || s->batching_local || s->notifying || (s->database && s->database->batch)) {
    df_fail(s, "local batch requires an idle scoped store");
    return DF_ERROR;
  }
  if (s->database)
    s->database->batch = s;
  s->batching_local = true;
  return DF_OK;
}
df_status df_local_batch_end(df_store *s) {
  if (!s)
    return DF_ERROR;
  if (!s->batching_local || s->notifying) {
    df_fail(s, "cannot end local batch outside its owning scope");
    return DF_ERROR;
  }
  s->batching_local = false;
  if (s->database)
    s->database->batch = NULL;
  return commit_local(s) ? DF_OK : DF_ERROR;
}
static void destroy_store(df_store *s) {
  s->batching_local = false;
  if (!commit_local(s))
    fprintf(stderr, "Datafriend final local commit failed: %s\n", s->error);
  df_sync_cancel(s);
  if (s->flushing) {
    int rc = df_flush_stop(&s->flusher);
    if (rc)
      fprintf(stderr, "Datafriend final flush failed: %s\n", strerror(rc));
    df_flush_destroy(&s->flusher);
  }
  df_writer_free(&s->resume);
  df_watches_free(s);
  df_queries_free(s);
  df_indexes_free(s);
  df_boxes_free(&s->transient);
  ct_map_free(&s->policies);
  df_records_free(&s->journal);
  if (s->env && !s->database)
    mdb_env_close(s->env);
  if (s->lock >= 0) {
    flock(s->lock, LOCK_UN);
    close(s->lock);
  }
#ifdef DATAFRIEND_IPC
  if (s->client)
    df_client_close(s);
#endif
  df_namespace_info_release(s->scope);
#ifdef DATAFRIEND_TESTING
  pthread_mutex_destroy(&s->test_mutex);
#endif
  free(s);
}
void df_close(void *handle) {
  df_store *s = handle;
  if (s && !s->notifying && !s->database && !s->namespace_users)
    destroy_store(s);
}
static bool flush(df_store *s) {
  df_store *db = owner(s);
  return commit_pending(s) &&
         df_check(s, db->flushing ? df_flush_barrier(&db->flusher) : mdb_env_sync(db->env, 1));
}
int df_close_checked(void *handle, df_buffer *out) {
  df_store *s = handle;
  *out = (df_buffer){0};
  if (s && s->database) {
    df_error(out, "namespace belongs to its database");
    return 1;
  }
  if (s && (s->notifying || s->namespace_users)) {
    df_error(out, s->namespace_users ? "remove namespace watches before close"
                                     : "cannot close store during notification");
    return 1;
  }
  bool ok = !s || s->client || flush(s);
  if (!ok)
    df_error(out, s->error);
  df_close(s);
  return ok ? 0 : 1;
}
df_status df_database_close(df_database *db, df_buffer *out) {
  *out = (df_buffer){0};
  if (!db)
    return DF_OK;
  if (db->batch) {
    df_error(out, "finish local batch before closing database");
    return DF_ERROR;
  }
  for (size_t i = 0; i < db->stores.size; ++i) {
    df_store *s = (df_store *)db->stores.items[i].value;
    if (s->notifying || s->network_owner || s->namespace_users) {
      df_error(out, "detach stores, remove namespace watches and finish callbacks before closing database");
      return DF_ERROR;
    }
  }
#ifdef DATAFRIEND_IPC
  df_host_close(db);
#endif
  for (size_t i = 0; i < db->stores.size; ++i)
    destroy_store((df_store *)db->stores.items[i].value);
  ct_map_free(&db->stores);
  df_status status = df_store_close(db->owner, out);
  free(db);
  return status;
}

/* N + name -> local ID, C + local ID -> next entity. Zero denotes legacy
 * keys. Allocate the name and advance the high water mark atomically. */
static bool namespace_id(df_database *db, MDB_val name, uint32_t *id, bool create) {
  df_store *s = db->owner;
  MDB_txn *tx = NULL;
  if (!df_check(s, mdb_txn_begin(s->env, NULL, MDB_RDONLY, &tx)))
    return false;
  MDB_val v;
  int rc = mdb_get(tx, s->meta, &name, &v);
  if (!rc) {
    df_reader r = {df_span(v.mv_data, v.mv_size), false};
    *id = df_read32(&r);
    bool valid = *id && df_end(&r);
    mdb_txn_abort(tx);
    return valid || df_fail(s, "invalid namespace ID");
  }
  mdb_txn_abort(tx);
  if (rc != MDB_NOTFOUND)
    return df_check(s, rc);
  if (!create)
    return df_fail(s, "unknown namespace");
  if (!writable(s))
    return false;
  df_store *batch = db->batch;
  if (batch && !commit_local(batch))
    return df_fail(s, batch->error);
  if (!df_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)))
    return false;
  MDB_val last = val(df_text("last_namespace"));
  rc = mdb_get(tx, s->meta, &last, &v);
  *id = 0;
  if (!rc) {
    df_reader r = {df_span(v.mv_data, v.mv_size), false};
    *id = df_read32(&r);
    if (!*id || !df_end(&r) || *id == UINT32_MAX) {
      mdb_txn_abort(tx);
      return df_fail(s, "invalid or exhausted namespace counter");
    }
  } else if (rc != MDB_NOTFOUND) {
    mdb_txn_abort(tx);
    return df_check(s, rc);
  }
  uint8_t bytes[4];
  ++*id;
  df_store32(bytes, *id);
  v = val(df_span(bytes, 4));
  if (!df_check(s, mdb_put(tx, s->meta, &last, &v, 0)) ||
      !df_check(s, mdb_put(tx, s->meta, &name, &v, MDB_NOOVERWRITE))) {
    mdb_txn_abort(tx);
    return false;
  }
  if (!df_check(s, mdb_txn_commit(tx)))
    return false;
  written(s);
  return true;
}
static df_store *open_namespace(df_database *db, const char *name, df_buffer *out, bool create) {
  *out = (df_buffer){0};
  size_t n = name ? strlen(name) : 0;
  uint8_t key[1025];
  key[0] = 'N';
  if (!db || !n || n >= sizeof(key) || n >= (size_t)mdb_env_get_maxkeysize(db->owner->env)) {
    df_error(out, "invalid database or namespace name");
    return NULL;
  }
  memcpy(key + 1, name, n);
  uint32_t id;
  df_store *root = db->owner;
  if (!namespace_id(db, val(df_span(key, n + 1)), &id, create)) {
    df_error(out, root->error);
    return NULL;
  }
  ct_pair *cached = ct_map_get(&db->stores, id);
  if (cached)
    return (df_store *)cached->value;
  df_store *s = df_new_store((const uint8_t *)name, n, root->mode, out);
  if (!s)
    return NULL;
  s->database = db;
  s->host = db->host;
  s->namespace_id = id;
  s->env = root->env;
  s->db = root->db;
  s->meta = root->meta;
  s->local = root->local;
  s->scoped = true;
  if (!df_rebuild(s) || !upgrade_ownership(s) || !df_memory(s, ct_map_put(&db->stores, id, (uintptr_t)s))) {
    df_error(out, s->error);
    destroy_store(s);
    return NULL;
  }
  return s;
}
df_store *df_namespace_open(df_database *db, const char *name, df_buffer *out) {
  return open_namespace(db, name, out, true);
}
df_store *df_namespace_find(df_database *db, const char *name, df_buffer *out) {
  return open_namespace(db, name, out, false);
}
uint64_t df_revision(void *p) { return ((df_store *)p)->revision; }
uint64_t df_recomputed(void *p) { return ((df_store *)p)->recomputed; }
void df_namespace(void *p, const uint8_t **bytes, size_t *size) {
  df_store *s = p;
  *bytes = (const uint8_t *)s->scope->name;
  *size = s->scope->name_size;
}
#ifdef DATAFRIEND_TESTING
uint64_t df_test_transaction_id(void *p) {
  MDB_envinfo info;
  df_store *s = p;
  return !s->env || mdb_env_info(s->env, &info) ? UINT64_MAX : info.me_last_txnid;
}
void df_test_commit_failure(void *p) { ((df_store *)p)->fail_commit = true; }
void df_test_flush_failure(void *p, int fail) {
  df_store *s = owner(p);
  pthread_mutex_lock(&s->test_mutex);
  s->fail_flush = fail != 0;
  pthread_mutex_unlock(&s->test_mutex);
}
uint64_t df_test_flush_attempts(void *p) {
  df_store *s = owner(p);
  return s->flushing ? df_flush_attempts(&s->flusher) : 0;
}
#endif
/* Subscription IDs are encoded most significant byte first. */
static int compare_subscription(const void *a, const void *b) { return memcmp(a, b, 8); }

/* The normalized map has discarded idempotent writes. Resolve attribution
 * against that map while the original values are still indexed. */
static void trace_writes(df_store *s, const ct_map *changes) {
  df_trace_context *t = s->trace;
  df_edit_trace *out = t->out;
  t->changes = changes;
  out->unavailable = false;
  out->truncated = changes->size > DF_TRACE_WRITES;
  out->count = out->truncated ? DF_TRACE_WRITES : (unsigned)changes->size;
  for (unsigned i = 0; i < out->count; ++i) {
    ct_pair p = changes->items[i];
    out->writes[i] = (df_trace_write){p.key, SIZE_MAX, !p.value};
  }
  const edit_item *items = t->edit.items;
  for (size_t i = 0; i < t->edit.count; ++i) {
    edit_item item = items[i];
    if (s->scoped && (item.op == EDIT_OUTPUTS || item.op == EDIT_DELETE)) {
      /* Attribute implicit withdrawals to the producer execution in the trace. */
      for (uint32_t field = DF_OUTPUTS; field <= DF_INSTANCE_OUTPUTS; ++field) {
        df_box *old = df_current(s, df_pair_key(item.entity, field));
        if (!old) continue;
        df_value keys = df_box_ref(old);
        for (unsigned j = 0; j < out->count; ++j) {
          df_trace_write *w = &out->writes[j];
          if (w->removed && w->item == SIZE_MAX && df_contains(keys, df_int((int64_t)w->key)))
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
        if (out->writes[j].key >> 32 == item.entity && df_output_field((uint32_t)out->writes[j].key))
          out->writes[j].item = i;
      continue;
    }
    uint64_t key = df_pair_key(item.entity, item.attribute);
    const ct_pair *p = ct_map_get(changes, key);
    if (!p || (size_t)(p - changes->items) >= out->count)
      continue;
    df_trace_write *w = &out->writes[p - changes->items];
    if (item.op == EDIT_RETRACT) {
      df_bytes prior;
      if (w->item == SIZE_MAX) {
        df_box *old = df_current(s, key);
        if (!old)
          continue;
        prior = df_box_bytes(old);
      } else {
        edit_item prev = items[w->item];
        if (prev.op != EDIT_SET)
          continue;
        prior = df_span(t->edit.data + prev.offset, prev.size);
      }
      if (!df_equal(prior, df_span(t->edit.data + item.offset, item.size)))
        continue;
    }
    w->item = i;
  }
}

/* Each edit updates indexes and views before publication. Local batches
 * keep the writer open between edits. On failure all local views are
 * reconstructed from the last successful storage commit. */
static df_values *output_owners(df_column *owners, uint64_t key) {
  if (!owners) return NULL;
  uint8_t data[9] = {df_integer_value};
  df_store64(data + 1, key);
  df_bytes b = df_span(data, sizeof(data));
  return df_values_find(owners, b, df_hash(b));
}

/* Only producer planning and instance replacement need the logical lifetime.
 * Ordinary column reads continue to route directly by attribute ID. */
static uint32_t ownership_field(const df_store *s, const ct_map *policies, uint32_t a) {
  uint32_t bits = df_policy_bits(s, policies, a);
  if (!(bits & DF_TRANSIENT)) return DF_OUTPUTS;
  if (bits & POLICY_INSTANCE) return DF_INSTANCE_OUTPUTS;
#ifdef DF_DEFAULT_INSTANCE
  if (!ct_map_get(policies, a) && DF_DEFAULT_INSTANCE(a)) return DF_INSTANCE_OUTPUTS;
#endif
  return DF_SESSION_OUTPUTS;
}

/* Check before pruning unchanged ownership rows. A producer can change a
 * set without changing its output keys. Ordinary edits have no such row. */
static bool protect_sets(df_store *s, ct_map *changes) {
  if (!df_column_get(s, DF_OUTPUTS) && !df_column_get(s, DF_SESSION_OUTPUTS) &&
      !df_column_get(s, DF_INSTANCE_OUTPUTS)) return true;
  for (size_t i = 0; i < changes->size; ++i) {
    ct_pair p = changes->items[i];
    uint32_t a = (uint32_t)p.key;
    // A policy edit cannot turn a worker-local claim into a durable one.
    // An explicit release or re-execution can accompany the policy change.
    if (s->prior_policies && df_policy_field(a)) {
      uint32_t attr = p.key >> 32;
      uint32_t before = ownership_field(s, s->prior_policies, attr);
      if (before != ownership_field(s, &s->policies, attr)) {
        df_column *owners = df_column_get(s, before);
        df_column *column = df_column_get(s, attr);
        if (owners && column) DF_TREE_EACH(&column->entities, fact) {
          df_values *v = output_owners(owners, df_pair_key(fact.key, attr));
          if (v && !ct_map_get(changes, df_pair_key(v->single, before)))
            return df_fail(s, "release or reapply the producer before changing output lifetime");
        }
      }
    }
    if (df_output_field(a) || !(df_policy_bits(s, &s->policies, a) & POLICY_MANY)) continue;
    uint32_t field = ownership_field(s, s->prior_policies ? s->prior_policies : &s->policies, a);
    df_values *v = output_owners(df_column_get(s, field), p.key);
    if (v && !ct_map_get(changes, df_pair_key(v->single, field)) &&
        !df_box_equal(df_current(s, p.key), (df_box *)p.value))
      return df_fail(s, "cannot edit a producer-owned set");
  }
  return true;
}

static bool commit(df_store *s, ct_map *changes, const uint64_t *expected, df_writer *out,
                   bool *mismatch, uint64_t reserved, const uint64_t *handled, size_t n) {
  if (mismatch)
    *mismatch = false;
  if (!writable(s))
    return false;
  /* Only derived facts on existing entities can share the writer. A mixed
   * edit keeps its own atomic commit, including any ID counter change. */
  bool defer = s->batching_local && !expected && !reserved;
  for (size_t i = 0; defer && i < changes->size; ++i) {
    uint64_t key = changes->items[i].key;
    uint32_t storage = df_storage(s, key);
    defer = !df_policy_field((uint32_t)key) &&
            ((storage & DF_TRANSIENT) != 0 || (storage == DF_LOCAL && (key >> 32) < s->next_entity));
  }
  if (!defer && !commit_pending(s))
    return false;
  s->recomputed = 0;
  MDB_txn *tx = s->local_tx;
  s->local_tx = NULL;
  disk_edit disk = {0};
  bool ok = false, mutated = tx != NULL;
  uint64_t counter = reserved > s->next_entity ? reserved : s->next_entity;
  size_t transient_adds = 0;
  int64_t presence_bytes = (int64_t)s->presence_bytes;
  bool shared = false;
  ct_map previous = {0};
  if (!plan_policy(s, changes, &previous) || (s->scoped && !protect_sets(s, changes)) ||
      !df_memory(s, df_reserve(out, 4)))
    goto done;
  for (size_t i = 0; i < changes->size;) {
    ct_pair p = changes->items[i];
    df_box *next = (df_box *)p.value, *old = df_current(s, p.key);
    uint32_t storage = df_storage(s, p.key);
    uint32_t prior = s->prior_policies ? df_previous_storage(s, p.key) : storage;
    unsigned type = df_member_type(s, &s->policies, (uint32_t)p.key);
    unsigned old_type = s->prior_policies ? df_member_type(s, s->prior_policies, (uint32_t)p.key) : type;
    bool moved = old && (storage != prior || type != old_type);
    if (!value_fits(s, (uint32_t)p.key, next)) goto done;
    if (storage == DF_PRESENCE && (!s->namespace_id ||
        (!((uint32_t)p.key & ~DF_SCOPE_MASK) && !ct_map_get(&s->policies, (uint32_t)p.key)))) {
      df_fail(s, "reserved storage class");
      goto done;
    }
    if ((uint32_t)p.key < DF_FIRST_ATTRIBUTE) {
      df_fail(s, "attribute zero is reserved");
      goto done;
    }
    if (!moved && df_box_equal(old, next)) {
      df_release(next);
      ct_map_erase(changes, p.key);
      continue;
    }
    ++i;
    if (old && prior == DF_PRESENCE) presence_bytes -= 12 + (int64_t)old->size;
    if (next && storage == DF_PRESENCE) presence_bytes += 12 + (int64_t)next->size;
    if (moved && !(prior & DF_TRANSIENT) && s->env) {
      if (!tx && !df_check(s, mdb_txn_begin(s->env, NULL, 0, &tx))) goto done;
      if (!write_fact(s, tx, prior == DF_LOCAL ? s->local : s->db, &disk, p.key,
                      old_type, old, NULL)) goto done;
      shared |= prior == DF_SHARED;
    }
    if (moved && !next) continue;
    if (storage & DF_TRANSIENT) {
      if (next && (!old || !(prior & DF_TRANSIENT)))
        ++transient_adds;
      continue;
    }
    if (!tx && !df_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)))
      goto done;
    shared |= storage == DF_SHARED;
    MDB_dbi table = storage == DF_LOCAL ? s->local : s->db;
    if (!write_fact(s, tx, table, &disk, p.key, type, moved ? NULL : old, next))
      goto done;
    if (!(s->scoped && df_policy_field((uint32_t)p.key)) && counter < (p.key >> 32) + 1)
      counter = (p.key >> 32) + 1;
  }
  if (tx && s->prior_policies) {
    MDB_val k = val(df_text("codec")), v = val(df_text(policy_codec(s->namespace_id != 0)));
    if (!df_check(s, mdb_put(tx, s->meta, &k, &v, 0))) goto done;
  }
  if (presence_bytes > 65536 - 4) {
    df_fail(s, "presence image exceeds 64 KiB");
    goto done;
  }
  if (transient_adds &&
      !df_memory(s, ct_map_reserve(&s->transient, s->transient.size + transient_adds)))
    goto done;
  if (!tx && (counter != s->next_entity || expected) &&
      !df_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)))
    goto done;
  if (counter != s->next_entity && !write_counter(s, tx, counter))
    goto done;
  if (expected) {
    uint64_t hash;
    if (!df_fingerprint(s, tx, &hash))
      goto done;
    if (hash != *expected) {
      if (mismatch)
        *mismatch = true;
      ok = true;
      goto done;
    }
  }
  if (s->trace)
    trace_writes(s, changes);
  if (!changes->size && counter == s->next_entity) {
    df_u32(out, 0);
    ok = true;
    goto done;
  }
  df_routes_reset(s);
  if (!df_route_changes(s, changes, false))
    goto done;
  mutated = true;
  for (size_t i = 0; i < changes->size; ++i)
    if (!df_index_fact(s, changes->items[i].key, (df_box *)changes->items[i].value))
      goto done;
  if (!df_route_changes(s, changes, true))
    goto done;
  uint64_t recomputed = 0;
  for (size_t i = 0; i < s->affected.size; ++i) {
    df_query *q = (df_query *)(uintptr_t)s->affected.items[i].key;
    ++recomputed;
    df_changes_clear(q->result);
    if (q->local) {
      for (size_t j = 0; j < q->affected.size; ++j)
        if (!df_evaluate(s, q, true, (uint32_t)q->affected.items[j].key, true))
          goto done;
    } else if (!df_evaluate(s, q, false, 0, true))
      goto done;
  }
  /* A point edit should only visit subscribers of the affected queries.
   * Direct views and range IDs are sorted together below. */
  df_u32(out, 0);
  for (size_t i = 0; i < s->affected.size; ++i) {
    df_query *q = (df_query *)(uintptr_t)s->affected.items[i].key;
    if (!q->updated)
      continue;
#ifdef DATAFRIEND_IPC
    if (q->subscribers && q->result->membership)
      df_host_membership(q);
#endif
    if (q->view_id)
      df_u64(out, q->view_id);
    for (size_t j = 0; j < q->extra_views.size; ++j)
      df_u64(out, q->extra_views.items[j].key);
    if (q->indexes && !df_ranges_update(q, out))
      goto done;
  }
  if (!df_memory(s, !out->failed))
    goto done;
  uint32_t count = (uint32_t)((out->size - 4) / 8);
  /* Dense views are usually ordered. Ranges can add many IDs in arbitrary order. */
  uint8_t *ids = out->data + 4;
  /* Filter this publication before it is sorted or deferred. Never mute a
   * live watch: nested edits can still change the same result. */
  if (n) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < count; ++i) {
      uint64_t id = df_integer(df_span(ids + i * 8, 8));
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
    if (compare_subscription(ids + 8 * (i - 1), ids + 8 * i) > 0) {
      qsort(ids, count, 8, compare_subscription);
      break;
    }
  for (unsigned i = 0; i < 4; ++i)
    out->data[i] = (uint8_t)(count >> (24 - 8 * i));
  if (!defer) {
    MDB_txn *writer = tx;
    tx = NULL;
    if (!finish_write(s, writer))
      goto done;
  }
  /* Publication cannot fail. Capacity was reserved before touching the indexes. */
  if (s->scoped)
    for (size_t i = 0; i < changes->size; i++) {
      ct_pair p = changes->items[i];
      uint32_t current = df_storage(s, p.key);
      uint32_t prior = s->prior_policies ? df_previous_storage(s, p.key) : current;
      if (!((current | prior) & DF_TRANSIENT)) continue;
      if (current == DF_PRESENCE || prior == DF_PRESENCE)
        ++s->presence_revision;
      ct_pair *old = ct_map_get(&s->transient, p.key);
      if (old)
        df_release((df_box *)old->value);
      if (p.value && (current & DF_TRANSIENT))
        ct_map_put(&s->transient, p.key, (uintptr_t)df_retain((df_box *)p.value));
      else
        ct_map_erase(&s->transient, p.key);
    }
  s->presence_bytes = (size_t)presence_bytes;
  s->next_entity = counter;
  if (shared || !s->scoped)
    ++s->revision;
  s->recomputed = recomputed;
  if (s->tracking && shared) publish_records(s, &disk);
  ok = true;
done:
  if (tx && ok && defer)
    s->local_tx = tx;
  else if (tx)
    mdb_txn_abort(tx);
  df_writer_free(&disk.encoded);
  df_records_free(&disk.changed);
  finish_policy(s, ok && !(mismatch && *mismatch));
  if (!ok && mutated)
    recover_views(s);
  return ok;
}
bool df_commit(df_store *s, ct_map *changes, const uint64_t *expected, df_writer *out,
               bool *mismatch) {
  return commit(s, changes, expected, out, mismatch, 0, NULL, 0);
}
static bool change(df_store *s, ct_map *changes, uint64_t key, df_bytes bytes, bool present) {
  df_box *box = present ? df_fact_box(s, bytes) : NULL;
  if (present && !df_memory(s, box != NULL))
    return false;
  ct_pair *old = ct_map_get(changes, key);
  df_box *previous = old ? (df_box *)old->value : NULL;
  if (!df_memory(s, ct_map_put(changes, key, (uintptr_t)box))) {
    df_release(box);
    return false;
  }
  df_release(previous);
  return true;
}
static bool triples(df_store *s, df_reader *r, ct_map *changes, bool add) {
  uint32_t count = df_count(r, 16);
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t id = df_read64(r);
    uint32_t attr = df_read32(r);
    df_bytes value = df_read_blob(r);
    if (r->failed)
      return df_fail(s, "truncated triples");
    if (id > UINT32_MAX || !attr || (s->scoped && df_output_field(attr)) || value.size > DF_LOCAL_VALUE_MAX)
      return df_fail(s, "invalid triple");
    uint64_t key = df_pair_key((uint32_t)id, attr);
    if (add) {
      if (!change(s, changes, key, value, true))
        return false;
    } else {
      ct_pair *pending = ct_map_get(changes, key);
      df_box *old = pending ? (df_box *)pending->value : df_current(s, key);
      if (old && df_equal(df_box_bytes(old), value) && !change(s, changes, key, value, false))
        return false;
    }
  }
  return !r->failed || df_fail(s, "truncated triples");
}
static bool decode_entity(df_store *s, uint64_t id, df_bytes input, ct_map *changes) {
  if (id > UINT32_MAX || input.size > 64 * 1024 * 1024)
    return df_fail(s, "invalid entity record");
  df_reader r = {input, false};
  uint64_t expected = df_read64(&r);
  if (r.failed || fact_hash(id, r.data) != expected)
    return df_fail(s, "entity fingerprint mismatch");
  if (df_read8(&r) != 2)
    return df_fail(s, "unsupported entity codec");
  uint32_t n = df_count(&r, 8);
  uint32_t previous = 0;
  for (uint32_t i = 0; i < n; ++i) {
    uint32_t attr = df_read32(&r);
    df_bytes v = df_read_blob(&r);
    if (!attr || df_storage(s, attr) != DF_SHARED || v.size > df_attribute_limit(s, attr) ||
        (i && attr <= previous))
      return df_fail(s, "noncanonical entity attributes");
    previous = attr;
    if (!change(s, changes, df_pair_key((uint32_t)id, attr), v, true))
      return false;
  }
  return df_end(&r) || df_fail(s, "invalid entity record");
}
static bool imports(df_store *s, df_reader *r, ct_map *changes, bool entities) {
  uint32_t count = df_count(r, 9);
  ct_map seen = {0};
  bool ok = false;
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t key = df_read64(r);
    unsigned present = df_read8(r);
    df_bytes value = {0};
    if (present)
      value = df_read_blob(r);
    if (r->failed || present > 1 || ct_map_get(&seen, key)) {
      df_fail(s, "invalid or duplicate imported record");
      goto done;
    }
    if (!df_memory(s, ct_map_put(&seen, key, 0)))
      goto done;
    if (entities) {
      if (key > UINT32_MAX) {
        df_fail(s, "entity ID exceeds uint32 range");
        goto done;
      }
      DF_COLUMNS(s, column) {
        uint64_t fact = df_pair_key((uint32_t)key, (uint32_t)column.key);
        if (df_storage(s, fact) == DF_SHARED && df_current(s, fact) &&
            !change(s, changes, fact, df_span(NULL, 0), false))
          goto done;
      }
      if (present && !decode_entity(s, key, value, changes))
        goto done;
    } else {
      if (df_storage(s, key) != DF_SHARED) {
        df_fail(s, "cannot import private attribute");
        goto done;
      }
      df_bytes bytes = {0};
      if (present && !df_fact_decode(s, key, value, &bytes))
        goto done;
      if (!change(s, changes, key, bytes, present != 0))
        goto done;
    }
  }
  ok = !r->failed;
done:
  ct_map_free(&seen);
  return ok;
}
static bool export_entity(df_store *s, uint32_t id, df_writer *out) {
  ct_map attrs = {0};
  df_writer body = {0};
  bool ok = false;
  DF_COLUMNS(s, column) {
    uint32_t a = (uint32_t)column.key;
    if (df_storage(s, a) != DF_SHARED)
      continue;
    df_box *box = df_current(s, df_pair_key(id, a));
    if (box && !df_memory(s, ct_map_put(&attrs, a, (uintptr_t)box)))
      goto done;
  }
  if (attrs.size > 1)
    qsort(attrs.items, attrs.size, sizeof(*attrs.items), ct_key_compare);
  df_u8(&body, 2);
  df_u32(&body, (uint32_t)attrs.size);
  for (size_t i = 0; i < attrs.size; ++i) {
    df_u32(&body, (uint32_t)attrs.items[i].key);
    df_blob(&body, df_box_bytes((df_box *)attrs.items[i].value));
  }
  if (!df_memory(s, !body.failed))
    goto done;
  df_u64(out, fact_hash(id, df_written(&body)));
  df_append(out, body.data, body.size);
  ok = df_memory(s, !out->failed);
done:
  ct_map_free(&attrs);
  df_writer_free(&body);
  return ok;
}
static bool exports(df_store *s, bool entities, df_writer *out) {
  MDB_txn *tx = NULL;
  MDB_cursor *cursor = NULL;
  bool ok = false;
  uint32_t count = 0;
  df_writer record = {0};
  if (!df_healthy(s) || !df_check(s, mdb_txn_begin(s->env, NULL, MDB_RDONLY, &tx)) ||
      !df_check(s, mdb_cursor_open(tx, s->db, &cursor)))
    goto done;
  df_u32(out, 0);
  MDB_val v;
  int rc;
  uint64_t previous = 0;
  lb_record_id id = 0;
  for (MDB_cursor_op op = s->namespace_id ? MDB_SET_RANGE : MDB_FIRST;; op = MDB_NEXT) {
    rc = df_disk_next(cursor, s->namespace_id, op, &id, &v);
    if (rc) break;
    uint64_t key = df_primary(id);
    if (entities) key >>= 32;
    if (count && previous == key) continue;
    previous = key;
    record.size = 0;
    if (entities) {
      if (!export_entity(s, (uint32_t)key, &record)) goto done;
    } else {
      df_box *box = df_current(s, key);
      if (!box || !df_fact_encode(s, key, df_box_bytes(box), &record)) goto done;
    }
    df_u64(out, key);
    df_blob(out, df_written(&record));
    ++count;
  }
  if (!df_check(s, rc == MDB_NOTFOUND ? 0 : rc) || !df_memory(s, !out->failed))
    goto done;
  for (unsigned i = 0; i < 4; ++i)
    out->data[i] = (uint8_t)(count >> (24 - 8 * i));
  ok = true;
done:
  df_writer_free(&record);
  if (cursor)
    mdb_cursor_close(cursor);
  if (tx)
    mdb_txn_abort(tx);
  return ok;
}
static bool view_exists(df_store *s, uint64_t id) {
  return ct_map_get(&s->views, id) != NULL || df_fail(s, "unknown view");
}
int df_call(void *handle, const uint8_t *input, size_t size, df_buffer *out) {
  df_store *s = handle;
  *out = (df_buffer){0};
  if (!s || s->client || !input || size > 64 * 1024 * 1024) {
    df_error(out, "invalid request");
    return 1;
  }
  s->error = NULL;
  df_reader r = {df_span(input, size), false};
  df_writer w = {0};
  ct_map changes = {0}, adds = {0};
  bool ok = false;
  unsigned op = 0;
  if (df_read8(&r) != 2) {
    df_fail(s, "unsupported API version");
    goto done;
  }
  op = df_read8(&r);
  if (!df_healthy(s) && op != 11)
    goto done;
  switch (op) {
  case 1: {
    uint64_t id;
    if (!df_memory(s, df_reserve(&w, 8)) || !df_wire_subscribe(s, r.data, &id))
      goto done;
    df_u64(&w, id);
    ok = true;
    break;
  }
  case 2: {
    uint64_t id = df_read64(&r);
    if (!df_end(&r) || !view_exists(s, id))
      goto done;
    ok = df_view_encode(s, ((df_query *)ct_map_get(&s->views, id)->value)->result, &w);
    break;
  }
  case 3:
  case 10: {
    if (op == 3) {
      uint64_t id = df_read64(&r);
      if (!view_exists(s, id))
        goto done;
    }
    if (!triples(s, &r, &changes, false) || !triples(s, &r, &changes, true) || !df_end(&r))
      goto done;
    ok = df_commit(s, &changes, NULL, &w, NULL);
    break;
  }
  case 4: {
    uint64_t id = df_read64(&r);
    if (!df_end(&r))
      goto done;
    df_wire_unsubscribe(s, id);
    ok = true;
    break;
  }
  case 5: {
    if (!df_end(&r) || !writable(s) || !commit_pending(s) || !df_memory(s, df_reserve(&w, 8)))
      goto done;
    if (s->next_entity > UINT32_MAX) {
      df_fail(s, "entity IDs exhausted in namespace");
      goto done;
    }
    MDB_txn *tx = NULL;
    if (!df_check(s, mdb_txn_begin(s->env, NULL, 0, &tx)))
      goto done;
    if (!write_counter(s, tx, s->next_entity + 1)) {
      mdb_txn_abort(tx);
      goto done;
    }
    if (!df_check(s, mdb_txn_commit(tx)))
      goto done;
    written(s);
    df_u64(&w, s->next_entity++);
    ok = true;
    break;
  }
  case 6:
  case 12:
    if (df_end(&r))
      ok = exports(s, op == 6, &w);
    break;
  case 7:
  case 13:
    if (imports(s, &r, &changes, op == 7) && df_end(&r))
      ok = df_commit(s, &changes, NULL, &w, NULL);
    break;
  case 8: {
    uint32_t n = df_count(&r, 16);
    for (uint32_t i = 0; i < n; ++i) {
      uint64_t id = df_read64(&r);
      if (!view_exists(s, id) || !triples(s, &r, &changes, false) || !triples(s, &r, &adds, true))
        goto done;
    }
    if (!df_end(&r))
      goto done;
    for (size_t i = 0; i < adds.size; ++i) {
      ct_pair p = adds.items[i];
      if (!change(s, &changes, p.key, df_box_bytes((df_box *)p.value), true))
        goto done;
    }
    ok = df_commit(s, &changes, NULL, &w, NULL);
    break;
  }
  case 9: {
    uint64_t id = df_read64(&r), entity = df_read64(&r);
    uint32_t a = df_read32(&r);
    if (!df_end(&r) || !view_exists(s, id) || entity > UINT32_MAX)
      goto done;
    df_view *v = ((df_query *)ct_map_get(&s->views, id)->value)->result;
    ct_pair *p = ct_map_get(&v->facts, df_pair_key((uint32_t)entity, a));
    df_u8(&w, p != NULL);
    if (p) {
      df_u64(&w, entity);
      df_u32(&w, a);
      df_blob(&w, df_box_bytes((df_box *)p->value));
    }
    ok = true;
    break;
  }
  case 11:
    if (df_end(&r))
      ok = flush(s);
    break;
  case 14: {
    unsigned command = df_read8(&r);
    df_bytes packet = df_read_blob(&r);
    if (df_end(&r))
      ok = df_sync(s, command, packet, &w);
    break;
  }
  case 15: {
    df_bytes packet = df_read_blob(&r);
    if (df_end(&r))
      ok = df_sync_apply(s, packet, &w);
    break;
  }
  default:
    df_fail(s, "unknown operation");
    break;
  }
done:
  df_boxes_free(&changes);
  df_boxes_free(&adds);
  if (ok) {
    if (op == 3 || op == 7 || op == 8 || op == 10 || op == 13 || op == 15)
      df_notify(s, df_written(&w));
    return df_reply(&w, out);
  }
  const char *failure = s->error;
  if (op == 3 || op == 7 || op == 8 || op == 10 || op == 13 || op == 15)
    df_notify_reset(s);
  s->error = failure;
  df_writer_free(&w);
  df_error(out, s->error ? s->error : "invalid request packet");
  return 1;
}

/* The edit is independent of the caller as soon as append returns.
 * Retain immutable sets until we need their wire image. Scalar edits and
 * caller spans keep their existing storage in the reusable byte buffer. */
static bool edit_encode(df_edit *e, edit_item *item, df_value value) {
  df_writer w = {e->data, e->size, e->bytes_capacity, false};
  item->offset = w.size;
  bool ok = df_encode_value(&w, value, DF_LOCAL_VALUE_MAX);
  item->size = w.size - item->offset;
  e->data = w.data;
  e->size = w.size;
  e->bytes_capacity = w.capacity;
  return ok;
}
static bool edit_append(df_edit *e, uint32_t entity, uint32_t attribute, df_value value,
                        unsigned op) {
  if (e->failed) return false;
  if ((op != EDIT_DELETE && !attribute) ||
      !ct_array_reserve(&e->items, &e->capacity, e->count + 1, sizeof(edit_item)))
    goto fail;
  edit_item item = {.entity = entity, .attribute = attribute, .op = op};
  if (op == EDIT_SET || op == EDIT_RETRACT || (op == EDIT_OUTPUTS && !df_is_empty(value))) {
    if (df_defer_value(value)) {
      item.deferred = true;
      item.retained = df_value_retain(value);
    } else if (!edit_encode(e, &item, value))
      goto fail;
  }
  ((edit_item *)e->items)[e->count++] = item;
  return true;
fail:
  e->failed = true;
  return false;
}
#include "producers.inc"

#ifdef DATAFRIEND_IPC
bool df_edit_outputs(df_edit *e, uint32_t id, uint32_t field, df_value outputs) {
  if (field != DF_OUTPUTS && field != DF_INSTANCE_OUTPUTS) return false;
  return edit_append(e, id, field, outputs, EDIT_OUTPUTS);
}
#endif
bool df_set(df_edit *e, uint32_t id, uint32_t a, df_value v) {
  if (df_is_empty(v)) return df_unset(e, id, a);
  return edit_append(e, id, a, v, EDIT_SET);
}
bool df_unset(df_edit *e, uint32_t id, uint32_t a) {
  return edit_append(e, id, a, df_encoded(NULL, 0), EDIT_UNSET);
}
bool df_edit_retract(df_edit *e, uint32_t id, uint32_t a, df_value v) {
  return edit_append(e, id, a, v, EDIT_RETRACT);
}
bool df_edit_delete(df_edit *e, uint32_t id) {
  return edit_append(e, id, 0, df_encoded(NULL, 0), EDIT_DELETE);
}
uint32_t df_edit_create(df_edit *e, df_store *s) {
  if (!s || e->failed || (e->store && e->store != s) || !writable(s))
    goto fail;
  if (!e->first_entity) {
#ifdef DATAFRIEND_IPC
    if (s->client && !df_client_counter(s))
      goto fail;
#endif
    e->store = s;
    e->first_entity = e->next_entity = s->next_entity;
  }
  if (e->next_entity > UINT32_MAX)
    goto fail;
  return (uint32_t)e->next_entity++;
fail:
  e->failed = true;
  return 0;
}
void df_edit_clear(df_edit *e) {
  edit_item *items = e->items;
  for (size_t i = 0; i < e->count; ++i)
    if (items[i].deferred) df_value_release(&items[i].retained);
  e->count = e->size = 0;
  e->failed = false;
  e->store = NULL;
  e->first_entity = e->next_entity = 0;
}
void df_edit_free(df_edit *e) {
  df_edit_clear(e);
  free(e->items);
  free(e->data);
  memset(e, 0, sizeof(*e));
}
df_status df_edit_apply_traced(df_store *s, df_edit *e, df_edit_trace *out) {
  if (!out)
    return df_edit_apply(s, e);
  out->count = 0;
  out->unavailable = true;
  out->truncated = false;
  if (!s || out->view_count > DF_TRACE_VIEWS)
    return df_edit_apply(s, e);
  for (unsigned i = 0; i < out->view_count; ++i)
    out->views[i] = (df_trace_view){.view = out->views[i].view};
  df_trace_context context = {*e, out, NULL};
  s->trace = &context;
  df_status status = df_edit_apply(s, e);
  s->trace = NULL;
  return status;
}

df_status df_edit_apply(df_store *s, df_edit *e) {
  return df_edit_apply_except(s, e, NULL, 0);
}
df_status df_edit_apply_except(df_store *s, df_edit *e, const uint64_t *handled, size_t count) {
  ct_map changes = {0};
  df_writer out = {0};
  bool ok = false;
  if (!s) {
    df_edit_clear(e);
    return DF_ERROR;
  }
  s->error = NULL;
  if (!writable(s))
    goto done;
  if (e->failed || (count && !handled)) {
    df_fail(s, "invalid edit or allocation failure");
    goto done;
  }
  if (e->store && e->store != s) {
    df_fail(s, "edit belongs to a different store");
    goto done;
  }
  bool outputs = false;
  /* Both the local engine and IPC consume the same prepared bytes. */
  edit_item *items = e->items;
  for (size_t i = 0; i < e->count; ++i) {
    if (items[i].op == EDIT_PRODUCER_OPEN) {
      df_fail(s, "unfinished producer");
      goto done;
    }
    if (items[i].op == EDIT_OUTPUTS) {
      if (!s->scoped) {
        df_fail(s, "producer requires a scoped store");
        goto done;
      }
      outputs = true;
    } else if (s->scoped && df_output_field(items[i].attribute)) {
      df_fail(s, "producer outputs are read-only");
      goto done;
    }
    if (items[i].deferred &&
        !edit_encode(e, &items[i], df_borrow(&items[i].retained))) {
      df_fail(s, "oversized value or allocation failure");
      goto done;
    }
  }
  if (s->trace) s->trace->edit = *e;
#ifdef DATAFRIEND_IPC
  if (s->client)
    return df_client_edit(s, e, handled, count);
#endif
  if (e->first_entity && e->first_entity != s->next_entity) {
    df_fail(s, "entity allocation changed while building batch");
    goto done;
  }
  for (size_t i = 0; i < e->count; ++i) {
    edit_item item = ((edit_item *)e->items)[i];
    uint64_t key = df_pair_key(item.entity, item.attribute);
    df_bytes bytes = df_span(e->data ? e->data + item.offset : NULL, item.size);
    if (bytes.size > DF_LOCAL_VALUE_MAX) {
      df_fail(s, "oversized value");
      goto done;
    }
    if (item.op == EDIT_OUTPUTS) {
      if (ct_map_get(&changes, df_pair_key(item.entity, DF_INSTANCE_OUTPUTS)) ||
          ct_map_get(&changes, df_pair_key(item.entity, DF_OUTPUTS))) {
        df_fail(s, "producer applied more than once in one edit");
        goto done;
      }
      if (!change(s, &changes, key, bytes, bytes.size != 0)) goto done;
    } else if (item.op == EDIT_DELETE) {
      for (uint32_t field = DF_OUTPUTS; s->scoped && field <= DF_INSTANCE_OUTPUTS; ++field) {
        uint64_t owned = df_pair_key(item.entity, field);
        ct_pair *pending = ct_map_get(&changes, owned);
        if (pending && pending->value) {
          df_fail(s, "cannot delete a producer with pending outputs");
          goto done;
        }
        if (df_current(s, owned)) outputs = true;
      }
      DF_COLUMNS(s, column) {
        key = df_pair_key(item.entity, (uint32_t)column.key);
        ct_pair *p = ct_map_get(&changes, key);
        if ((p ? p->value != 0 : df_current(s, key) != NULL) &&
            !change(s, &changes, key, df_span(NULL, 0), false))
          goto done;
      }
      for (size_t a = 0; a < changes.size; ++a) {
        ct_pair *p = &changes.items[a];
        if (p->key >> 32 == item.entity) {
          df_release((df_box *)p->value);
          p->value = 0;
        }
      }
    } else if (item.op == EDIT_RETRACT) {
      ct_pair *p = ct_map_get(&changes, key);
      df_box *old = p ? (df_box *)p->value : df_current(s, key);
      if (old && df_equal(df_box_bytes(old), bytes) && !change(s, &changes, key, bytes, false))
        goto done;
    } else if (!change(s, &changes, key, bytes, item.op == EDIT_SET))
      goto done;
  }
  if (outputs && !plan_outputs(s, &changes, e)) goto done;
  ok = commit(s, &changes, NULL, &out, NULL, e->next_entity, handled, count);
done:
  s->trace = NULL; /* never attribute reentrant writes to the enclosing edit */
  df_boxes_free(&changes);
  df_edit_clear(e);
  const char *failure = s->error;
  if (ok)
    df_notify(s, df_written(&out));
  else
    df_notify_reset(s);
  if (!ok)
    s->error = failure;
  df_writer_free(&out);
  return ok ? DF_OK : DF_ERROR;
}
df_status df_store_flush(df_store *s) {
#ifdef DATAFRIEND_IPC
  if (s && s->client)
    return df_client_flush(s) ? DF_OK : DF_ERROR;
#endif
  return s && flush(s) ? DF_OK : DF_ERROR;
}
