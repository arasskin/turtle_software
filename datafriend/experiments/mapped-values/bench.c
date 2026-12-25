#define _DARWIN_C_SOURCE
#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <malloc/malloc.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "store.h"
#include "borrow.h"

extern void *lab_base(MDB_env *);
#ifdef MAPPED
extern size_t lab_pages, lab_rows, lab_moved, lab_neighbors;
#define LABEL "mapped"
#else
size_t lab_pages, lab_rows, lab_moved, lab_neighbors;
#define LABEL "boxed"
#endif
static uint32_t seed = 130241;
static uint32_t rnd(void) {
  seed ^= seed << 13;
  seed ^= seed >> 17;
  seed ^= seed << 5;
  return seed;
}
static char path[] = "/private/tmp/df-map-lab.XXXXXX";
static df_database *db;
static df_buffer error;
static df_edit edit;
static void start(void) {
  db = df_database_open(path, DF_BUFFERED, 512u << 20, &error);
  if (!db)
    fprintf(stderr, "%.*s\n", (int)error.size, error.data);
  assert(db);
}
static void stop(void) {
  df_edit_free(&edit);
  assert(df_database_close(db, &error) == DF_OK);
}
static df_store *space(unsigned i) {
  char name[32];
  snprintf(name, sizeof name, "namespace-%u", i);
  df_store *s = df_namespace_open(db, name, &error);
  assert(s);
  return s;
}
static void apply(df_store *s) {
  if (df_edit_apply(s, &edit) != DF_OK) {
    fprintf(stderr, "%s\n", df_store_error(s));
    abort();
  }
}
static void put(uint32_t id, uint32_t a, uint64_t n, size_t payload) {
  static unsigned char buf[32768];
  df_value v = df_int(n);
  if (payload) {
    assert(payload <= sizeof buf && payload >= 8);
    memcpy(buf, &n, sizeof n);
    buf[payload - 1] = n;
    v = df_bytes_value(buf, payload);
  }
  assert(df_edit_set(&edit, id, a, v));
}
static df_watch *watch(df_store *s) {
  df_watch *w = df_watch_query(s, (df_query_spec){.all = true}, (df_closure){0});
  assert(w);
  return w;
}

/* Oracle uses a fresh reader and ordinary mdb_get. Check address identity
 * independently of byte equality, including overflow pages. */
