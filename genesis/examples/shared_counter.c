// Two independent publishers, each with its own Genesis runtime and file checkouts.
#include "collaboration_sharing.h"
#include "collaboration_versions.h"
#include "collaboration_watch.h"
#include "genesis_collaboration.h"
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char counter[] = "#include \"genesis.h\"\n"
                              "static int count;\n"
                              "static int step(void) { return 1; }\n"
                              "static int bonus(void) { return 0; }\n"
                              "void init(Genesis *app, DatafriendDatabase *data) { count = 0; }\n"
                              "void frame(const GenesisFrame *f) {\n"
                              "  count += step() + bonus();\n"
                              "  *(int *)f->targets[0].surface = count;\n"
                              "}\n";

typedef struct {
  const char *name;
  char path[128];
  Collaboration *doc;
  CollaborationWatch *watch;
  char digits[3];
} Branch;

typedef struct {
  DatafriendDatabase *program, *data, *mirror;
  DatafriendNetwork *network;
  CollaborationPublisher *publisher;
  DatafriendWatch *tails;
  Genesis *app;
  Branch branches[2], *active;
  bool incoming, frame;
  int wake[2];
  unsigned actor;
} Host;

// Only the two integer literals are editable in this network demonstration.
// Check the complete live source before opening Genesis or servicing a frame.
static bool inspect(Branch *b) {
  char *source = collaboration_text(b->doc);
  char expected[sizeof counter];
  memcpy(expected, counter, sizeof counter);
  size_t i = strstr(counter, "return 1") - counter + 7;
  size_t j = strstr(counter, "return 0") - counter + 7;
  bool ok = source && strlen(source) == sizeof counter - 1;
  if (ok) {
    expected[i] = source[i];
    expected[j] = source[j];
    ok = expected[i] >= '0' && expected[i] <= '9' && expected[j] >= '0' && expected[j] <= '9' &&
         !strcmp(source, expected);
  }
  free(source);
  if (!ok) {
    fprintf(stderr, "Rejected change outside counter literals in %s\n", b->name);
    return false;
  }
  b->digits[0] = expected[i];
  b->digits[1] = expected[j];
  return true;
}

static void wake(void *context) {
  Host *h = context;
  while (write(h->wake[1], "!", 1) < 0 && errno == EINTR) {
  }
}

static void received(void *context, DatafriendView *view) {
  (void)view;
  ((Host *)context)->incoming = true;
}

static void schedule(void *context, double deadline) {
  (void)deadline; // This counter only requests immediate frames.
  ((Host *)context)->frame = true;
}

static bool select_branch(Host *h, Branch *branch) {
  if (!branch->doc || !inspect(branch)) return false;
  GenesisDocument entry = {"main.c", branch->doc};
  if (!genesis_collaboration_bind(h->program, &entry, 1)) return false;
  h->active = branch;
  if (!h->app) h->app = genesis_collaboration_open((GenesisConfig){h->program, h->data, schedule, h});
  return h->app != NULL;
}

static bool checkout(Host *h, Branch *b, Collaboration *doc) {
  b->doc = doc;
  if (!doc || !inspect(b) || collaboration_files_checkout(doc, b->path) != COLLABORATION_OK)
    return false;
  b->watch = collaboration_watch(doc, b->path, wake, h);
  return b->watch && (h->active || select_branch(h, b));
}

static bool pull(Host *h) {
  h->incoming = false;
  for (unsigned i = 0; i < 2; ++i) {
    Branch *b = &h->branches[i];
    if (!b->doc) {
      Collaboration *doc = collaboration_join(h->program, b->name, h->actor, h->mirror);
      if (doc && !checkout(h, b, doc)) return false;
    } else {
      CollaborationResult r = collaboration_pull(b->doc, h->mirror);
      if (r != COLLABORATION_OK && r != COLLABORATION_MISSING) {
        fprintf(stderr, "Pull %s failed (%d)\n", b->name, r);
        return false;
      }
    }
  }
  return true;
}

static bool reconcile(Host *h) {
  char bytes[64];
  ssize_t n;
  do n = read(h->wake[0], bytes, sizeof bytes);
  while (n < 0 && errno == EINTR);
  if (n <= 0) return false;
  for (unsigned i = 0; i < 2; ++i) {
    Branch *b = &h->branches[i];
    if (!b->watch) continue;
    char *preview = NULL;
    CollaborationResult r = collaboration_watch_sync(b->watch, &preview);
    if (preview) fputs(preview, stderr);
    free(preview);
    if (r == COLLABORATION_DIRTY) continue; // Wait for the pending disk notification.
    if (r != COLLABORATION_OK || !inspect(b)) {
      fprintf(stderr, "Checkout %s failed (%d)\n", b->name, r);
      return false;
    }
    printf("file %s %s\n", b->name, b->digits);
  }
  return true;
}

