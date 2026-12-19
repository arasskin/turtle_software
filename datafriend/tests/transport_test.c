#include "test_support.h"
#include "datafriend/network.h"
#include <time.h>
#include <inttypes.h>
static void hex(char out[65], void *id) {
  const uint8_t *key = df_identity_public(id);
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
static void await_sync(df_network *x, df_network *y, df_store *a, df_store *b, df_view *v,
                       size_t size) {
  double deadline = now() + 45;
  while ((v && df_view_size(v) != size) || (a && !converged(a, b)) || !df_network_settled(x) ||
         !df_network_settled(y)) {
    df_network_pump(x, 2000);
    df_network_pump(y, 2000);
    if (now() > deadline) {
      fprintf(stderr, "Timeout: %s / %s\n", df_network_error(x), df_network_error(y));
      exit(1);
    }
    pause_ms(1);
  }
}
static void edit(df_store *s, uint32_t id, const char *value) {
  edit_store(s, &(fact){id, UINT32_MAX, str(value)}, 1, NULL, 0);
}
int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: transport_test HOST PORT\n");
    return 1;
  }
  long port = strtol(argv[2], NULL, 10);
  require(port > 0 && port <= 65535, "port");
  atexit(cleanup);
  df_buffer error = {0};
  void *a = df_identity_open(NULL, 0, 1, &error);
  require(a, "identity");
  df_free(error.data);
  void *b = df_identity_open(NULL, 0, 1, &error);
  require(b, "second identity");
  df_free(error.data);
  char ka[65], kb[65];
  hex(ka, a);
  hex(kb, b);
  df_store *owner = open_options(directory(), DF_ASYNC, 1 << 26, ka, false);
  df_store *replica = open_options(directory(), DF_ASYNC, 1 << 26, ka, false);
  df_store *other = open_options(directory(), DF_ASYNC, 1 << 26, kb, false);
  df_store *other_replica = open_options(directory(), DF_ASYNC, 1 << 26, kb, false);
  df_watch *watch = df_watch_query(replica, (df_query_spec){.all = true}, (df_closure){0});
  require(watch, "watch");
  df_view *result = watch->result;
  unsigned notifications = 0;
  df_network *x = df_network_open(argv[1], port, &error);
  df_network *y = df_network_open(argv[1], port, &error);
  require(x && y && !df_network_measure(x, 1000, &error), "networks");
  require(df_network_push(x, owner, a, &error) &&
              df_network_subscribe(x, other_replica, kb, NULL, NULL, &error) &&
              df_network_push(y, other, b, &error) &&
              df_network_subscribe(y, replica, ka, published, &notifications, &error),
          "channels");
  await_sync(x, y, NULL, NULL, NULL, 0);
  // An empty owner needs only the opening comparison and signed creation.
  // A separate operation-1 round would restore the old extra round trip.
  size_t initial_count = 0;
  const df_request_timing *initial_samples = df_network_samples(x, &initial_count);
  unsigned initial_openings = 0, initial_applies = 0;
  for (size_t i = 0; i < initial_count; ++i) {
    const df_request_timing sample = initial_samples[i];
    if (sample.channel != 1)
      continue;
    require(sample.operation != 1, "Owner opening repeated the first reconciliation round");
    initial_openings += sample.operation == 0;
    initial_applies += sample.operation == 3;
  }
  require(initial_openings == 1 && initial_applies == 1,
          "Missing opening or signed empty creation");
  // First establish a signed baseline, then exercise only the fast path.
  edit(owner, 1, "baseline");
  await_sync(x, y, NULL, NULL, result, 1);
  uint64_t responses = df_network_statistics(x)->request_count;
  uint64_t requests = df_network_statistics(x)->requests,
           uploads = df_network_statistics(x)->optimistic_uploads,
           publications = df_network_statistics(y)->optimistic_publications;
  edit(owner, 1, "one trip");
  await_sync(x, y, owner, replica, NULL, 0);
  if (df_network_statistics(x)->requests != requests + 1 ||
      df_network_statistics(x)->optimistic_uploads != uploads + 1 ||
      df_network_statistics(y)->optimistic_publications != publications + 1)
    require(false, "expected one upload and direct publication");
  if (df_network_statistics(x)->request_count != responses)
    require(false, "Upload produced a success reply");
  size_t sample_count = 0;
  const df_request_timing *samples = df_network_samples(x, &sample_count);
  bool measured = false;
  for (size_t i = 0; i < sample_count; ++i)

    if (samples[i].operation == 6 && samples[i].snapshot_revision == df_revision(owner))
      measured = samples[i].sent_us > 0 && samples[i].elapsed_us == 0;
  if (!measured)
    require(false, "Missing send-only timing");
  // Another connection changes the server behind this owner's journal. Queue
  // subsequent edits before recovery; reconcile the newest owner state in full.
  {
    df_store *rogue = open_options(directory(), DF_ASYNC, 1 << 26, ka, false);
    edit(rogue, 7000, "server-only");
    df_network *z = df_network_open(argv[1], port, &error);
    require(z && df_network_push(z, rogue, a, &error), "rogue network");
    double deadline = now() + 15;
    while (!converged(rogue, replica) || !df_network_settled(z)) {
      df_network_pump(z, 2000);
      df_network_pump(y, 2000);
      if (now() > deadline)
        require(false, "Rogue sync timeout");
      pause_ms(1);
    }
    df_network_close(z);
    close_store(rogue);
  }
  uint64_t owner_fallback = df_network_statistics(x)->optimistic_fallbacks;
  for (int i = 0; i < 20; i++) {
    char label[40];
    snprintf(label, sizeof(label), "pipeline %d", i);
    edit(owner, 1, label);
    df_network_pump(x, 2000);
  }
  await_sync(x, y, owner, replica, NULL, 0);
  if (df_network_statistics(x)->optimistic_fallbacks <= owner_fallback)
    require(false, "Missing owner recovery");
  // A corrupt replica must reject the candidate transaction and reconcile.
  edit(replica, 9000, "replica-only");
  uint64_t fallback = df_network_statistics(y)->optimistic_fallbacks;
  edit(owner, 1, "repair subscriber");
  await_sync(x, y, owner, replica, NULL, 0);
  if (df_network_statistics(y)->optimistic_fallbacks != fallback + 1)
    require(false, "Missing subscriber fallback");
  fact changes[300];
  char block[1000];
  memset(block, 'x', sizeof(block));
  for (size_t i = 0; i < 300; i++)
    changes[i] = (fact){i + 1, UINT32_MAX, lb_bytes_make(block, sizeof(block))};
  edit_store(owner, changes, 300, NULL, 0);
  edit(other, 1, "peer");
  await_sync(x, y, other, other_replica, result, 300);
  if (!converged(owner, replica))
    require(false, "Initial mismatch");
  df_network_online(y, 0);
  edit_store(owner, &(fact){1, UINT32_MAX, LIT("edited 🌍")}, 1, &changes[1], 1);
  for (int i = 0; i < 100; i++) {
    df_network_pump(x, 2000);
    pause_ms(1);
  }
  df_network_online(y, 1);
  await_sync(x, y, owner, replica, result, 299);
  // Several revisions while snapshots/fetches are active: stale pages never publish
  // into a newer exchange; eventual contents equal the current owner exactly.
  for (int i = 0; i < 50; i++) {
    char label[40];
    snprintf(label, sizeof(label), "%d", i);
    edit(owner, 1, label);
    df_network_pump(x, 2000);
    df_network_pump(y, 2000);
    pause_ms(2);
  }
  await_sync(x, y, owner, replica, NULL, 0);
  records facts = export_records(owner);
  for (size_t i = 0; i < facts.n; i++)
    facts.items[i].deleted = true;
  import_records(owner, facts, 13, false);
  await_sync(x, y, NULL, NULL, result, 0);
  if (!notifications || df_network_statistics(x)->signed_batches == 0 ||
      df_network_statistics(y)->signed_batches == 0)
    require(false, "Missing publications/signatures");
  printf("PASS native TCP interoperability, sent=%" PRIu64 " received=%" PRIu64
         " notifications=%u\n",
         df_network_statistics(x)->sent + df_network_statistics(y)->sent,
         df_network_statistics(x)->received + df_network_statistics(y)->received, notifications);
  df_network_close(x);
  df_network_close(y);
  close_store(owner);
  close_store(replica);
  close_store(other);
  close_store(other_replica);
  df_identity_close(a);
  df_identity_close(b);
}
