/* Exercise the real network state machine with deterministic clock boundaries
 * and a socket pair. No server timing or sleeps determine the outcome. */
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "attributes.h"
#include <time.h>
static unsigned long long ticks;
static int queue_clock(clockid_t id, struct timespec *t) {
  (void)id;
  ++ticks;
  t->tv_sec = (time_t)(ticks / 1000000);
  t->tv_nsec = (long)(ticks % 1000000) * 1000;
  return 0;
}
#define DATAFRIEND_CLOCK_GETTIME queue_clock
#include "datafriend_network.c"
#undef DATAFRIEND_CLOCK_GETTIME
#define CHECK(x) do { if (!(x)) { \
  fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); \
} } while (0)

typedef struct fixture {
  char root[256], owner_path[300], replica_path[300];
  DatafriendDatabase *owner, *replica;
  DatafriendInternalNetwork *n;
  int peer;
  unsigned publications;
} fixture;
static const char key[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static void published(void *p, const uint64_t *ids, size_t count) {
  (void)ids;
  (void)count;
  ++((fixture *)p)->publications;
}
static void create(fixture *f) {
  memset(f, 0, sizeof(*f));
  strcpy(f->root, "/tmp/datafriend-queue-XXXXXX");
  CHECK(mkdtemp(f->root));
  snprintf(f->owner_path, sizeof(f->owner_path), "%s/owner", f->root);
  snprintf(f->replica_path, sizeof(f->replica_path), "%s/replica", f->root);
  DatafriendBuffer error = {0};
  DatafriendOptions options = {f->owner_path, key, DF_BUFFERED, 1 << 24};
  f->owner = datafriend_database_open_standalone(&options, &error);
  CHECK(f->owner);
  options.directory = f->replica_path;
  f->replica = datafriend_database_open_standalone(&options, &error);
  CHECK(f->replica);
  f->n = datafriend_network_open("127.0.0.1", 7777, &error);
  CHECK(f->n);
  CHECK(datafriend_network_subscribe(f->n, f->replica, key, published, f, &error) == 1);
  datafriend_free(error.data);
  int sockets[2];
  CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));
  CHECK(!fcntl(sockets[0], F_SETFL, O_NONBLOCK));
  f->n->fd = sockets[0];
  f->peer = sockets[1];
  f->n->heartbeat_interval = UINT64_MAX;
  f->n->channels[0].subscribed = true;
  f->n->channels[0].epoch = 1;
  datafriend_track(f->owner);
}
static void clean(const char *path) {
  char file[350];
  const char *names[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (size_t i = 0; i < 3; ++i) {
    snprintf(file, sizeof(file), "%s/%s", path, names[i]);
    unlink(file);
  }
  rmdir(path);
}
static void destroy(fixture *f) {
  datafriend_network_close(f->n);
  close(f->peer);
  DatafriendBuffer error = {0};
  CHECK(datafriend_database_close(f->owner, &error) == DF_OK);
  CHECK(datafriend_database_close(f->replica, &error) == DF_OK);
  datafriend_free(error.data);
  clean(f->owner_path);
  clean(f->replica_path);
  rmdir(f->root);
}
static DatafriendWriter packet(uint32_t request, unsigned status, uint64_t epoch,
                        uint64_t revision, DatafriendBytes payload) {
  DatafriendWriter w = {0};
  datafriend_u32(&w, request);
  datafriend_u32(&w, 1);
  datafriend_u8(&w, (uint8_t)status);
  datafriend_u64(&w, epoch);
  datafriend_u64(&w, revision);
  datafriend_append(&w, payload.data, payload.size);
  CHECK(!w.failed);
  return w;
}
static DatafriendWriter update(fixture *f, uint32_t id, const char *text) {
  uint64_t before = f->owner->revision;
  DatafriendEdit edit = {0};
  CHECK(datafriend_set(&edit, id, DF_ATTR_TITLE, datafriend_string_z(text)));
  CHECK(datafriend_edit_apply(f->owner, &edit) == DF_OK);
  datafriend_edit_free(&edit);
  DatafriendWriter delta = {0};
  bool available = false;
  CHECK(datafriend_sync_delta(f->owner, before, &delta, &available) && available);
  DatafriendWriter w = packet(0, 5, 1, f->owner->revision, datafriend_written(&delta));
  datafriend_writer_free(&delta);
  datafriend_sync_cancel(f->owner);
  return w;
}
static bool has(fixture *f, unsigned id) {
  DatafriendValue value;
  return datafriend_get(f->replica, id, DF_ATTR_TITLE, &value) == DF_OK;
}
static size_t pending(fixture *f) {
  size_t count = 0, bytes = 0;
  for (DatafriendIncoming *b = f->n->channels[0].opening_head; b; b = b->next) {
    ++count;
    bytes += sizeof(*b) + b->size;
  }
  CHECK(bytes == f->n->channels[0].opening_bytes);
  return count;
}
static void ordered_budget(void) {
  fixture f;
  create(&f);
  for (unsigned i = 1; i <= 3; ++i) {
    DatafriendWriter w = update(&f, i, "independent change");
    datafriend_blob(&f.n->input, datafriend_written(&w));
    datafriend_writer_free(&w);
  }
  /* Four microseconds allows parsing all three frames, but expires before
   * channel processing. The fake clock advances one microsecond per check. */
  datafriend_network_pump(f.n, 4);
  CHECK(!f.n->input.size && pending(&f) == 3);
  CHECK(!f.publications && !has(&f, 1));
  CHECK(!datafriend_network_settled(f.n) && datafriend_network_prepare(f.n).timeout_us == 0);
  datafriend_network_pump(f.n, 0);
  CHECK(pending(&f) == 3 && !f.publications);
  for (unsigned i = 1; i <= 3; ++i) {
    datafriend_network_pump(f.n, 4);
    CHECK(pending(&f) == 3 - i && f.publications == i);
    CHECK(has(&f, i) && (i == 3 || !has(&f, i + 1)));
    CHECK(f.n->stats.optimistic_publications == i);
    CHECK(!f.n->stats.optimistic_fallbacks && !f.n->stats.restarts && !f.n->stats.requests);
    if (i < 3)
      CHECK(!datafriend_network_settled(f.n) && datafriend_network_prepare(f.n).timeout_us == 0);
  }
  CHECK(datafriend_network_settled(f.n) && datafriend_network_prepare(f.n).timeout_us > 0);
  destroy(&f);
}
static void idle_channels_skip_clock(void) {
  fixture f;
  create(&f);
  DatafriendInternalNetwork *n = f.n;
  unsigned long long start = ticks;
  datafriend_network_pump(n, 1500);
  unsigned long long idle_ticks = ticks - start;

  /* Simulate 500 more subscribed replicas without opening 500 databases.
   * Only the original channel receives updates. */
  CHECK(containers_array_reserve_limit(&n->channels, &n->capacity, 501, sizeof(DatafriendChannel), UINT32_MAX));
  for (size_t i = 1; i <= 500; ++i)
    n->channels[i] = (DatafriendChannel){.id = (uint32_t)i + 1, .subscribed = true};
  n->count = 501;
  start = ticks;
  datafriend_network_pump(n, 1500);
  CHECK(ticks - start == idle_ticks);

  DatafriendWriter w = update(&f, 1, "after idle channels");
  CHECK(datafriend_receive(n, datafriend_written(&w)));
  datafriend_writer_free(&w);
  n->next_channel = 1;
  datafriend_network_pump(n, 0);
  CHECK(pending(&f) == 1 && !f.publications && n->next_channel == 0);
  n->next_channel = 1;
  datafriend_network_pump(n, 4);
  CHECK(has(&f, 1) && f.publications == 1);
  n->next_channel = 0;
  n->count = 1;
  destroy(&f);
}

static void catch_up_in_one_frame(void) {
  fixture f;
  create(&f);
  for (unsigned i = 1; i <= 20; ++i) {
    DatafriendWriter w = update(&f, i, "burst");
    CHECK(datafriend_receive(f.n, datafriend_written(&w)));
    datafriend_writer_free(&w);
  }
  const DatafriendNetworkStats *stats = datafriend_network_statistics(f.n);
  CHECK(stats->queued_updates == 20 && stats->queued_bytes > 0);
  CHECK(stats->oldest_update_us > 0);
  datafriend_network_pump(f.n, 1500);
  CHECK(!pending(&f) && f.publications == 20);
  for (unsigned i = 1; i <= 20; ++i)
    CHECK(has(&f, i));
  stats = datafriend_network_statistics(f.n);
  CHECK(stats->pump_calls == 1 && stats->pump_last_us < 1500);
  CHECK(stats->pump_us == stats->pump_last_us && stats->pump_max_us == stats->pump_last_us);
  CHECK(!stats->queued_updates && !stats->queued_bytes && !stats->oldest_update_us);
  CHECK(!stats->optimistic_fallbacks && !stats->restarts);
  destroy(&f);
}

static void busy_channel_is_fair(void) {
  fixture f;
  create(&f);
  char second_path[300];
  snprintf(second_path, sizeof(second_path), "%s/second", f.root);
  DatafriendBuffer error = {0};
  DatafriendOptions options = {second_path, key, DF_BUFFERED, 1 << 24};
  DatafriendDatabase *second = datafriend_database_open_standalone(&options, &error);
  CHECK(second);
  CHECK(datafriend_network_subscribe(f.n, second, key, NULL, NULL, &error) == 2);
  f.n->channels[1].subscribed = true;
  f.n->channels[1].epoch = 1;
  for (unsigned i = 1; i <= 20; ++i) {
    DatafriendWriter w = update(&f, i, "busy channel");
    CHECK(datafriend_receive(f.n, datafriend_written(&w)));
    if (i == 1) {
      w.data[7] = 2; /* Same first delta, addressed to the second channel. */
      CHECK(datafriend_receive(f.n, datafriend_written(&w)));
    }
    datafriend_writer_free(&w);
  }
  datafriend_network_pump(f.n, 12);
  DatafriendValue value;
  CHECK(datafriend_get(second, 1, DF_ATTR_TITLE, &value) == DF_OK);
  CHECK(pending(&f) > 0 && pending(&f) < 20);
  datafriend_network_pump(f.n, 1500);
  CHECK(!pending(&f) && has(&f, 20));
  CHECK(datafriend_network_detach(f.n, 2, &error) == DF_OK);
  CHECK(datafriend_database_close(second, &error) == DF_OK);
  datafriend_free(error.data);
  clean(second_path);
  destroy(&f);
}

static void missing_predecessor(void) {
  fixture f;
  create(&f);
  DatafriendWriter a = update(&f, 1, "missing"), b = update(&f, 2, "later");
  CHECK(datafriend_receive(f.n, datafriend_written(&b)));
  uint64_t before = f.replica->revision;
  datafriend_network_pump(f.n, 4);
  CHECK(f.n->stats.optimistic_fallbacks == 1 && f.n->stats.requests == 1);
  CHECK(f.n->channels[0].state == RECONCILE && f.n->channels[0].request);
  CHECK(f.replica->revision == before && !has(&f, 1) && !has(&f, 2) && !f.publications);
  datafriend_writer_free(&a);
  datafriend_writer_free(&b);
  destroy(&f);
}
static void overflow(void) {
  fixture f;
  create(&f);
  char value[60001];
  memset(value, 'x', sizeof(value) - 1);
  value[sizeof(value) - 1] = 0;
  DatafriendWriter a = update(&f, 1, value), b = update(&f, 2, value);
  CHECK(a.size == b.size);
  size_t bytes = sizeof(DatafriendIncoming) + a.size;
  while (f.n->channels[0].opening_bytes <= QUEUE_LIMIT - bytes)
    CHECK(datafriend_receive(f.n, datafriend_written(&a)));
  CHECK(pending(&f) > 1 && f.n->channels[0].opening_bytes <= QUEUE_LIMIT);
  CHECK(datafriend_receive(f.n, datafriend_written(&b)));
  CHECK(pending(&f) == 1 && f.n->channels[0].opening_bytes == bytes);
  datafriend_network_pump(f.n, 4);
  CHECK(f.n->stats.optimistic_fallbacks == 1 && !f.publications);
  CHECK(!has(&f, 1) && !has(&f, 2));
  datafriend_writer_free(&a);
  datafriend_writer_free(&b);
  destroy(&f);
}
static void lifecycle(void) {
  fixture f;
  create(&f);
  DatafriendWriter a = update(&f, 1, "one"), b = update(&f, 2, "two");
  CHECK(datafriend_receive(f.n, datafriend_written(&a)) && datafriend_receive(f.n, datafriend_written(&b)));
  CHECK(pending(&f) == 2);
  /* An older opening cannot replace the newer queued state. */
  DatafriendWriter older = packet(0, 3, 1, 0, datafriend_span(NULL, 0));
  CHECK(datafriend_receive(f.n, datafriend_written(&older)) && pending(&f) == 2);
  datafriend_writer_free(&older);
  /* A new server epoch invalidates the old chain, even at a lower revision. */
  DatafriendWriter epoch = packet(0, 3, 2, 0, datafriend_span(NULL, 0));
  CHECK(datafriend_receive(f.n, datafriend_written(&epoch)) && pending(&f) == 1);
  datafriend_writer_free(&epoch);
  datafriend_network_online(f.n, 0);
  CHECK(!pending(&f) && !f.n->channels[0].opening_tail);
  /* Detach must release an entire chain, not only the last notification. */
  CHECK(datafriend_receive(f.n, datafriend_written(&a)) && datafriend_receive(f.n, datafriend_written(&b)));
  DatafriendBuffer error = {0};
  CHECK(datafriend_network_detach(f.n, 1, &error) == DF_OK);
  CHECK(!f.n->count && !f.replica->network_owner);
  datafriend_free(error.data);
  datafriend_writer_free(&a);
  datafriend_writer_free(&b);
  destroy(&f);
}
static void in_flight(void) {
  fixture f;
  create(&f);
  DatafriendChannel *c = &f.n->channels[0];
  c->request = 7;
  c->state = FETCH;
  c->sent = c->started = datafriend_now_us();
  DatafriendWriter a = update(&f, 1, "one"), b = update(&f, 2, "two");
  CHECK(datafriend_receive(f.n, datafriend_written(&a)) && datafriend_receive(f.n, datafriend_written(&b)));
  datafriend_network_pump(f.n, 4);
  CHECK(pending(&f) == 2 && !f.publications);
  DatafriendWriter reply = packet(7, 1, 1, 2, datafriend_span(NULL, 0));
  CHECK(datafriend_receive(f.n, datafriend_written(&reply)));
  CHECK(!c->request && !c->superseded && pending(&f) == 2);
  datafriend_network_pump(f.n, 4);
  datafriend_network_pump(f.n, 4);
  CHECK(has(&f, 1) && has(&f, 2) && f.publications == 2);
  CHECK(!f.n->stats.optimistic_fallbacks && f.n->stats.restarts == 1);
  datafriend_writer_free(&a);
  datafriend_writer_free(&b);
  datafriend_writer_free(&reply);
  destroy(&f);
}
static void presence_lifecycle(void) {
  char dir[] = "/tmp/datafriend-presence-XXXXXX";
  CHECK(mkdtemp(dir));
  DatafriendBuffer err = {0};
  DatafriendStorage *db = datafriend_storage_open_wire(dir, DF_BUFFERED, 0, &err);
  DatafriendDatabase *s = datafriend_database_open(db, key, &err);
  DatafriendInternalNetwork *n = datafriend_network_open("127.0.0.1", 7777, &err);
  CHECK(s && n && datafriend_network_enable_presence(n) && datafriend_network_follow(n,s,&err)==1);
  CHECK(!datafriend_network_enable_presence(n));
  DatafriendEdit edit = {0};
  const uint32_t cursor = DF_PRESENCE | 3;
  CHECK(datafriend_set(&edit, 42, DF_TRANSIENT|3, datafriend_int(7)));
  CHECK(datafriend_set(&edit, 42, DF_LOCAL|3, datafriend_int(8)));
  CHECK(datafriend_edit_apply(s,&edit)==DF_OK);
  uint64_t tx = datafriend_test_transaction_id(s);
  DatafriendWriter w = {0};
  datafriend_u32(&w,1);
  datafriend_u64(&w,datafriend_pair_key(42,cursor));
  datafriend_blob(&w,datafriend_span((const uint8_t *)"\2\0\0\0\4here",9));
  DatafriendChannel *c=n->channels;
  CHECK(datafriend_receive_presence(n,c,datafriend_written(&w)) && c->presence_at);
  CHECK(datafriend_text_z(s,42,cursor) && !strcmp(datafriend_text_z(s,42,cursor),"here"));
  CHECK(datafriend_test_transaction_id(s)==tx && datafriend_revision(s)==0);
  datafriend_store32(w.data+8,DF_LOCAL|3);
  CHECK(!datafriend_receive_presence(n,c,datafriend_written(&w)));
  CHECK(datafriend_text_z(s,42,cursor) && !strcmp(datafriend_text_z(s,42,cursor),"here"));
  datafriend_store32(w.data+8,cursor);
  size_t original = w.size;
  datafriend_store32(w.data,2);
  datafriend_u64(&w,datafriend_pair_key(42,cursor));
  datafriend_blob(&w,datafriend_span((const uint8_t *)"\2\0\0\0\4here",9));
  CHECK(!datafriend_receive_presence(n,c,datafriend_written(&w)));
  w.size = original;
  datafriend_store32(w.data,1);
  ticks = c->presence_at;
  n->retry = ticks + 1000000;
  CHECK(datafriend_network_prepare(n).timeout_us==0);
  datafriend_network_pump(n,1000);
  DatafriendValue raw;
  CHECK(!c->presence_at && datafriend_get(s,42,cursor,&raw)==DF_ABSENT);
  CHECK(datafriend_get(s,42,DF_LOCAL|3,&raw)==DF_OK && datafriend_get(s,42,DF_TRANSIENT|3,&raw)==DF_OK);
  CHECK(datafriend_test_transaction_id(s)==tx && datafriend_revision(s)==0);
  CHECK(datafriend_receive_presence(n,c,datafriend_written(&w)) && c->presence_at);
  datafriend_writer_free(&w);
  datafriend_network_online(n,0);
  CHECK(!c->presence_at && datafriend_get(s,42,cursor,&raw)==DF_ABSENT);
  uint8_t big[33000]={0};
  CHECK(datafriend_set(&edit,1,2,datafriend_int(1)));
  CHECK(datafriend_set(&edit,1,cursor,datafriend_bytes_value(big,sizeof big)));
  CHECK(datafriend_set(&edit,2,cursor,datafriend_bytes_value(big,sizeof big)));
  CHECK(datafriend_edit_apply(s,&edit)==DF_ERROR && datafriend_get(s,1,2,&raw)==DF_ABSENT);
  CHECK(datafriend_test_transaction_id(s)==tx && datafriend_revision(s)==0);
  datafriend_edit_free(&edit);
  datafriend_network_close(n);
  CHECK(datafriend_storage_close(db,&err)==DF_OK);
  clean(dir);
}
int main(void) {
  presence_lifecycle();
  ordered_budget();
  idle_channels_skip_clock();
  catch_up_in_one_frame();
  busy_channel_is_fair();
  missing_predecessor();
  overflow();
  lifecycle();
  in_flight();
  puts("PASS: ordered subscriber deltas, pump budgets, fingerprint fallback and queue lifecycle");
  return 0;
}
