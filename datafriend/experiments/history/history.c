#define _DARWIN_C_SOURCE
#undef NDEBUG
#include "store.h"
#include "history.h"
#include <assert.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <zlib.h>

bool hist_on;
uint64_t hist_parent, hist_seq;
uint32_t hist_actor;

typedef struct {
  uint64_t key;
  df_box *old, *next;
} change;
typedef struct {
  df_store *store;
  uint64_t timestamp, cause, counter;
  uint32_t actor, off, count, phase;
} entry;
enum { PHASES = 7 };
static const char *names[] = {"open", "drag", "prompt", "inspect", "turn", "source", "switch"};
static uint64_t times[PHASES + 1], cost;
static unsigned phase;
static entry *events;
static change *facts;
static size_t used, ecap, fcap;
static bool pending;
static df_database *host;
enum { MAX_NS = 32 };
typedef struct {
  ct_map values;
  uint64_t next;
} snapshot;
static snapshot opening[MAX_NS], middle[MAX_NS], final[MAX_NS];
static size_t first;
static size_t split;
static void snapshot_db(df_database *db, snapshot *dest) {
  for (size_t n = 0; n < db->stores.size; n++) {
    df_store *s = (df_store *)db->stores.items[n].value;
    assert(s->namespace_id < MAX_NS);
    snapshot *set = &dest[s->namespace_id];
    set->next = s->next_entity;
    for (size_t a = 0; a < s->columns.size; a++) {
      ct_pair p = s->columns.items[a];
      ct_map *m = &((df_column *)p.value)->entities;
      for (size_t j = 0; j < m->size; j++) {
        ct_pair item = m->items[j];
        assert(ct_map_put(&set->values, df_pair_key(item.key, p.key),
                          (uintptr_t)df_retain((df_box *)item.value)));
      }
    }
  }
}
static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
void hist_start(void) {
  hist_on = !getenv("DF_HISTORY_OFF");
  times[0] = now();
}
void hist_phase(unsigned p) {
  assert(p == phase + 1 && p <= PHASES);
  times[phase = p] = now();
  if (p == 1 && hist_on) {
    first = hist_seq;
    snapshot_db(host, opening);
  }
  if (p == 2 && hist_on) {
    split = hist_seq;
    snapshot_db(host, middle);
  }
}
void hist_begin(df_store *s, ct_map *changes, uint64_t counter) {
  uint64_t before = now();
  host = s->database;
  assert(!pending && s->namespace_id && !s->batching_local);
  if (hist_seq == ecap) {
    ecap = ecap ? ecap * 2 : 256;
    events = realloc(events, sizeof(*events) * ecap);
    assert(events);
  }
  if (used + changes->size > fcap) {
    fcap = 2 * (used + changes->size) + 1024;
    facts = realloc(facts, sizeof(*facts) * fcap);
    assert(facts);
  }
  events[hist_seq] = (entry){
      s, before, hist_parent, counter, hist_actor, (uint32_t)used, (uint32_t)changes->size, phase};
  for (size_t j = 0; j < changes->size; j++) {
    ct_pair p = changes->items[j];
    facts[used++] = (change){p.key, df_retain(df_current(s, p.key)), df_retain((df_box *)p.value)};
  }
  pending = true;
  cost += now() - before;
}
void hist_finish(bool ok) {
  if (!pending)
    return;
  uint64_t before = now();
  if (ok)
    hist_seq++;
  else
    while (used > events[hist_seq].off) {
      change c = facts[--used];
      df_release(c.old);
      df_release(c.next);
    }
  pending = false;
  cost += now() - before;
}

static void report(void);
void hist_stop(df_database *db) {

  hist_phase(PHASES);
  for (int i = 0; i < PHASES; i++)
    fprintf(stderr, "HIST %s %.3f s\n", names[i], (times[i + 1] - times[i]) / 1e9);
  if (!hist_on)
    return;
  hist_on = false;
  fprintf(stderr, "HIST edits=%llu changes=%zu record_us=%.2f\n", (unsigned long long)hist_seq,
          used, cost / 1e3);
  assert(db == host && !pending && split && split < hist_seq);
  snapshot_db(host, final);
  report();
  for (unsigned i = 0; i < MAX_NS; i++) {
    df_boxes_free(&opening[i].values);
    df_boxes_free(&middle[i].values);
    df_boxes_free(&final[i].values);
  }
  for (size_t i = 0; i < used; i++) {
    df_release(facts[i].old);
    df_release(facts[i].next);
  }
  free(events);
  free(facts);
}

