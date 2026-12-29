// Exercise the same page callbacks as the browser without JavaScript.
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <string.h>
#include "lmdb.h"

enum { page = 4096, capacity = 1 << 20 };
static unsigned char file[capacity], value[page * 5];
static size_t length, bytes;
static int publishing, flushes, fail_at;

static int load(void *ctx, void *p, size_t size) {
  assert(ctx == file && size == length);
  memcpy(p, file, size);
  return 0;
}
static int write_pages(void *ctx, size_t offset, const void *p, size_t size) {
  assert(ctx == file && offset + size <= capacity && !(size % page) && !(offset % page));
  if (publishing) {
    if (offset < page * 2) {
      assert(flushes == 1 && size == page);
      if (fail_at == 2) {
        memcpy(file + offset, p, page / 2); // torn root
        return EIO;
      }
    } else {
      assert(!flushes);
      if (fail_at == 1) return ENOSPC;
    }
  }
  memcpy(file + offset, p, size);
  if (length < offset + size) length = offset + size;
  bytes += size;
  return 0;
}
static int flush(void *ctx) {
  assert(ctx == file);
  ++flushes;
  return fail_at == 3 && flushes == 1 ? EIO : 0;
}
static MDB_page_io storage(void) {
  return (MDB_page_io){file, length, load, write_pages, flush};
}
static MDB_env *open_map(int expected) {
  MDB_env *env;
  MDB_page_io io = storage();
  assert(!mdb_env_create(&env));
  assert(!mdb_env_set_mapsize(env, capacity));
  assert(mdb_env_open_memory(env, page, length ? &io : NULL) == expected);
  return env;
}
static int edit(MDB_env *env, char c, int large) {
  MDB_txn *tx;
  MDB_dbi db;
  MDB_val key = {1, large ? "a" : "b"}, v = {large ? sizeof(value) : 1, value};
  memset(value, c, v.mv_size);
  bytes = flushes = 0;
  assert(!mdb_txn_begin(env, NULL, 0, &tx));
  assert(!mdb_dbi_open(tx, NULL, 0, &db));
  assert(!mdb_put(tx, db, &key, &v, 0));
  return mdb_txn_commit(tx);
}
static void check(MDB_env *env, char c) {
  MDB_txn *tx;
  MDB_dbi db;
  MDB_val key = {1, "b"}, v;
  assert(!mdb_txn_begin(env, NULL, MDB_RDONLY, &tx));
  assert(!mdb_dbi_open(tx, NULL, 0, &db));
  assert(!mdb_get(tx, db, &key, &v) && v.mv_size == 1 && *(char *)v.mv_data == c);
  key.mv_data = "a";
  assert(!mdb_get(tx, db, &key, &v) && v.mv_size == sizeof(value));
  assert(((char *)v.mv_data)[sizeof(value)-1] == 'L');
  mdb_txn_abort(tx);
}
int main(void) {
  MDB_env *env = open_map(0);
  assert(!edit(env, 'L', 1) && !bytes);
  MDB_page_io io = storage();
  assert(!mdb_env_bind_pages(env, &io) && bytes == length && flushes == 1);
  publishing = 1;
  assert(!edit(env, 'b', 0) && bytes < length && flushes == 2);
  assert(!edit(env, 'L', 1) && bytes > sizeof(value) && flushes == 2);
  mdb_env_close(env);
  for (int fault = 1; fault <= 3; ++fault) {
    env = open_map(0);
    check(env, 'b');
    fail_at = fault;
    assert(edit(env, 'x', 0) == (fault == 1 ? ENOSPC : EIO));
    mdb_env_close(env);
    fail_at = 0;
    env = open_map(0);
    check(env, 'b');
    assert(!edit(env, 'b', 0));
    mdb_env_close(env);
  }
  memset(file, 0, 2 * page);
  mdb_env_close(open_map(MDB_INVALID));
  return 0;
}