static uint64_t checked;
static void check(df_store *s, df_view *v) {
  MDB_txn *tx;
  assert(!mdb_txn_begin(s->env, NULL, MDB_RDONLY, &tx));
  size_t seen = 0;
  for (size_t i = 0; i < s->columns.size; ++i) {
    uint32_t a = s->columns.items[i].key;
    df_column *col = (df_column *)s->columns.items[i].value;
    for (size_t j = 0; j < col->entities.size; ++j) {
      ct_pair p = col->entities.items[j];
      uint64_t k = df_pair_key(p.key, a);
      df_box *box = (df_box *)p.value;
      df_value value_ref;
      assert(df_view_get(v, p.key, a, &value_ref) == DF_OK);
      df_slice slice = df_borrow_encoded(value_ref);
      assert(slice.size == box->size && !memcmp(slice.data, box->data, box->size));
      ++seen;
      if ((a & DF_SCOPE_MASK) == DF_TRANSIENT)
        continue;
      uint8_t bytes[12];
      MDB_val key = df_disk_key(s->namespace_id, k, bytes), value;
      assert(!mdb_get(tx, a & DF_LOCAL ? s->local : s->db, &key, &value));
      df_bytes data;
      assert(df_fact_decode(s, k, df_span(value.mv_data, value.mv_size), &data));
      assert(df_equal(data, df_box_bytes(box)));
#ifdef MAPPED
      if (data.size && data.data[0] == 2)
        assert(!box->mapped && !box->data[box->size]);
      else
        assert(box->mapped && box->data == data.data && slice.data == data.data);
#endif
      ++checked;
    }
  }
  assert(df_view_size(v) == seen);
  for (int local = 0; local < 2; ++local) {
    MDB_cursor *cur;
    assert(!mdb_cursor_open(tx, local ? s->local : s->db, &cur));
    MDB_val key, val;
    int rc;
    for (rc = mdb_cursor_get(cur, &key, &val, MDB_FIRST); !rc;
         rc = mdb_cursor_get(cur, &key, &val, MDB_NEXT)) {
      uint64_t id;
      if (!df_disk_read(s->namespace_id, key, &id))
        assert(df_current(s, id));
    }
    assert(rc == MDB_NOTFOUND);
    mdb_cursor_close(cur);
  }
  mdb_txn_abort(tx);
}
static uint64_t digest(df_view *v) {
  uint64_t h = 0;
  for (size_t i = 0; i < v->facts.size; ++i) {
    ct_pair p = v->facts.items[i];
    h ^= ct_mix(p.key ^ df_hash(df_box_bytes((df_box *)p.value)));
  }
  return h;
}
static void stress(void) {
  enum { N = 4 };
  df_store *s[N];
  df_watch *w[N];
  df_view *snap[N];
  uint64_t initial[N];
  start();
  for (int i = 0; i < N; ++i) {
    s[i] = space(i);
    put(1, 1, i, 0);
    apply(s[i]);
    w[i] = watch(s[i]);
    for (int j = 0; j <= i; ++j)
      check(s[j], w[j]->result);
  }
  for (int i = 0; i < N; ++i) {
    for (unsigned j = 1; j <= 192; ++j) {
      put(j, 1, j % 5, 0);
      put(j, DF_LOCAL | 1, j, 64);
    }
    put(5, 2, i, 32768);
    assert(df_edit_set(&edit, 5, 3, df_string_z("hello")));
    apply(s[i]);
    snap[i] = df_query_once(s[i], (df_query_spec){.all = true});
    assert(snap[i]);
    initial[i] = digest(snap[i]);
    for (int j = 0; j < N; ++j)
      check(s[j], w[j]->result);
  }
  /* Defer publication of mapped addresses until a real storage commit.
   * A second namespace can force that commit during a local batch. */
  assert(df_local_batch_begin(s[0]) == DF_OK);
  put(5, DF_LOCAL | 1, 12345, 64);
  apply(s[0]);
  put(5, 1, 54321, 0);
  apply(s[1]);
  for (int i = 0; i < N; ++i)
    check(s[i], w[i]->result);
  uint64_t saved = digest(w[0]->result);
  put(5, DF_LOCAL | 1, 9999, 64);
  apply(s[0]);
#ifdef DATAFRIEND_TESTING
  df_test_commit_failure(s[0]);
  assert(df_local_batch_end(s[0]) == DF_ERROR && digest(w[0]->result) == saved);
#else
  (void)saved;
  assert(df_local_batch_end(s[0]) == DF_OK);
#endif
  for (int i = 0; i < N; ++i)
    check(s[i], w[i]->result);
  MDB_stat st;
  MDB_txn *tx;
  assert(!mdb_txn_begin(s[0]->env, NULL, MDB_RDONLY, &tx));
  assert(!mdb_stat(tx, s[0]->db, &st) && st.ms_leaf_pages > 1);
  size_t before = st.ms_leaf_pages;
  mdb_txn_abort(tx);
  for (int t = 0; t < 800; ++t) {
    unsigned i = rnd() % N;
    uint64_t prev = digest(w[i]->result);
    for (int j = 0; j < 8; ++j) {
      unsigned id = 1 + rnd() % 192;
      switch (rnd() % 8) {
      case 0:
        assert(df_edit_delete(&edit, id));
        break;
      case 1:
        put(id, DF_LOCAL | 1, rnd(), 64);
        break;
      case 2:
        put(id, DF_TRANSIENT | 1, rnd(), 0);
        break;
      case 3:
        put(id, 1, rnd(), 128);
        break;
      case 4:
        put(id, 2, rnd(), (rnd() % 8) ? 64 : 32768);
        break;
      case 5:
        assert(df_edit_set(&edit, id, 3, df_string_z("text")));
        break;
      default:
        put(id, 1, rnd() % 7, 0);
        break;
      }
    }
#ifdef DATAFRIEND_TESTING
    if (t % 23 == 0) {
      put(1, 1, 10000 + t, 0);
      df_test_commit_failure(s[i]);
      assert(df_edit_apply(s[i], &edit) == DF_ERROR && prev == digest(w[i]->result));
    } else
#endif
      apply(s[i]);
    (void)prev;
    for (int j = 0; j < N; ++j) {
      check(s[j], w[j]->result);
      assert(digest(snap[j]) == initial[j]);
    }
  }
  for (int i = 0; i < N; ++i) {
    for (int id = 1; id < 192; ++id)
      assert(df_edit_delete(&edit, id));
    put(192, 1, i, 0);
    apply(s[i]);
    for (int j = 0; j < N; ++j)
      check(s[j], w[j]->result);
  }
  assert(!mdb_txn_begin(s[0]->env, NULL, MDB_RDONLY, &tx));
  assert(!mdb_stat(tx, s[0]->db, &st) && st.ms_leaf_pages < before);
  mdb_txn_abort(tx);
  df_view *last = df_query_once(s[0], (df_query_spec){.all = true});
  uint64_t hash = digest(last);
  stop();
  assert(digest(last) == hash);
  df_view_release(last);
  start();
  for (int i = N - 1; i >= 0; --i) {
    assert(digest(snap[i]) == initial[i]);
    df_view_release(snap[i]);
    df_store *fresh = space(i);
    check(fresh, watch(fresh)->result);
  }
  stop();
#ifdef MAPPED
  assert(lab_neighbors > 0);
#endif
  printf("%s checks=%" PRIu64 " leaves=%zu->%zu rows=%zu moved=%zu neighbors=%zu\n", LABEL, checked,
         before, (size_t)st.ms_leaf_pages, lab_rows, lab_moved, lab_neighbors);
}
static void bench(size_t);
int main(int argc, char **argv) {
  assert(argc == 2 && mkdtemp(path));
  if (!strcmp(argv[1], "stress"))
    stress();
  else
    bench(strtoul(argv[1], NULL, 10));
  const char *names[] = {"data.mdb", "datafriend.owner", "lock.mdb"};
  for (unsigned i = 0; i < 3; ++i) {
    char file[256];
    snprintf(file, sizeof file, "%s/%s", path, names[i]);
    assert(!unlink(file));
  }
  assert(!rmdir(path));
  return 0;
}
static double us(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000.0; }
static int cmp(const void *a, const void *b) {
  double x = *(double *)a, y = *(double *)b;
  return (x > y) - (x < y);
}
static size_t box_heap(df_view *v) {
  size_t total = 0;
  for (size_t i = 0; i < v->facts.size; ++i) {
    df_box *b = (df_box *)v->facts.items[i].value;
    total += malloc_size(b);
#ifdef MAPPED
    if (!b->mapped)
      total += malloc_size(b->data);
#endif
  }
  return total;
}
static size_t heap(void) {
  malloc_statistics_t stats;
  malloc_zone_statistics(malloc_default_zone(), &stats);
  return stats.size_in_use;
}
static size_t length(df_store *s) {
  int fd;
  struct stat st;
  assert(!mdb_env_get_fd(s->env, &fd) && !fstat(fd, &st));
  return st.st_size;
}
static size_t cold(void *addr, size_t size) {
  size_t pages = (size + getpagesize() - 1) / getpagesize(), n = 0;
  char *vec = malloc(pages);
  assert(vec && !mincore(addr, size, vec));
  for (size_t i = 0; i < pages; ++i)
    if (!(vec[i] & 1))
      ++n;
  free(vec);
  return n;
}
enum { COUNT = 32768, READS = 8192, FRAMES = 400, WARM = 80 };
static void bench(size_t payload) {
  start();
  df_store *s = space(0);
  for (unsigned i = 1; i <= COUNT; ++i) {
    put(i, 1, i, payload);
    if (!(i % 1024))
      apply(s);
  }
  stop();
  size_t h0 = heap();
  double t = us();
  start();
  s = space(0);
  double open_time = us() - t;
  df_match match = {df_var(0), 1, df_var(1), true};
  df_watch *w = getenv("WILDCARD") ? watch(s) :
      df_watch_query(s, (df_query_spec){&match, 1, false}, (df_closure){0});
  assert(w);
  df_view *v = w->result;
  assert(df_view_size(v) == COUNT);
  size_t h = heap() - h0;
  size_t boxes = box_heap(v);
  check(s, v);
  uint64_t sum = 0;
  uint32_t ids[READS];
  double reads[FRAMES], single[FRAMES], batch[FRAMES], frame[FRAMES];
  size_t locked = 0, before = 0, missed = 0, zeros = 0;
  int err = 0;
  void *base = lab_base(s->env);
  double fanout = 0, fanout32 = 0;
  uint64_t serial = COUNT;
  /* Leave room for reuse before locking the current file extent. */
  for (int pass = 0; pass < 3; ++pass) {
    for (unsigned j = 0; j < 512; ++j)
      put(1 + rnd() % COUNT, 1, ++serial, payload);
    apply(s);
  }
  for (int f = -WARM; f < FRAMES; ++f) {
    if (!f) {
      before = length(s);
      if (!getenv("NO_LOCK")) {
        if (mlock(base, before))
          err = errno;
        else
          locked = before;
      }
      zeros = cold(base, before);
    }
    for (unsigned i = 0; i < READS; ++i)
      ids[i] = 1 + (rnd() % COUNT);
    size_t moves = lab_moved;
    double a = us();
    for (unsigned i = 0; i < READS; ++i) {
      df_value value_ref;
      assert(df_view_get(v, ids[i], 1, &value_ref) == DF_OK);
      df_slice slice = df_borrow_encoded(value_ref);
      sum += slice.data[slice.size - 1];
    }
    double b = us();
    put(1 + rnd() % COUNT, 1, ++serial, payload);
    apply(s);
    double c = us();
    size_t change = lab_moved - moves;
    for (int j = 0; j < 32; ++j)
      put(1 + rnd() % COUNT, 1, ++serial, payload);
    apply(s);
    double d = us();
    if (f >= 0) {
      reads[f] = b - a;
      single[f] = c - b;
      batch[f] = d - c;
      frame[f] = d - a;
      missed += frame[f] > 1000000.0 / 120;
      fanout += change;
      fanout32 += lab_moved - moves - change;
    }
  }
  size_t after = length(s), endcold = cold(base, after);
  if (locked)
    assert(!munlock(base, locked));
  check(s, v);
  qsort(reads, FRAMES, sizeof(double), cmp);
  qsort(single, FRAMES, sizeof(double), cmp);
  qsort(batch, FRAMES, sizeof(double), cmp);
  qsort(frame, FRAMES, sizeof(double), cmp);
  const double mb = 1024.0 * 1024;
  printf("%s %zu boxes=%.2f heap=%.2f open_ms=%.2f file=%.2f growth=%lld locked=%.2f err=%d "
         "cold=%zu/%zu "
         "read=%.1f one=%.1f batch=%.1f frame=%.1f p99=%.1f max=%.1f over=%zu moved=%.1f/%.1f "
         "sum=%" PRIu64 "\n",
         LABEL, payload, boxes / mb, h / mb, open_time / 1000, before / mb,
         (long long)after - (long long)before, locked / mb, err, zeros, endcold, reads[FRAMES / 2],
         single[FRAMES / 2], batch[FRAMES / 2], frame[FRAMES / 2], frame[FRAMES * 99 / 100 - 1],
         frame[FRAMES - 1], missed, fanout / FRAMES, fanout32 / FRAMES, sum);
  stop();
}