// One stream per recording. Namespace numbers come from the host catalog.
// A null box encodes a deletion. The explicit counter also covers reservations.
static void value(df_writer *w, df_box *box) {
  if (box)
    df_blob(w, df_box_bytes(box));
  else
    df_u32(w, UINT32_MAX);
}
static void encode(df_writer *w, size_t i, unsigned mask, bool before) {
  entry e = events[i];
  unsigned count = 0;
  for (unsigned j = 0; j < e.count; j++) {
    uint32_t a = facts[e.off + j].key;
    if (mask & (1u << (a >> 30)))
      count++;
  }
  if (!count && mask != 7)
    return;
  df_u64(w, i + 1);
  df_u64(w, e.timestamp);
  df_u32(w, e.store->namespace_id);
  df_u32(w, e.actor);
  df_u64(w, e.cause);
  df_u64(w, e.counter);
  df_u32(w, count);
  for (unsigned j = 0; j < e.count; j++) {
    change c = facts[e.off + j];
    if (mask & (1u << ((uint32_t)c.key >> 30))) {
      df_u64(w, c.key);
      if (before)
        value(w, c.old);
      value(w, c.next);
    }
  }
  assert(!w->failed);
}
static size_t compressed(df_writer *w) {
  size_t sum = 0;
  unsigned char buf[70000];
  for (size_t i = 0; i < w->size; i += 65536) {
    uLongf capacity = sizeof buf;
    size_t n = w->size - i;
    assert(compress2(buf, &capacity, w->data + i, n > 65536 ? 65536 : n, 1) == Z_OK);
    sum += capacity;
  }
  return sum;
}
static void sizes(const char *label, int group, unsigned mask) {
  df_writer stream = {0}, inverse = {0};
  unsigned count = 0, edits = 0, links = 0, multi = 0, actors[3] = {0}, sets = 0, repeat = 0;
  size_t payload = 0, same = 0;
  ct_map seen = {0};
  for (size_t i = 0; i < hist_seq; i++) {
    entry e = events[i];
    if (group != -1 && e.phase != (unsigned)group)
      continue;
    size_t start = stream.size;
    encode(&stream, i, mask, false);
    if (start == stream.size)
      continue;
    encode(&inverse, i, mask, true);
    ++edits;
    ++actors[e.actor == 0 ? 0 : e.actor >> 31 ? 2 : 1];
    if (e.cause == UINT64_MAX)
      multi++;
    else if (e.cause) {
      assert(e.cause <= i);
      links++;
    }
    for (unsigned j = 0; j < e.count; j++) {
      change c = facts[e.off + j];
      if (!(mask & (1u << ((uint32_t)c.key >> 30))))
        continue;
      count++;
      df_box *b = c.next;
      if (!b)
        continue;
      sets++;
      payload += b->size;
      ct_pair *p = ct_map_get(&seen, b->hash);
      if (p) {
        assert(df_box_equal(b, (df_box *)p->value));
        repeat++;
        same += b->size;
      } else
        assert(ct_map_put(&seen, b->hash, (uintptr_t)b));
    }
  }
  fprintf(stderr,
          "HIST %s edits=%u facts=%u sets=%u repeat=%u bytes=%zu duplicate=%zu forward=%zu "
          "zlib=%zu both=%zu actor=%u/%u/%u cause=%u multi=%u\n",
          label, edits, count, sets, repeat, payload, same, stream.size, compressed(&stream),
          inverse.size, actors[0], actors[1], actors[2], links, multi);
  ct_map_free(&seen);
  df_writer_free(&stream);
  df_writer_free(&inverse);
}

