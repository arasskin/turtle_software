#include "genesis.h"

enum { Counter = 1, StoragePath = 1 };

static DatafriendStorage *storage;
static Genesis *counter;

static void wake(void *context, double deadline) {
  genesis_request_frame_at(context, deadline);
}

void init(Genesis *app, DatafriendDatabase *data) {
  const char *path = datafriend_text_z(data, Counter, StoragePath);
  if (!path) return;

  DatafriendBuffer error = {0};
  storage = datafriend_storage_open(path, DF_BUFFERED, 0, &error);
  if (!storage) goto done;

  DatafriendDatabase *program = datafriend_database_find(storage, "program", &error);
  if (!program) goto done;
  DatafriendDatabase *state = datafriend_database_open(storage, "data", &error);
  if (!state) goto done;

  counter = genesis_open((GenesisConfig){
      .program = program,
      .data = state,
      .schedule = wake,
      .context = app,
  });

done:
  datafriend_free(error.data);
}

void frame(const GenesisFrame *frame) {
  if (counter) genesis_frame(counter, frame);
}

void shutdown(void) {
  genesis_close(counter);
  DatafriendBuffer error = {0};
  datafriend_storage_close(storage, &error);
  datafriend_free(error.data);
}