static bool draw(Host *h) {
  h->frame = false;
  if (!inspect(h->active)) return false;
  int value = 0;
  GenesisTarget target = {.surface = &value};
  GenesisFrame frame = {.targets = &target, .target_count = 1};
  GenesisReload r = genesis_frame(h->app, &frame);
  if (r != GENESIS_UNCHANGED && r != GENESIS_RELOADED) return false;
  printf("frame %s %s %d %s\n", h->active->name, h->active->digits, value,
         r == GENESIS_RELOADED ? "reload" : "tick");
  return true;
}

static bool merge(Host *h) {
  Collaboration *main = h->branches[0].doc, *trial = h->branches[1].doc;
  if (!main || !trial) return false;
  CollaborationVersion a = collaboration_versions_snapshot(main);
  CollaborationVersion b = collaboration_versions_snapshot(trial);
  if (!a || !b || collaboration_versions_merge(main, b, NULL) != COLLABORATION_OK) return false;
  CollaborationVersion merged = collaboration_versions_head(main);
  DatafriendValue parent;
  uint32_t id;
  if (datafriend_get(h->program, merged, COLLABORATION_PARENT, &parent) != DF_OK ||
      datafriend_value_entity(parent, &id) != DF_OK || id != a ||
      datafriend_get(h->program, merged, COLLABORATION_SECOND_PARENT, &parent) != DF_OK ||
      datafriend_value_entity(parent, &id) != DF_OK || id != b)
    return false;
  puts("merged main trial");
  return true;
}

static bool command(Host *h, const char *line) {
  Branch *main = &h->branches[0], *trial = &h->branches[1];
  if (!strcmp(line, "tick") && h->app) {
    genesis_request_frame(h->app);
  } else if (!strcmp(line, "share") || !strcmp(line, "pause") || !strcmp(line, "private")) {
    CollaborationSharing mode = !strcmp(line, "share")   ? COLLABORATION_SHARING
                                : !strcmp(line, "pause") ? COLLABORATION_PAUSED
                                                         : COLLABORATION_PRIVATE;
    if (!collaboration_set_sharing(h->publisher, mode)) {
      puts("sharing change rejected");
      return true;
    }
    printf("%s%s\n", line, collaboration_withdrawing(h->publisher) ? " pending" : "");
  } else if (!strcmp(line, "offline") || !strcmp(line, "online")) {
    datafriend_network_online(h->network, !strcmp(line, "online"));
    printf("%s connected=%d\n", line, datafriend_network_connected(h->network));
  } else if (!strcmp(line, "fork") && h->actor == 1 && !trial->doc) {
    CollaborationVersion v = collaboration_versions_snapshot(main->doc);
    return v && checkout(h, trial, collaboration_versions_fork(h->program, v, "trial", h->actor, "g1"));
  } else if (!strcmp(line, "merge") && h->actor == 1) {
    return merge(h);
  } else if (!strcmp(line, "use trial")) {
    return select_branch(h, trial);
  } else if (!strcmp(line, "use main")) {
    return select_branch(h, main);
  } else
    return false;
  return true;
}

static bool run(Host *h) {
  for (;;) {
    datafriend_network_pump(h->network, 2000);
    if (collaboration_withdrawing(h->publisher)) {
      if (!collaboration_publisher_update(h->publisher)) return false;
      if (!collaboration_withdrawing(h->publisher)) puts("withdrawn");
    }
    if (h->incoming && !pull(h)) return false;
    if (h->frame && !draw(h)) return false;

    DatafriendNetworkWatch w = datafriend_network_prepare(h->network);
    short events =
        (w.events & DF_NETWORK_READ ? POLLIN : 0) | (w.events & DF_NETWORK_WRITE ? POLLOUT : 0);
    struct pollfd fds[] = {{STDIN_FILENO, POLLIN, 0}, {h->wake[0], POLLIN, 0}, {w.fd, events, 0}};
    int ms = w.timeout_us == UINT64_MAX       ? -1
             : w.timeout_us / 1000 >= INT_MAX ? INT_MAX
                                              : (int)((w.timeout_us + 999) / 1000);
    int n = poll(fds, 3, ms);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) return false;
    if (fds[1].revents && !reconcile(h)) return false;
    if (fds[0].revents) {
      char line[128];
      if (!fgets(line, sizeof line, stdin)) return true;
      line[strcspn(line, "\r\n")] = 0;
      if (!strcmp(line, "quit")) return true;
      if (!command(h, line)) {
        fprintf(stderr, "Command failed: %s\n", line);
        return false;
      }
    }
  }
}