// Reconstruct in an empty database with no callbacks. Compare every key,
// encoded value, namespace size and next entity number at both checkpoints.
static void compare(df_store **dest, snapshot *expected) {
  for (unsigned n = 0; n < MAX_NS; n++) {
    df_store *s = dest[n];
    if (!s) {
      assert(!expected[n].values.size);
      continue;
    }
    assert(s->next_entity == expected[n].next);
    size_t total = 0;
    for (size_t a = 0; a < s->columns.size; a++)
      total += ((df_column *)s->columns.items[a].value)->entities.size;
    ct_map *m = &expected[n].values;
    assert(total == m->size);
    for (size_t j = 0; j < m->size; j++)
      assert(df_box_equal(df_current(s, m->items[j].key), (df_box *)m->items[j].value));
  }
}
static void replace(df_edit *e, uint64_t key, df_box *v) {
  if (v)
    assert(df_edit_set(e, key >> 32, (uint32_t)key, df_encoded(v->data, v->size)));
  else
    assert(df_edit_unset(e, key >> 32, (uint32_t)key));
}

// Reject the whole group if a later writer touched any of its targets.
// The test uses the change offset as a version. A live recorder would update
// a per-key version at publication, including on deletion.
static bool invert(df_store *s, ct_map *initial, ct_map *last, ct_map *versions) {
  for (size_t j = 0; j < last->size; j++) {
    ct_pair p = last->items[j];
    if (ct_map_get(versions, p.key)->value != p.value)
      return false;
  }
  df_edit e = {0};
  for (size_t j = 0; j < initial->size; j++) {
    ct_pair p = initial->items[j];
    replace(&e, p.key, facts[p.value].old);
  }
  assert(df_edit_apply(s, &e) == DF_OK);
  df_edit_free(&e);
  return true;
}
static void gesture(df_store **dest) {
  ct_map initial = {0}, last = {0}, versions = {0};
  uint32_t ns = events[first].store->namespace_id;
  df_store *s = dest[ns];
  size_t rooted = 0;
  for (size_t i = first; i < split; i++) {
    entry e = events[i];
    assert(e.store->namespace_id == ns);
    size_t k = i;
    while (events[k].cause && events[k].cause != UINT64_MAX) {
      assert(events[k].cause <= k);
      k = events[k].cause - 1;
    }
    if (k >= first && !events[k].actor && e.actor)
      rooted++;
    for (size_t j = e.off; j < e.off + e.count; j++) {
      uint64_t key = facts[j].key;
      if (!ct_map_get(&initial, key))
        assert(ct_map_put(&initial, key, j));
      assert(ct_map_put(&last, key, j) && ct_map_put(&versions, key, j));
    }
  }
  uint64_t start = now();
  assert(invert(s, &initial, &last, &versions));
  double elapsed = (now() - start) / 1e3;
  compare(dest, opening);
  df_edit e = {0};
  size_t net = 0, bytes = 44;
  for (size_t j = 0; j < last.size; j++) {
    ct_pair p = last.items[j];
    df_box *v = facts[p.value].next, *old = df_current(s, p.key);
    if (df_box_equal(v, old))
      continue;
    net++;
    bytes += 16 + (old ? old->size : 0) + (v ? v->size : 0);
    replace(&e, p.key, v);
  }
  assert(df_edit_apply(s, &e) == DF_OK);
  compare(dest, middle);

  // Simulate later versions on a replayed key, even when the bytes return
  // to their original state. The guard is independent of the value.
  uint64_t width = df_pair_key(1, DF_TRANSIENT | 47u);
  ct_pair *p = ct_map_get(&last, width);
  assert(p);
  df_box *value = facts[p->value].next;
  assert(value && df_box_equal(df_current(s, width), value));
  assert(df_edit_set(&e, 1, DF_TRANSIENT | 47u, df_real(377.5)));
  assert(df_edit_apply(s, &e) == DF_OK && !df_box_equal(value, df_current(s, width)));
  assert(ct_map_put(&versions, width, used + 1));
  assert(!invert(s, &initial, &last, &versions));
  replace(&e, width, value);
  assert(df_edit_apply(s, &e) == DF_OK && df_box_equal(value, df_current(s, width)));
  assert(ct_map_put(&versions, width, used + 2));
  assert(!invert(s, &initial, &last, &versions));
  compare(dest, middle);
  fprintf(stderr, "HIST drag undo_us=%.2f keys=%zu net=%zu bytes=%zu rooted=%zu redo+conflict OK\n",
          elapsed, last.size, net, bytes, rooted);
  df_edit_free(&e);
  ct_map_free(&initial);
  ct_map_free(&last);
  ct_map_free(&versions);
}
static void replay(df_database *db) {
  df_writer stream = {0};
  for (size_t i = 0; i < hist_seq; i++)
    encode(&stream, i, 7, false);
  df_reader r = {df_written(&stream), false};
  df_store *dest[MAX_NS] = {0};
  df_edit edit = {0};
  uint64_t start = now(), elapsed = 0;
  for (size_t i = 1; i <= hist_seq; i++) {
    assert(df_read64(&r) == i);
    df_read64(&r);
    uint32_t ns = df_read32(&r);
    df_read32(&r);
    df_read64(&r);
    uint64_t counter = df_read64(&r);
    unsigned count = df_read32(&r);
    assert(ns < MAX_NS);
    if (!dest[ns]) {
      df_buffer err = {0};
      df_store *original = (df_store *)ct_map_get(&host->stores, ns)->value;
      dest[ns] = df_namespace_open(db, original->scope->name, &err);
      assert(dest[ns]);
    }
    df_store *s = dest[ns];
    for (unsigned j = 0; j < count; j++) {
      uint64_t k = df_read64(&r);
      uint32_t len = df_read32(&r);
      if (len == UINT32_MAX)
        assert(df_edit_unset(&edit, k >> 32, (uint32_t)k));
      else {
        df_bytes b = df_take(&r, len);
        assert(!r.failed && df_edit_set(&edit, k >> 32, (uint32_t)k, df_encoded(b.data, b.size)));
      }
    }
    if (s->next_entity != counter) {
      assert(s->next_entity < counter);
      edit.store = s;
      edit.first_entity = s->next_entity;
      edit.next_entity = counter;
    }
    assert(df_edit_apply(s, &edit) == DF_OK);
    if (i == split || i == hist_seq) {
      elapsed += now() - start;
      compare(dest, i == split ? middle : final);
      fprintf(stderr, "HIST verified %zu edits replay_ms=%.3f\n", i, elapsed / 1e6);
      if (i == split)
        gesture(dest);
      start = now();
    }
  }
  assert(df_end(&r));
  df_edit_free(&edit);
  df_writer_free(&stream);
}

