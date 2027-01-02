#include "genesis.h"
#include "datafriend_spaces.h"
#include "target.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define CHECK(x)                                                                                   \
  do {                                                                                             \
    if (!(x)) {                                                                                    \
      fprintf(stderr, "line %d: %s\n", __LINE__, #x);                                              \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)

typedef struct {
  char path[64];
  DatafriendStorage *storage;
  DatafriendDatabase *db;
} Database;
static Database database(void) {
  Database d = {"/tmp/genesis-test-XXXXXX", NULL};
  DatafriendBuffer error = {0};
  CHECK(mkdtemp(d.path));
  d.storage = datafriend_storage_open(d.path, DF_BUFFERED, 1 << 24, &error);
  CHECK(d.storage);
  d.db = datafriend_database_open(d.storage, "program", &error);
  CHECK(d.db);
  return d;
}

static void reopen(Database *d) {
  DatafriendBuffer error = {0};
  CHECK(datafriend_storage_close(d->storage, &error) == DF_OK);
  d->storage = datafriend_storage_open(d->path, DF_BUFFERED, 1 << 24, &error);
  CHECK(d->storage);
  d->db = datafriend_database_find(d->storage, "program", &error);
  CHECK(d->db);
}

static void finish(Database d) {
  DatafriendBuffer error = {0};
  CHECK(datafriend_storage_close(d.storage, &error) == DF_OK);
  char path[128];
  snprintf(path, sizeof path, "%s/data.mdb", d.path);
  unlink(path);
  snprintf(path, sizeof path, "%s/lock.mdb", d.path);
  unlink(path);
  snprintf(path, sizeof path, "%s/datafriend.owner", d.path);
  unlink(path);
  CHECK(!rmdir(d.path));
}

static void wake(void *ctx, double when) {
  *(double *)ctx = when;
}
static const char counter[] = "#include \"genesis.h\"\n"
                              "#include \"step.h\"\n"
                              "static int n; static Genesis *self;\n"
                              "static int (*callback)(void) = step;\n"
                              "void init(Genesis *app, DatafriendDatabase *data) { self = app; n = 10; }\n"
                              "void frame(const GenesisFrame *f) {\n"
                              "  n += callback();\n"
                              "  *(int *)f->targets[0].surface = n;\n"
                              "  genesis_request_frame_at(self, f->time + 2);\n"
                              "  genesis_request_frame_at(self, f->time + 5);\n"
                              "}\n";

static void write_step(Database program, const char *header) {
  GenesisFile files[] = {{"main.c", counter}, {"step.h", header}};
  CHECK(genesis_write_program(program.db, files, 2));
}

static void run(Genesis *app, GenesisReload expected, int value) {
  int result = -1;
  GenesisTarget target = {.surface = &result};
  GenesisFrame frame = {.targets = &target, .target_count = 1, .time = 1};
  GenesisReload status = genesis_frame(app, &frame);
  if (status != expected || result != value)
    fprintf(stderr, "frame %d, status %d\n", result, status);
  CHECK(status == expected && result == value);
}

static void lifecycle(void) {
  Database code = database(), a = database(), b = database();
  write_step(code, "static int step(void) { return 1; }\n");
  CHECK(!genesis_open((GenesisConfig){.program = code.db, .data = code.db}));
  double next = -1;
  Genesis *first = genesis_open((GenesisConfig){code.db, a.db, wake, &next});
  CHECK(first && next == 0);
  Genesis *second = genesis_open((GenesisConfig){.program = code.db, .data = b.db});
  CHECK(second);
  run(first, GENESIS_UNCHANGED, 11);
  CHECK(next == 3);
  run(first, GENESIS_UNCHANGED, 12);
  run(second, GENESIS_UNCHANGED, 11);
  write_step(code, "static int step(void) { return 5; }\n");
  CHECK(next == 0);
  run(first, GENESIS_RELOADED, 17);
  CHECK(genesis_reload(second) == GENESIS_RELOADED);
  run(second, GENESIS_UNCHANGED, 16);
  CHECK(genesis_reload(first) == GENESIS_UNCHANGED);
  write_step(code, "static int step(void) { return ; + ; }\n");
  run(first, GENESIS_COMPILE_ERROR, 22);
  CHECK(!genesis_restart(first));
  run(first, GENESIS_UNCHANGED, 27);
  write_step(code,
             "static int more(void) { return 7; }\nstatic int step(void) { return more(); }\n");
  run(first, GENESIS_RELOADED, 34);
  write_step(code,
             "static int more(void) { return 8; }\nstatic int step(void) { return more(); }\n");
  run(first, GENESIS_RELOADED, 42);
  write_step(code, "static int step(void) { return 3; }\n");
  run(first, GENESIS_RESTART_REQUIRED, 50);
  CHECK(genesis_restart(first));
  run(first, GENESIS_UNCHANGED, 13);
  genesis_close(first);
  write_step(code, "static int step(void) { return 2; }\n");
  run(second, GENESIS_RELOADED, 18);
  genesis_close(second);
  finish(a);
  finish(b);
  finish(code);
}

static char *read_source(const char *path) {
  FILE *fp = fopen(path, "r");
  CHECK(fp && fseek(fp, 0, SEEK_END) == 0);
  long n = ftell(fp);
  CHECK(n > 0);
  rewind(fp);
  char *s = malloc((size_t)n + 1);
  CHECK(s && fread(s, 1, n, fp) == (size_t)n);
  s[n] = 0;
  fclose(fp);
  return s;
}

static void rejection(void) {
  Database code = database(), data = database();
  const char *start = "#include \"genesis.h\"\n"
                      "static int value;\n"
                      "static int seed(void) { return 7; }\n"
                      "void init(Genesis *app, DatafriendDatabase *db) { value = seed(); }\n"
                      "void frame(const GenesisFrame *f) { *(int *)f->targets[0].surface = value; }\n";
  GenesisFile file = {"main.c", start};
  CHECK(genesis_write_program(code.db, &file, 1));
  Genesis *app = genesis_open((GenesisConfig){.program = code.db, .data = data.db});
  CHECK(app);
  GenesisFile duplicate[] = {file, file};
  CHECK(!genesis_write_program(code.db, duplicate, 2));
  CHECK(genesis_reload(app) == GENESIS_UNCHANGED);
  const char *bad[] = {
      "void init(void *db) {} void frame(void *f) {}\n",
      "typedef struct Genesis Genesis; typedef struct GenesisFrame GenesisFrame;\n"
      "void init(Genesis *app, Genesis *db) {} void frame(GenesisFrame *f) {}\n",
      "#include \"unavailable.h\"\n", "#include \"genesis.h\"\nvoid init(Genesis *app, DatafriendDatabase *db) {}\n",
      "#include \"genesis.h\"\nvoid init(int x) {} void frame(const GenesisFrame *f) {}\n",
      "#include \"genesis.h\"\nextern void missing(void); void init(Genesis *app, DatafriendDatabase *db) {} "
      "void frame(const GenesisFrame *f) { missing(); }\n"};
  for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
    file.raw_source = bad[i];
    CHECK(genesis_write_program(code.db, &file, 1));
    run(app, GENESIS_COMPILE_ERROR, 7);
  }
  char *changed = strdup(start);
  CHECK(changed);
  *strchr(changed, '7') = '9';
  file.raw_source = changed;
  CHECK(genesis_write_program(code.db, &file, 1));
  free(changed);
  run(app, GENESIS_RESTART_REQUIRED, 7);
  CHECK(genesis_restart(app));
  run(app, GENESIS_UNCHANGED, 9);
  genesis_close(app);
  finish(code);
  finish(data);
}

// The writer is executing when the reader's watch fires. Only the reader
// should request an immediate frame. Both instances share one data database.
static void callback_identity(void) {
  Database reader = database(), writer = database(), data = database();
  GenesisFile observe = {
      "main.c",
      "#include \"genesis.h\"\n"
      "static DatafriendDatabase *db;\n"
      "static DatafriendWatch *watch;\n"
      "static void changed(void *context, DatafriendView *view) { genesis_request_frame(context); }\n"
      "void init(Genesis *app, DatafriendDatabase *data) {\n"
      "  db = data; unsigned field = 1000;\n"
      "  watch = datafriend_watch_entity(db, 1, &field, 1, (DatafriendClosure){changed, app});\n"
      "}\n"
      "void frame(const GenesisFrame *f) { *(int *)f->targets[0].surface = watch != NULL; }\n"
      "void shutdown(void) { datafriend_watch_remove(db, &watch); }\n"};
  GenesisFile change = {
      "main.c",
      "#include \"genesis.h\"\n"
      "static Genesis *self;\n"
      "static DatafriendDatabase *db;\n"
      "void init(Genesis *app, DatafriendDatabase *data) { self = app; db = data; }\n"
      "void frame(const GenesisFrame *f) {\n"
      "  DatafriendEdit edit = {0};\n"
      "  datafriend_set(&edit, 1, 1000, datafriend_int(42));\n"
      "  *(int *)f->targets[0].surface = datafriend_edit_apply(db, &edit) == DF_OK;\n"
      "  datafriend_edit_free(&edit);\n"
      "  genesis_request_frame_at(self, 7);\n"
      "}\n"};
  CHECK(genesis_write_program(reader.db, &observe, 1));
  CHECK(genesis_write_program(writer.db, &change, 1));
  DatafriendEdit edit = {0};
  DatafriendAttribute count = {1000, df_integer_value, df_persistent, df_local};
  CHECK(datafriend_ensure_attribute(&edit, data.db, count) && datafriend_edit_apply(data.db, &edit) == DF_OK);
  datafriend_edit_free(&edit);
  double a = -1, b = -1;
  Genesis *subscriber = genesis_open((GenesisConfig){reader.db, data.db, wake, &a});
  Genesis *publisher = genesis_open((GenesisConfig){writer.db, data.db, wake, &b});
  CHECK(subscriber && publisher && a == 0 && b == 0);
  run(subscriber, GENESIS_UNCHANGED, 1);
  a = b = -1;
  run(publisher, GENESIS_UNCHANGED, 1);
  CHECK(a == 0 && b == 7);

  CHECK(genesis_restart(subscriber) && datafriend_database_watch_count(data.db) == 1);
  run(subscriber, GENESIS_UNCHANGED, 1);
  a = -1;
  CHECK(datafriend_set(&edit, 1, 1000, datafriend_int(43)));
  CHECK(datafriend_edit_apply_async(data.db, &edit, (DatafriendFailure){0}) == DF_OK && a == -1);
  CHECK(!datafriend_database_drain(data.db) && a == 0 && b == 7);
  genesis_close(subscriber);
  CHECK(datafriend_database_watch_count(data.db) == 0);
  genesis_close(publisher);
  finish(reader);
  finish(writer);
  finish(data);
}

static void nested(void) {
  Database code = database(), data = database(), child = database(), model = database();
  char *parent = read_source(TEST_DIR "/parent.c");
  char *target = read_source(TEST_DIR "/target.h");
  char *counter = read_source(TEST_DIR "/child.c");
  GenesisFile files[] = {{"main.c", parent}, {"target.h", target}};
  CHECK(genesis_write_program(code.db, files, 2));
  double deadline = -1;
  Genesis *app = genesis_open((GenesisConfig){code.db, data.db, wake, &deadline});
  CHECK(app);
  Target out = {child.db, model.db, counter, -1, GENESIS_COMPILE_ERROR};
  GenesisEvent batch[] = {
      {.type = GENESIS_POINTER_DOWN}, {.type = GENESIS_POINTER_UP}, {.type = GENESIS_POINTER_DOWN}};
  GenesisTarget output = {.surface = &out};
  GenesisFrame frame = {.targets = &output, .target_count = 1, .time = 10,
                        .events = batch, .event_count = 3};
  CHECK(genesis_frame(app, &frame) == GENESIS_UNCHANGED);
  CHECK(out.value == 2 && out.result == GENESIS_UNCHANGED && deadline == 0);
  frame.event_count = 0;
  CHECK(genesis_frame(app, &frame) == GENESIS_UNCHANGED && deadline == 17);
  frame.event_count = 3;
  char *increment = strstr(counter, "count += 1");
  CHECK(increment);
  increment[9] = '3';
  CHECK(genesis_write_program(child.db, &(GenesisFile){"main.c", counter}, 1));
  CHECK(deadline == 0); // The child woke its parent outside either frame.
  CHECK(genesis_frame(app, &frame) == GENESIS_UNCHANGED);
  CHECK(out.value == 8 && out.result == GENESIS_RELOADED);
  CHECK(genesis_restart(app));
  frame.event_count = 0;
  out.value = -1;
  CHECK(genesis_frame(app, &frame) == GENESIS_UNCHANGED);
  CHECK(out.value == 8 && out.result == GENESIS_UNCHANGED);
  genesis_close(app);
  // Close the databases, then run the child independently from its saved sources.
  reopen(&child);
  reopen(&model);
  Genesis *standalone = genesis_open((GenesisConfig){.program = child.db, .data = model.db});
  CHECK(standalone);
  run(standalone, GENESIS_UNCHANGED, 8);
  genesis_close(standalone);
  free(parent);
  free(target);
  free(counter);
  finish(code);
  finish(data);
  finish(child);
  finish(model);
}

// Install once, then hand ownership of the child databases to the parent.
static void installed_counter(void) {
  Database code = database(), data = database(), child = database();
  char *parent = read_source(TEST_DIR "/../examples/parent.c");
  char *counter = read_source(TEST_DIR "/child.c");
  GenesisFile application = {.name = "main.c", .raw_source = parent};
  GenesisFile file = {.name = "main.c", .raw_source = counter};
  CHECK(genesis_write_program(code.db, &application, 1));
  CHECK(genesis_write_program(child.db, &file, 1));
  free(parent);
  free(counter);

  enum { Counter = 1, StoragePath = 1 };
  DatafriendBuffer error = {0};
  CHECK(datafriend_database_open(child.storage, "data", &error));
  DatafriendAttribute path = {.id = StoragePath, .type = df_text_value,
                       .lifetime = df_persistent, .distribution = df_local};
  DatafriendEdit edit = {0};
  CHECK(datafriend_ensure_attribute(&edit, data.db, path));
  CHECK(datafriend_set(&edit, Counter, StoragePath, datafriend_string_z(child.path)));
  CHECK(datafriend_edit_apply(data.db, &edit) == DF_OK);
  datafriend_edit_free(&edit);
  CHECK(datafriend_storage_close(child.storage, &error) == DF_OK);
  child.storage = NULL;
  child.db = NULL;

  double deadline = -1;
  Genesis *app = genesis_open((GenesisConfig){code.db, data.db, wake, &deadline});
  CHECK(app && deadline == 0);
  int count = -1;
  GenesisEvent down = {.type = GENESIS_POINTER_DOWN};
  GenesisTarget target = {.surface = &count};
  GenesisFrame frame = {.targets = &target, .target_count = 1, .time = 7,
                        .events = &down, .event_count = 1};
  CHECK(genesis_frame(app, &frame) == GENESIS_UNCHANGED);
  CHECK(count == 1 && deadline == 18);
  CHECK(genesis_restart(app));
  run(app, GENESIS_UNCHANGED, 1);
  genesis_close(app);

  reopen(&child);
  DatafriendDatabase *model = datafriend_database_find(child.storage, "data", &error);
  CHECK(model);
  Genesis *standalone = genesis_open((GenesisConfig){.program = child.db, .data = model});
  CHECK(standalone);
  run(standalone, GENESIS_UNCHANGED, 1);
  genesis_close(standalone);
  finish(child);
  finish(code);
  finish(data);
}

#ifdef GENESIS_COLLABORATION
#include "genesis_collaboration.h"
#ifdef COLLABORATION_VERSIONS
#include "collaboration_versions.h"
#endif
#ifdef COLLABORATION_WATCH
#include "collaboration_watch.h"
#include <errno.h>
#include <poll.h>
static void genesis_test_signal(void *context) {
  int fd = *(int *)context;
  ssize_t n;
  do n = write(fd, "!", 1);
  while (n < 0 && errno == EINTR);
  CHECK(n == 1);
}
static void genesis_test_wait(int fd, CollaborationWatch *watch) {
  struct pollfd signal = {fd, POLLIN, 0};
  int n;
  do n = poll(&signal, 1, 4000);
  while (n < 0 && errno == EINTR);
  char byte;
  CHECK(n == 1 && read(fd, &byte, 1) == 1);
  CHECK(collaboration_watch_sync(watch, NULL) == COLLABORATION_OK);
}
#endif
static void genesis_test_collaboration(void) {
  Database code = database(), peer = database(), data = database();
  const char *one = "static int step(void) { return 1; }\n";
  const char *five = "static int step(void) { return 5; }\n";
  const char *seven = "static int step(void) { return 7; }\n";
  const char *invalid = "static int step(void) { return ; + ; }\n";
  Collaboration *main_doc = collaboration_create(code.db, "counter", 11, "g1", counter);
  Collaboration *step = collaboration_create(code.db, "step", 11, "g1", one);
  Collaboration *other = collaboration_create(code.db, "trial", 11, "g1", one);
  Collaboration *remote = collaboration_join(peer.db, "step", 12, code.db);
  CHECK(main_doc && step && other && remote);
  GenesisDocument files[] = {{"main.c", main_doc}, {"step.h", step}};
  CHECK(genesis_collaboration_bind(code.db, files, 2));
  double deadline = -1;
  Genesis *app = genesis_collaboration_open((GenesisConfig){code.db, data.db, wake, &deadline});
  CHECK(app && deadline == 0);
  run(app, GENESIS_UNCHANGED, 11);
  CHECK(deadline == 3);
  CHECK(collaboration_edit(other, &(FugueEdit){0, strlen(one), seven}, 1) == COLLABORATION_OK);
#ifdef COLLABORATION_VERSIONS
  CHECK(collaboration_versions_snapshot(step));
#endif
  CHECK(deadline == 3);
  CHECK(collaboration_edit(remote, &(FugueEdit){0, strlen(one), five}, 1) == COLLABORATION_OK);
  CHECK(collaboration_pull(step, peer.db) == COLLABORATION_OK && deadline == 0);
  run(app, GENESIS_RELOADED, 16);
  CHECK(deadline == 3);
#ifdef COLLABORATION_WATCH
  char dir[] = "/tmp/genesis-live-XXXXXX";
  CHECK(mkdtemp(dir));
  char path[128], temporary[128];
  snprintf(path, sizeof(path), "%s/step.h", dir);
  snprintf(temporary, sizeof(temporary), "%s/new.h", dir);
  CHECK(collaboration_files_checkout(step, path) == COLLABORATION_OK && deadline == 3);
  int signal[2];
  CHECK(!pipe(signal));
  CollaborationWatch *watch = collaboration_watch(step, path, genesis_test_signal, &signal[1]);
  CHECK(watch);
  genesis_test_wait(signal[0], watch);
  CHECK(deadline == 3);
  FILE *f = fopen(temporary, "wb");
  CHECK(f && fputs(seven, f) >= 0 && !fclose(f) && !rename(temporary, path));
  genesis_test_wait(signal[0], watch);
  CHECK(deadline == 0);
  collaboration_watch_stop(watch);
  close(signal[0]);
  close(signal[1]);
  CHECK(!unlink(path) && !rmdir(dir));
#else
  CHECK(collaboration_edit(step, &(FugueEdit){0, strlen(five), seven}, 1) == COLLABORATION_OK);
#endif
  run(app, GENESIS_RELOADED, 23);
  CHECK(collaboration_edit(step, &(FugueEdit){0, strlen(seven), invalid}, 1) == COLLABORATION_OK);
  run(app, GENESIS_COMPILE_ERROR, 30);
  CHECK(collaboration_edit(step, &(FugueEdit){0, strlen(invalid), one}, 1) == COLLABORATION_OK);
  run(app, GENESIS_RELOADED, 31);
  CHECK(collaboration_compact(step, "g2") == COLLABORATION_OK);
  run(app, GENESIS_UNCHANGED, 32);
  files[1].document = other;
  CHECK(genesis_collaboration_bind(code.db, files, 2));
  CHECK(deadline == 0);
  run(app, GENESIS_RELOADED, 39);
  CHECK(collaboration_edit(step, &(FugueEdit){0, strlen(one), five}, 1) == COLLABORATION_OK);
  CHECK(deadline == 3);
  genesis_close(app);
  collaboration_close(remote);
  collaboration_close(other);
  collaboration_close(step);
  collaboration_close(main_doc);
  finish(peer);
  finish(code);
  finish(data);
  puts("Genesis collaboration: peer, checkout, preserved state, failed compile, recovery and rebinding "
       "passed");
}
#endif

int main(void) {
#ifdef GENESIS_COLLABORATION
  genesis_test_collaboration();
#endif
#ifdef GENESIS_SOKOL
  extern void test_graphics(DatafriendDatabase *, DatafriendDatabase *);
  Database program = database(), data = database();
  test_graphics(program.db, data.db);
  finish(data);
  finish(program);
#endif
  lifecycle();
  rejection();
  callback_identity();
  nested();
  installed_counter();
  puts("Genesis runtime passed");
}
