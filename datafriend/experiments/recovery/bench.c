/* Include the privately patched engine so the lab can abort its pending
 * writer, re-run the ordinary index path and invoke the real recovery path. */
#include "datafriend_engine.c"
#include <time.h>
#include <sys/wait.h>

#define X (DF_TRANSIENT | 1u)
#define Y (DF_TRANSIENT | 2u)
#define TITLE (DF_LOCAL | 3u)
#define LINK 4u

static char path[] = "/private/tmp/df-recovery.XXXXXX";
static DatafriendBuffer error;
static DatafriendStorage *db;
static DatafriendDatabase *s;
static DatafriendEdit edit;
static DatafriendWatch *rows, *range;
static DatafriendIndex *order;

static void open_lab(void) {
  db = datafriend_storage_open_wire(path, DF_BUFFERED, 256u << 20, &error);
  assert(db);
  s = datafriend_database_open(db, "workspace", &error);
  assert(s);
}
static void close_lab(void) {
  datafriend_edit_free(&edit);
  assert(datafriend_storage_close(db, &error) == DF_OK);
}
static void apply(void) { assert(datafriend_edit_apply(s, &edit) == DF_OK); }
static void put(uint32_t id, uint32_t a, int64_t n) {
  assert(datafriend_set(&edit, id, a, datafriend_int(n)));
}
static void seed(unsigned n) {
  for (unsigned i = 1; i <= n; i++) {
    put(i, X, i);
    put(i, Y, i);
    put(i, TITLE, i);
    if (!(i % 1024))
      apply();
  }
  put(1, LINK, 12);
  apply();
  DatafriendMatch m[] = {{datafriend_var(0), X, datafriend_var(1), true}, {datafriend_var(0), Y, datafriend_var(2), true}};
  rows = datafriend_watch_query(s, (DatafriendQuerySpec){m, 2, false}, (DatafriendClosure){0});
  assert(rows);
  order = datafriend_order(rows->result, X);
  assert(order);
  range = datafriend_watch_range(order, datafriend_int(1), datafriend_int(10), (DatafriendClosure){0});
  assert(range && datafriend_index_count(order) == n);
}
static void unwatch(void) {
  datafriend_watch_remove(s, &range);
  datafriend_watch_remove(s, &rows);
}
static void prepare(enum mode mode) {
  trial.mode = mode;
  if (mode != RADIX)
    return;
  DF_COLUMNS(s, p) {
    DatafriendTree *facts = &((DatafriendColumn *)p.value)->entities;
    DF_TREE_EACH(facts, entry) {
      update(&trial.root, swap_words(datafriend_pair_key(entry.key, p.key)), (DatafriendBox *)entry.value);
    }
  }
}
static void release_version(void) {
  drop(trial.root, 60);
  trial.root = NULL;
  datafriend_boxes_free(&trial.undo);
  assert(!nodes);
}
static void begin_trial(void) {
  assert(!trial.active && !s->local_tx && !s->notifying && !s->resume.size);
  trial.ns = s;
  trial.counter = s->next_entity;
  trial.revision = s->revision;
  trial.publication = s->publication;
  trial.before = keep(trial.root);
  trial.active = trial.mode != DIRECT;
  copies = 0;
}
static void accept(void) {
  assert(trial.mode != REBUILD && !s->resume.size);
  assert(datafriend_commit_local(s));
  drop(trial.before, 60);
  trial.before = NULL;
  datafriend_boxes_clear(&trial.undo);
  trial.active = false;
}
static void reject(void) {
  assert(trial.active && trial.mode != BATCH && !s->resume.size);
  if (s->local_tx) {
    mdb_txn_abort(s->local_tx);
    s->local_tx = NULL;
  }
  if (trial.mode == REBUILD) {
    datafriend_recover_views(s);
    assert(datafriend_healthy(s));
  } else {
    if (trial.mode == RADIX) {
      difference(trial.before, trial.root, 0, 60);
      drop(trial.root, 60);
      trial.root = trial.before;
      trial.before = NULL;
    }
    /* Re-index changed keys in one operation, without disk writes or callbacks. */
    DatafriendWriter out = {0};
    trial.restoring = true;
    assert(datafriend_commit(s, &trial.undo, NULL, &out, NULL));
    trial.restoring = false;
    datafriend_writer_free(&out);
    datafriend_boxes_clear(&trial.undo);
  }
  s->next_entity = trial.counter;
  s->revision = trial.revision;
  s->publication = trial.publication;
  trial.active = false;
}