// Price two queryable encodings on separate fresh AELMDB files. One event
// per edit. Changes either have their own entities or live in one byte string.
static void materialize(df_store *history, bool packed, unsigned mask) {
  df_edit e = {0};
  df_writer stream = {0};
  unsigned row = 1;
  for (size_t i = 0; i < hist_seq; i++) {
    entry event = events[i];
    stream.size = 0;
    encode(&stream, i, mask, true);
    if (!stream.size)
      continue;
    unsigned id = row++;
    if (packed) {
      for (size_t off = 0; off < stream.size; off += 60000) {
        size_t len = stream.size - off;
        assert(df_edit_set(&e, id, DF_LOCAL | (1u + off / 60000),
                           df_bytes_value(stream.data + off, len > 60000 ? 60000 : len)));
      }
    } else {
      uint64_t fields[] = {i + 1,       event.timestamp, event.store->namespace_id,
                           event.actor, event.cause,     event.counter};
      for (unsigned j = 0; j < 6; j++)
        assert(df_edit_set(&e, id, DF_LOCAL | (j + 1), df_int((int64_t)fields[j])));
      for (unsigned j = 0; j < event.count; j++) {
        change c = facts[event.off + j];
        if (!(mask & (1u << ((uint32_t)c.key >> 30))))
          continue;
        unsigned key = row++;
        assert(df_edit_set(&e, key, DF_LOCAL | 7, df_entity(id)));
        assert(df_edit_set(&e, key, DF_LOCAL | 8, df_int(c.key >> 32)));
        assert(df_edit_set(&e, key, DF_LOCAL | 9, df_int((uint32_t)c.key)));
        if (c.old)
          assert(df_edit_set(&e, key, DF_LOCAL | 10, df_encoded(c.old->data, c.old->size)));
        if (c.next)
          assert(df_edit_set(&e, key, DF_LOCAL | 11, df_encoded(c.next->data, c.next->size)));
      }
    }
    assert(df_edit_apply(history, &e) == DF_OK);
  }
  df_edit_free(&e);
  df_writer_free(&stream);
}