int main(int argc, char **argv) {
  if (argc != 4 || (strcmp(argv[3], "create") && strcmp(argv[3], "join"))) {
    fputs("Usage: genesis_shared_counter ADDRESS PORT create|join\n", stderr);
    return 2;
  }
  char *end;
  long port = strtol(argv[2], &end, 10);
  if (*end || port < 1 || port > 65535) return 2;
  setvbuf(stdin, NULL, _IONBF, 0);
  setvbuf(stdout, NULL, _IONBF, 0);
  Host h = {.branches = {{.name = "main"}, {.name = "trial"}},
            .actor = !strcmp(argv[3], "create") ? 1 : 2};
  char dir[] = "/tmp/genesis-counter-XXXXXX", key[65], peer[80];
  if (pipe(h.wake) || !mkdtemp(dir)) return 1;
  for (unsigned i = 0; i < 2; ++i)
    snprintf(h.branches[i].path, sizeof h.branches[i].path, "%s/%s.c", dir, h.branches[i].name);

  bool ok = false;
  DatafriendBuffer error = {0};
  DatafriendStorage *storage = NULL;
  void *signer = datafriend_identity_open(NULL, 0, 1, &error);
  if (!signer) goto done;
  for (int i = 0; i < 32; ++i) snprintf(key + i * 2, 3, "%02x", error.data[i]);
  datafriend_free(error.data);
  error = (DatafriendBuffer){0};
  printf("ready %s %s\n", key, dir);
  if (!fgets(peer, sizeof peer, stdin)) goto done;
  peer[strcspn(peer, "\r\n")] = 0;
  if (strlen(peer) != 64 || strspn(peer, "0123456789abcdef") != 64 || !strcmp(peer, key)) goto done;

  storage = datafriend_storage_open(dir, DF_SYNC, 64 << 20, &error);
  if (!storage) goto done;
  h.program = datafriend_database_open(storage, key, &error);
  if (!h.program) goto done;
  h.data = datafriend_database_open(storage, "data", &error);
  if (!h.data) goto done;
  h.mirror = datafriend_database_open(storage, peer, &error);
  if (!h.mirror || !collaboration_ensure(h.mirror)) goto done;
  DatafriendMatch tail = {datafriend_var(0), COLLABORATION_TAIL, datafriend_var(1), true};
  h.tails = datafriend_watch_query(h.mirror, (DatafriendQuerySpec){&tail, 1, false},
                                   (DatafriendClosure){received, &h});
  if (!h.tails) goto done;
  if (h.actor == 1 &&
      !checkout(&h, h.branches, collaboration_create(h.program, "main", 1, "g1", counter)))
    goto done;
  h.network = datafriend_network_open(argv[1], (uint16_t)port, &error);
  if (!h.network) goto done;
  h.publisher = collaboration_publisher_open(h.program, h.network, signer);
  // Each demo starts with a fresh identity and explicitly opts into sharing.
  if (!h.publisher || !collaboration_set_sharing(h.publisher, COLLABORATION_SHARING) ||
      !datafriend_network_follow(h.network, h.mirror, &error))
    goto done;
  ok = run(&h);
done:
  if (!ok)
    fprintf(stderr, "Counter failed: %.*s\n", (int)error.size, error.data ? (char *)error.data : "");
  datafriend_free(error.data);
  if (h.network) {
    const DatafriendNetworkStats *stats = datafriend_network_statistics(h.network);
    printf("stats %llu %llu %llu %llu\n", (unsigned long long)stats->connections,
           (unsigned long long)stats->signed_batches, (unsigned long long)stats->sent,
           (unsigned long long)stats->received);
    if (!ok || !stats->signed_batches) fprintf(stderr, "%s\n", datafriend_network_error(h.network));
    if (!collaboration_publisher_close(h.publisher)) ok = false;
    datafriend_network_close(h.network);
  }
  if (h.tails) datafriend_watch_remove(h.mirror, &h.tails);
  genesis_close(h.app);
  for (unsigned i = 0; i < 2; ++i) {
    collaboration_watch_stop(h.branches[i].watch);
    collaboration_close(h.branches[i].doc);
    unlink(h.branches[i].path);
  }
  close(h.wake[0]);
  close(h.wake[1]);
  if (signer) datafriend_identity_close(signer);
  if (storage) {
    error = (DatafriendBuffer){0};
    if (datafriend_storage_close(storage, &error) != DF_OK) ok = false;
    datafriend_free(error.data);
  }
  const char *files[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (unsigned i = 0; i < 3; ++i) {
    char path[128];
    snprintf(path, sizeof path, "%s/%s", dir, files[i]);
    unlink(path);
  }
  return rmdir(dir) || !ok;
}