static void expect(DatafriendView *view, unsigned id, unsigned attr, int64_t value) {
  DatafriendValue bytes;
  int64_t n;
  assert((view ? datafriend_view_get(view, id, attr, &bytes) : datafriend_get(s, id, attr, &bytes)) == DF_OK);
  assert(datafriend_value_int(bytes, &n) == DF_OK && n == value);
}
static void absent(unsigned id, unsigned attr) {
  DatafriendValue bytes;
  assert(datafriend_get(s, id, attr, &bytes) == DF_ABSENT);
}
static unsigned reactions;
static void derive(void *ctx, DatafriendView *v) {
  (void)ctx;
  (void)v;
  if (!trial.active)
    return;
  ++reactions;
  DatafriendEdit e = {0};
  assert(datafriend_set(&e, 2, Y, datafriend_int(900)) && datafriend_edit_apply(s, &e) == DF_OK);
  datafriend_edit_free(&e);
}
static void check(enum mode mode) {
  open_lab();
  seed(40);
  prepare(mode);
  unsigned a = X;
  DatafriendWatch *reaction = datafriend_watch_entity(s, 1, &a, 1, (DatafriendClosure){derive, NULL});
  assert(reaction);
  uint64_t counter = s->next_entity, rev = s->revision;
  for (unsigned pass = 0; pass < 24; pass++) {
    begin_trial();
    reactions = 0;
    put(1, X, 500);
    put(1, LINK, 99);
    put(1, TITLE, 55);
    assert(datafriend_edit_delete(&edit, 3));
    uint32_t created = datafriend_edit_create_entity(&edit, s);
    assert(created == counter);
    put(created, X, 2);
    put(created, Y, 7);
    put(created, TITLE, 500);
    apply();
    put(1, X, 501);
    put(1, TITLE, 56);
    assert(datafriend_unset(&edit, 1, LINK));
    apply();
    assert(reactions == 2);
    expect(rows->result, 2, Y, 900);
    expect(range->result, created, Y, 7);
    absent(3, TITLE);
    reject();
    assert(reactions == 2 && s->next_entity == counter && s->revision == rev);
    assert(datafriend_index_count(order) == 40);
    const uint32_t *ids;
    size_t n;
    assert(datafriend_range_ids(range->result, &ids, &n) == DF_OK && n == 10);
    for (unsigned i = 0; i < n; i++)
      assert(ids[i] == i + 1);
    expect(NULL, 1, LINK, 12);
    expect(NULL, 1, TITLE, 1);
    expect(rows->result, 2, Y, 2);
    expect(range->result, 3, X, 3);
    absent(created, TITLE);
    absent(created, Y);
  }
  datafriend_watch_remove(s, &reaction);
  if (mode != REBUILD) {
    begin_trial();
    put(1, X, 401);
    put(1, TITLE, 71);
    put(1, LINK, 44);
    apply();
    accept();
    begin_trial();
    put(1, TITLE, 72);
    put(1, LINK, 45);
    put(1, X, 402);
    apply();
    reject();
    expect(rows->result, 1, X, 401);
  }
  unwatch();
  release_version();
  close_lab();
  open_lab();
  expect(NULL, 1, TITLE, mode == REBUILD ? 1 : 71);
  expect(NULL, 1, LINK, mode == REBUILD ? 12 : 44);
  expect(NULL, 3, TITLE, 3);
  absent((unsigned)counter, TITLE);
  absent(1, X);
  assert(s->next_entity == counter);
  close_lab();
}
static double us(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000.; }
static int cmp(const void *x, const void *y) {
  double a = *(const double *)x, b = *(const double *)y;
  return (a > b) - (a < b);
}
static void measure(enum mode mode, unsigned n, unsigned width, bool mixed, bool rollback) {
  const char *names[] = {"direct", "batch", "inverse", "radix", "rebuild"};
  enum { MAX = 301 };
  double total[MAX], undo[MAX];
  int samples = mode == REBUILD ? 15 : (n > 1000 && width > 32 ? 61 : MAX);
  prepare(mode);
  size_t extra = nodes * sizeof(node), peak = 0;
  for (int sample = -8; sample < samples; sample++) {
    int64_t step = 4 * (sample + 9) + (rollback ? 8000 : (mixed ? 4000 : 0));
    double start = us();
    begin_trial();
    for (unsigned pass = 0; pass < 4; pass++) {
      for (unsigned j = 0; j < width; j++) {
        unsigned id = 1 + (((unsigned)(sample + 8) * 31 + j * 97) % n);
        put(id, X, (int64_t)n + step + pass);
      }
      if (mixed)
        put(1, TITLE, 1000000 + step + pass);
      apply();
    }
    double after = us();
    if (rollback)
      reject();
    else
      accept();
    double end = us();
    if (mixed)
      expect(NULL, 1, TITLE, rollback ? 1 : 1000000 + step + 3);
    unsigned first = 1 + ((unsigned)(sample + 8) * 31) % n;
    expect(rows->result, first, X, rollback ? first : (int64_t)n + step + 3);
    assert(datafriend_index_count(order) == (range ? n : 0));
    if (sample >= 0) {
      total[sample] = end - start;
      undo[sample] = end - after;
    }
    size_t mem = copies * sizeof(node) + trial.undo.capacity * sizeof(ContainersPair) +
                 trial.undo.buckets * sizeof(uint32_t);
    if (mem > peak)
      peak = mem;
  }
  qsort(total, samples, sizeof(double), cmp);
  qsort(undo, samples, sizeof(double), cmp);
  printf("%6u %3u %-5s %-7s %-7s %10.2f %10.2f %10.2f %9zu %9zu\n", n, width,
         mixed ? "mixed" : "ram", names[mode], rollback ? "abort" : "accept", total[samples / 2],
         total[samples * 95 / 100], undo[samples / 2], extra, peak);
  release_version();
}
static void cleanup(void) {
  const char *files[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (unsigned i = 0; i < 3; i++) {
    char file[256];
    snprintf(file, sizeof file, "%s/%s", path, files[i]);
    assert(!unlink(file));
  }
  assert(!rmdir(path));
}
static void fresh(void) {
  strcpy(path, "/private/tmp/df-recovery.XXXXXX");
  assert(mkdtemp(path));
}
static void interrupted(void) {
  fresh();
  pid_t child = fork();
  assert(child >= 0);
  if (!child) {
    open_lab();
    seed(40);
    prepare(INVERSE);
    begin_trial();
    put(1, TITLE, 91);
    put(1, LINK, 92);
    apply();
    expect(NULL, 1, TITLE, 91);
    assert(s->local_tx);
    _exit(0); /* No explicit abort, close or cleanup. */
  }
  int status;
  assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  open_lab();
  expect(NULL, 1, TITLE, 1);
  expect(NULL, 1, LINK, 12);
  close_lab();
  cleanup();
}
static void run(enum mode mode, unsigned n, unsigned width, bool mixed, bool aborting,
                bool ordered) {
  fresh();
  open_lab();
  seed(n);
  if (!ordered) {
    datafriend_watch_remove(s, &range);
    assert(!range);
  }
  measure(mode, n, width, mixed, aborting);
  unwatch();
  close_lab();
  cleanup();
}
int main(int argc, char **argv) {
  interrupted();
  bool checks = argc > 1 && !strcmp(argv[1], "check");
  for (enum mode mode = INVERSE; mode <= REBUILD; mode++) {
    fresh();
    check(mode);
    cleanup();
  }
  puts("Passed mixed edits, nested callbacks, repeated writes, deletion, creation, range order, "
       "abort, reopen and interrupted writer.");
  if (checks)
    return 0;
  puts("  rows   k  type method  result   median_us     p95_us   finish_us base_bytes  temp_max");
  for (unsigned n = 1000; n <= 32000; n *= 32) {
    for (unsigned width = 1; width <= 64; width *= 8) {
      for (enum mode mode = DIRECT; mode <= REBUILD; mode++) {
        if (mode != REBUILD) {
          run(mode, n, width, false, false, true);
          run(mode, n, width, true, false, true);
        }
        if (mode >= INVERSE)
          run(mode, n, width, true, true, true);
      }
    }
  }
  puts("Threshold check with ordered range");
  for (unsigned k = 32; k <= 33; k++)
    run(INVERSE, 32000, k, true, true, true);
  puts("Same projection without ordered range");
  unsigned widths[] = {32, 33, 64};
  for (size_t i = 0; i < 3; i++)
    run(INVERSE, 32000, widths[i], true, true, false);
}