static void scratch(int mode, unsigned mask) {
  char dir[] = "/private/tmp/df-hist.XXXXXX";
  assert(mkdtemp(dir));
  df_buffer err = {0};
  df_database *db = df_database_open(dir, DF_BUFFERED, 256u << 20, &err);
  assert(db);
  char file[256];
  snprintf(file, sizeof file, "%s/data.mdb", dir);
  if (!mode)
    replay(db);
  else {
    df_store *s = df_namespace_open(db, "history", &err);
    struct stat a, b;
    assert(s && !stat(file, &a));
    uint64_t start = now();
    materialize(s, mode == 1, mask);
    double ms = (now() - start) / 1e6;
    assert(!stat(file, &b));
    fprintf(stderr, "HIST %s %s growth=%lld ms=%.2f\n", mode == 1 ? "blob" : "normalized",
            mask == 7 ? "all" : "durable", (long long)(b.st_size - a.st_size), ms);
  }
  assert(df_database_close(db, &err) == DF_OK);
  const char *files[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (unsigned i = 0; i < 3; i++) {
    snprintf(file, sizeof file, "%s/%s", dir, files[i]);
    assert(!unlink(file));
  }
  assert(!rmdir(dir));
}

static void report(void) {
  sizes("all", -1, 7);
  sizes("shared", -1, 1);
  sizes("local", -1, 2);
  sizes("transient", -1, 4);
  sizes("durable", -1, 3);
  for (int i = 0; i < PHASES; i++)
    sizes(names[i], i, 7);
  sizes("drag-local", 1, 3);
  size_t bytes = 0, slabs = 0, old = 0, depth = 0, linked = 0;
  for (size_t i = 0; i < hist_seq; i++) {
    entry e = events[i];
    size_t hops = 0;
    for (uint64_t k = e.cause; k && k != UINT64_MAX; k = events[k - 1].cause)
      hops++;
    if (hops > depth)
      depth = hops;
    if (e.actor && !(e.actor >> 31) && e.cause && e.cause != UINT64_MAX)
      linked++;
    for (unsigned j = 0; j < e.count; j++) {
      df_box *box = facts[e.off + j].old;
      if (!box)
        continue;
      bytes += box->size;
      size_t size = 16;
      while (size < box->size + 1u)
        size *= 2;
      slabs += size;
      old++;
    }
  }
  fprintf(stderr,
          "HIST replaced=%zu payload=%zu arena_slots=%zu records_allocated=%zu worker_single=%zu "
          "depth=%zu\n",
          old, bytes, slabs, ecap * sizeof(entry) + fcap * sizeof(change), linked, depth);
  scratch(0, 7);
  for (int i = 1; i <= 2; i++) {
    scratch(i, 7);
    scratch(i, 3);
  }
}

// Separate live test. Only the preference is restored. The workspace must
// derive all rectangle facts again through its ordinary subscriptions.
void hist_width(df_store *s, uint32_t a, bool redo) {
  uint64_t key = df_pair_key(1, a);
  change *choice = NULL;
  for (size_t i = first; i < split; i++) {
    entry e = events[i];
    for (size_t j = e.off; j < e.off + e.count; j++)
      if (e.store == s && facts[j].key == key && (!choice || redo))
        choice = &facts[j];
  }
  assert(choice);
  df_edit e = {0};
  replace(&e, key, redo ? choice->next : choice->old);
  assert(df_edit_apply(s, &e) == DF_OK);
  df_edit_free(&e);
}
void hist_geometry(df_store *s, uint32_t a, uint32_t b, bool redo) {
  ct_map *target = &(redo ? middle : opening)[s->namespace_id].values;
  size_t count = 0, actual = 0;
  for (size_t i = 0; i < target->size; i++) {
    ct_pair p = target->items[i];
    if ((uint32_t)p.key < a || (uint32_t)p.key > b)
      continue;
    assert(df_box_equal(df_current(s, p.key), (df_box *)p.value));
    count++;
  }
  for (size_t j = 0; j < s->columns.size; j++) {
    ct_pair p = s->columns.items[j];
    if (p.key >= a && p.key <= b)
      actual += ((df_column *)p.value)->entities.size;
  }
  assert(count && count == actual);
  fprintf(stderr, "HIST live %s verified %zu geometry facts after restoring width\n",
          redo ? "redo" : "undo", count);
}
