#include "test_support.h"
#include "datafriend_network.h"
#include <time.h>
#include <inttypes.h>
static void hex(char out[65], void *id) {
  const uint8_t *key = datafriend_identity_public(id);
  for (size_t i = 0; i < 32; i++)
    snprintf(out + 2 * i, 3, "%02x", key[i]);
}
static void published(void *p, const uint64_t *views, size_t n) {
  (void)views;
  if (n)
    ++*(unsigned *)p;
}
static double now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec + t.tv_nsec * 1e-9;
}
static void pause_ms(long ms) { nanosleep(&(struct timespec){0, ms * 1000000}, NULL); }
static void await_sync(DatafriendNetwork *x, DatafriendNetwork *y, DatafriendDatabase *a, DatafriendDatabase *b, DatafriendView *v,
                       size_t size) {
  double deadline = now() + 45;
  while ((v && datafriend_view_size(v) != size) || (a && !converged(a, b)) || !datafriend_network_settled(x) ||
         !datafriend_network_settled(y)) {
    datafriend_network_pump(x, 2000);
    datafriend_network_pump(y, 2000);
    if (now() > deadline) {
      fprintf(stderr, "Timeout: %s / %s\n", datafriend_network_error(x), datafriend_network_error(y));
      exit(1);
    }
    pause_ms(1);
  }
}
static void edit(DatafriendDatabase *s, uint32_t id, const char *value) {
  edit_namespace(s, &(fact){id, UINT32_MAX, str(value)}, 1, NULL, 0);
}
int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: transport_test HOST PORT\n");
    return 1;
  }
  long port = strtol(argv[2], NULL, 10);
  REQUIRE(port > 0 && port <= 65535, "port");
  atexit(cleanup);
  DatafriendBuffer error = {0};
  void *a = datafriend_identity_open(NULL, 0, 1, &error);
  REQUIRE(a, "identity");
  datafriend_free(error.data);
  void *b = datafriend_identity_open(NULL, 0, 1, &error);
  REQUIRE(b, "second identity");
  datafriend_free(error.data);
  char ka[65], kb[65];
  hex(ka, a);
  hex(kb, b);
  DatafriendDatabase *owner = open_options(directory(), DF_ASYNC, 1 << 26, ka, false);
  DatafriendDatabase *replica = open_options(directory(), DF_ASYNC, 1 << 26, ka, false);
  DatafriendDatabase *other = open_options(directory(), DF_ASYNC, 1 << 26, kb, false);
  DatafriendDatabase *other_replica = open_options(directory(), DF_ASYNC, 1 << 26, kb, false);
  DatafriendWatch *watch = datafriend_watch_query(replica, (DatafriendQuerySpec){.all = true}, (DatafriendClosure){0});
  REQUIRE(watch, "watch");
  DatafriendView *result = watch->result;
  unsigned notifications = 0;
  DatafriendNetwork *x = datafriend_network_open(argv[1], port, &error);
  DatafriendNetwork *y = datafriend_network_open(argv[1], port, &error);
  REQUIRE(x && y && !datafriend_network_measure(x, 1000, &error), "networks");
  REQUIRE(datafriend_network_push(x, owner, a, &error) &&
              datafriend_network_subscribe(x, other_replica, kb, NULL, NULL, &error) &&
              datafriend_network_push(y, other, b, &error) &&
              datafriend_network_subscribe(y, replica, ka, published, &notifications, &error),
          "channels");
  await_sync(x, y, NULL, NULL, NULL, 0);
  // An empty owner needs only the opening comparison and signed creation.
  // A separate operation-1 round would restore the old extra round trip.
  size_t initial_count = 0;
  const DatafriendRequestTiming *initial_samples = datafriend_network_samples(x, &initial_count);
  unsigned initial_openings = 0, initial_applies = 0;
  for (size_t i = 0; i < initial_count; ++i) {
    const DatafriendRequestTiming sample = initial_samples[i];
    if (sample.channel != 1)
      continue;
    REQUIRE(sample.operation != 1, "Owner opening repeated the first reconciliation round");
    initial_openings += sample.operation == 0;
    initial_applies += sample.operation == 3;
  }
  REQUIRE(initial_openings == 1 && initial_applies == 1,
          "Missing opening or signed empty creation");
  // First establish a signed baseline, then exercise only the fast path.
  edit(owner, 1, "baseline");
  await_sync(x, y, NULL, NULL, result, 1);
  uint64_t responses = datafriend_network_statistics(x)->request_count;
  uint64_t requests = datafriend_network_statistics(x)->requests,
           uploads = datafriend_network_statistics(x)->optimistic_uploads,
           publications = datafriend_network_statistics(y)->optimistic_publications;
  edit(owner, 1, "one trip");
  await_sync(x, y, owner, replica, NULL, 0);
  if (datafriend_network_statistics(x)->requests != requests + 1 ||
      datafriend_network_statistics(x)->optimistic_uploads != uploads + 1 ||
      datafriend_network_statistics(y)->optimistic_publications != publications + 1)
    REQUIRE(false, "expected one upload and direct publication");
  if (datafriend_network_statistics(x)->request_count != responses)
    REQUIRE(false, "Upload produced a success reply");
  size_t sample_count = 0;
  const DatafriendRequestTiming *samples = datafriend_network_samples(x, &sample_count);
  bool measured = false;
  for (size_t i = 0; i < sample_count; ++i)

    if (samples[i].operation == 6 && samples[i].snapshot_revision == datafriend_revision(owner))
      measured = samples[i].sent_us > 0 && samples[i].elapsed_us == 0;
  if (!measured)
    REQUIRE(false, "Missing send-only timing");
  // Another connection changes the server behind this owner's journal. Queue
  // subsequent edits before recovery; reconcile the newest owner state in full.
  {
    DatafriendDatabase *rogue = open_options(directory(), DF_ASYNC, 1 << 26, ka, false);
    edit(rogue, 7000, "server-only");
    DatafriendNetwork *z = datafriend_network_open(argv[1], port, &error);
    REQUIRE(z && datafriend_network_push(z, rogue, a, &error), "rogue network");
    double deadline = now() + 15;
    while (!converged(rogue, replica) || !datafriend_network_settled(z)) {
      datafriend_network_pump(z, 2000);
      datafriend_network_pump(y, 2000);
      if (now() > deadline)
        REQUIRE(false, "Rogue sync timeout");
      pause_ms(1);
    }
    datafriend_network_close(z);
    close_namespace(rogue);
  }
  uint64_t owner_fallback = datafriend_network_statistics(x)->optimistic_fallbacks;
  for (int i = 0; i < 20; i++) {
    char label[40];
    snprintf(label, sizeof(label), "pipeline %d", i);
    edit(owner, 1, label);
    datafriend_network_pump(x, 2000);
  }
  await_sync(x, y, owner, replica, NULL, 0);
  if (datafriend_network_statistics(x)->optimistic_fallbacks <= owner_fallback)
    REQUIRE(false, "Missing owner recovery");
  // A corrupt replica must reject the candidate transaction and reconcile.
  edit(replica, 9000, "replica-only");
  uint64_t fallback = datafriend_network_statistics(y)->optimistic_fallbacks;
  edit(owner, 1, "repair subscriber");
  await_sync(x, y, owner, replica, NULL, 0);
  if (datafriend_network_statistics(y)->optimistic_fallbacks != fallback + 1)
    REQUIRE(false, "Missing subscriber fallback");
  fact changes[300];
  char block[1000];
  memset(block, 'x', sizeof(block));
  for (size_t i = 0; i < 300; i++)
    changes[i] = (fact){i + 1, UINT32_MAX, littlebear_bytes_make(block, sizeof(block))};
  edit_namespace(owner, changes, 300, NULL, 0);
  edit(other, 1, "peer");
  await_sync(x, y, other, other_replica, result, 300);
  if (!converged(owner, replica))
    REQUIRE(false, "Initial mismatch");
  datafriend_network_online(y, 0);
  edit_namespace(owner, &(fact){1, UINT32_MAX, LIT("edited 🌍")}, 1, &changes[1], 1);
  for (int i = 0; i < 100; i++) {
    datafriend_network_pump(x, 2000);
    pause_ms(1);
  }
  datafriend_network_online(y, 1);
  await_sync(x, y, owner, replica, result, 299);
  // Several revisions while snapshots/fetches are active: stale pages never publish
  // into a newer exchange; eventual contents equal the current owner exactly.
  for (int i = 0; i < 50; i++) {
    char label[40];
    snprintf(label, sizeof(label), "%d", i);
    edit(owner, 1, label);
    datafriend_network_pump(x, 2000);
    datafriend_network_pump(y, 2000);
    pause_ms(2);
  }
  await_sync(x, y, owner, replica, NULL, 0);
  records facts = export_records(owner);
  for (size_t i = 0; i < facts.n; i++)
    facts.items[i].deleted = true;
  import_records(owner, facts, 13, false);
  await_sync(x, y, NULL, NULL, result, 0);
  if (!notifications || datafriend_network_statistics(x)->signed_batches == 0 ||
      datafriend_network_statistics(y)->signed_batches == 0)
    REQUIRE(false, "Missing publications/signatures");
  printf("PASS native TCP interoperability, sent=%" PRIu64 " received=%" PRIu64
         " notifications=%u\n",
         datafriend_network_statistics(x)->sent + datafriend_network_statistics(y)->sent,
         datafriend_network_statistics(x)->received + datafriend_network_statistics(y)->received, notifications);
  datafriend_network_close(x);
  datafriend_network_close(y);
  close_namespace(owner);
  close_namespace(replica);
  close_namespace(other);
  close_namespace(other_replica);
  datafriend_identity_close(a);
  datafriend_identity_close(b);
}
