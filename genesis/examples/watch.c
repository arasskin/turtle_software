// A minimal POSIX host. The example program writes an int to its first surface.
#include "collaboration_watch.h"
#include "genesis_collaboration.h"
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static void genesis_example_signal(void *context) {
  int fd = *(int *)context;
  ssize_t rc;
  do rc = write(fd, "!", 1);
  while (rc < 0 && errno == EINTR);
}

static void genesis_example_schedule(void *context, double deadline) { *(double *)context = deadline; }

static double genesis_example_now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static bool genesis_example_sync(CollaborationWatch *watch, int fd) {
  char byte, *preview = NULL;
  ssize_t n;
  do n = read(fd, &byte, 1);
  while (n < 0 && errno == EINTR);
  if (n != 1) return false;
  CollaborationResult status = collaboration_watch_sync(watch, &preview);
  if (preview) fputs(preview, stderr);
  free(preview);
  if (status != COLLABORATION_OK) fprintf(stderr, "Checkout status %d\n", status);
  return status == COLLABORATION_OK;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    fputs("Usage: genesis_watch DATABASE_DIRECTORY TRUSTED_SOURCE_FILE\n", stderr);
    return 2;
  }
  int signal[2];
  if (pipe(signal)) return 1;
  int result = 1;
  DatafriendBuffer error = {0};
  DatafriendStorage *storage = datafriend_storage_open(argv[1], DF_SYNC, 0, &error);
  Collaboration *doc = NULL;
  CollaborationWatch *watch = NULL;
  Genesis *app = NULL;
  if (!storage) goto done;
  DatafriendDatabase *program = datafriend_database_open(storage, "program", &error);
  if (!program) goto done;
  DatafriendDatabase *data = datafriend_database_open(storage, "data", &error);
  if (!data) goto done;
  doc = collaboration_open(program, "example");
  if (!doc) doc = collaboration_files_track(program, "example", 1, "first", argv[2]);
  if (!doc) goto done;
  watch = collaboration_watch(doc, argv[2], genesis_example_signal, &signal[1]);
  if (!watch || !genesis_example_sync(watch, signal[0])) goto done;
  if (!genesis_collaboration_bind(program, &(GenesisDocument){"main.c", doc}, 1)) goto done;
  double next = INFINITY, previous = genesis_example_now();
  app = genesis_collaboration_open((GenesisConfig){program, data, genesis_example_schedule, &next});
  if (!app) goto done;
  puts("Watching. Press Enter to stop.");
  struct pollfd input[] = {{signal[0], POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
  for (;;) {
    double now = genesis_example_now();
    if (next <= now) {
      int value = 0;
      GenesisTarget target = {.surface = &value};
      GenesisFrame frame = {.targets = &target, .target_count = 1, .time = now, .delta = now - previous};
      previous = now;
      next = INFINITY;
      GenesisReload reload = genesis_frame(app, &frame);
      if (reload == GENESIS_RESTART_REQUIRED) fputs("Restart required\n", stderr);
      if (reload == GENESIS_COMPILE_ERROR) fputs("Keeping the last working program\n", stderr);
      printf("Frame %d\n", value);
      fflush(stdout);
    }
    // The kernel waits for a pipe notification, stdin or an actual frame deadline.
    double delay = ceil((next - genesis_example_now()) * 1000);
    int timeout = isinf(next) ? -1 : delay <= 0 ? 0 : delay >= INT_MAX ? INT_MAX : (int)delay;
    int n = poll(input, 2, timeout);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) goto done;
    if (input[1].revents) break;
    if (input[0].revents) genesis_example_sync(watch, signal[0]);
  }
  result = 0;
done:
  if (result) fputs("Unable to run the watched source. Check the database and file paths.\n", stderr);
  genesis_close(app);
  collaboration_watch_stop(watch);
  collaboration_close(doc);
  datafriend_free(error.data);
  if (storage) {
    error = (DatafriendBuffer){0};
    if (datafriend_storage_close(storage, &error) != DF_OK) result = 1;
    datafriend_free(error.data);
  }
  close(signal[0]);
  close(signal[1]);
  return result;
}
