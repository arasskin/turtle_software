#ifndef DF_TEST_SUPPORT_H
#define DF_TEST_SUPPORT_H
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include "attributes.h"
#include "../../littlebear_codec.h"
#include "../../datafriend_borrow.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>
#define COUNT(x) (sizeof(x) / sizeof((x)[0]))
#define REQUIRE(ok, msg)                                                                           \
  do {                                                                                             \
    if (!(ok)) {                                                                                   \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, msg);                                     \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)

/* Binary fixture data lives through a scenario. A mark can scope temporary
 * replies to a single iteration of a randomized test or transport poll. */
typedef struct allocation {
  struct allocation *previous;
  void *ptr;
} allocation;
static allocation *allocations;
static inline void *keep(void *p) {
  allocation *a = malloc(sizeof(*a));
  REQUIRE(a, "allocation");
  *a = (allocation){allocations, p};
  allocations = a;
  return p;
}
static inline void *fixture_data(size_t n) {
  void *p = calloc(n ? n : 1, 1);
  REQUIRE(p, "fixture data");
  return keep(p);
}
static inline void release_to(allocation *mark) {
  while (allocations != mark) {
    allocation *a = allocations;
    allocations = a->previous;
    free(a->ptr);
    free(a);
  }
}
static char dirs[16][64];
static size_t dir_count;
static inline char *directory(void) {
  REQUIRE(dir_count < COUNT(dirs), "directory count");
  char *path = dirs[dir_count++];
  strcpy(path, "/tmp/datafriend-test-XXXXXX");
  REQUIRE(mkdtemp(path), "mkdtemp");
  return path;
}
static inline void cleanup(void) {
  release_to(NULL);
  while (dir_count) {
    char *path = dirs[--dir_count];
    DIR *d = opendir(path);
    REQUIRE(d, "opendir");
    struct dirent *item;
    while ((item = readdir(d))) {
      if (!strcmp(item->d_name, ".") || !strcmp(item->d_name, ".."))
        continue;
      char file[512];
      snprintf(file, sizeof(file), "%s/%s", path, item->d_name);
      REQUIRE(!unlink(file), "unlink fixture");
    }
    closedir(d);
    REQUIRE(!rmdir(path), "rmdir fixture");
  }
}
typedef LittlebearBytes bytes;
#define LIT(s) littlebear_bytes_make((s), sizeof(s) - 1)
static inline bytes str(const char *s) { return littlebear_bytes_make(s, strlen(s)); }
static inline bool equal(bytes a, bytes b) {
  return a.size == b.size && (!a.size || !memcmp(a.data, b.data, a.size));
}
static inline bytes packet(LittlebearBuffer b) {
  REQUIRE(!b.failed, "packet allocation");
  keep(b.data);
  return littlebear_buffer_bytes(&b);
}
static inline bytes reply_data(DatafriendBuffer b) {
  keep(b.data);
  return littlebear_bytes_make(b.data, b.size);
}
static inline DatafriendValue raw(bytes b) { return datafriend_encoded(b.data, b.size); }
static inline uint64_t pair_key(uint32_t e, uint32_t a) { return (uint64_t)e << 32 | a; }
static inline DatafriendDatabase *open_options(const char *path, DatafriendDurability mode, size_t size,
                                     const char *name, bool scoped) {
  DatafriendOptions opts = {path, name, mode, size};
  DatafriendBuffer error = {0};
  DatafriendDatabase *s = scoped ? datafriend_database_open_wire(&opts, &error) : datafriend_database_open_standalone(&opts, &error);
  if (!s)
    fprintf(stderr, "%.*s\n", (int)error.size, error.data);
  datafriend_free(error.data);
  REQUIRE(s, "open");
  return s;
}
static inline DatafriendDatabase *open_namespace(const char *path) {
  return open_options(path, DF_BUFFERED, 1 << 26, "default", false);
}
static inline void close_namespace(DatafriendDatabase *s) {
  DatafriendBuffer error = {0};
  DatafriendStatus rc = datafriend_database_close(s, &error);
  datafriend_free(error.data);
  REQUIRE(rc == DF_OK, "close");
}
static inline bytes invoke(DatafriendDatabase *db, LittlebearBuffer *w, bool reject) {
  REQUIRE(!w->failed, "request allocation");
  DatafriendBuffer reply = {0};
  int rc = datafriend_call(db, w->data, w->size, &reply);
  littlebear_buffer_free(w);
  if (rc && !reject)
    fprintf(stderr, "%.*s\n", (int)reply.size, reply.data);
  REQUIRE((rc != 0) == reject, "request status");
  if (rc) {
    datafriend_free(reply.data);
    return (bytes){0};
  }
  return reply_data(reply);
}
static inline bytes call(DatafriendDatabase *db, LittlebearBuffer *w) { return invoke(db, w, false); }
static inline LittlebearBuffer request(unsigned op) {
  LittlebearBuffer w = {0};
  littlebear_u8(&w, 2);
  littlebear_u8(&w, op);
  return w;
}
typedef struct {
  size_t count;
  uint64_t first;
} notifications;
static inline notifications changes(bytes b) {
  LittlebearReader r = {b, false};
  notifications result = {littlebear_read_u32(&r), 0};
  for (size_t i = 0; i < result.count; i++) {
    uint64_t id = littlebear_read_u64(&r);
    if (!i)
      result.first = id;
  }
  REQUIRE(littlebear_reader_end(&r), "changes packet");
  return result;
}
static inline bool only(notifications n, uint64_t id) { return n.count == 1 && n.first == id; }
typedef struct {
  uint64_t key;
  bytes value;
  bool deleted;
} record;
typedef struct {
  record *items;
  size_t n;
} records;
static inline int by_key(const void *a, const void *b) {
  uint64_t x = ((const record *)a)->key, y = ((const record *)b)->key;
  return (x > y) - (x < y);
}
static inline records export_op(DatafriendDatabase *db, unsigned op) {
  LittlebearBuffer w = request(op);
  LittlebearReader r = {call(db, &w), false};
  size_t n = littlebear_read_u32(&r);
  records out = {fixture_data(n * sizeof(record)), n};
  for (size_t i = 0; i < n; i++) {
    out.items[i].key = littlebear_read_u64(&r);
    out.items[i].value = littlebear_read_blob(&r);
  }
  REQUIRE(littlebear_reader_end(&r), "export packet");
  qsort(out.items, n, sizeof(record), by_key);
  return out;
}
static inline records export_records(DatafriendDatabase *db) { return export_op(db, 12); }
static inline bool same_records(records a, records b) {
  if (a.n != b.n)
    return false;
  for (size_t i = 0; i < a.n; i++)
    if (a.items[i].key != b.items[i].key || !equal(a.items[i].value, b.items[i].value))
      return false;
  return true;
}
static inline bool converged(DatafriendDatabase *a, DatafriendDatabase *b) {
  allocation *mark = allocations;
  records left = export_records(a), right = export_records(b);
  bool ok = same_records(left, right);
  release_to(mark);
  return ok;
}
static inline notifications import_records(DatafriendDatabase *db, records rec, unsigned op, bool reject) {
  LittlebearBuffer w = request(op);
  littlebear_u32(&w, rec.n);
  for (size_t i = 0; i < rec.n; i++) {
    record x = rec.items[i];
    littlebear_u64(&w, x.key);
    littlebear_u8(&w, !x.deleted);
    if (!x.deleted)
      littlebear_blob(&w, x.value);
  }
  bytes result = invoke(db, &w, reject);
  return reject ? (notifications){0} : changes(result);
}
/* Physical scalar records use a zero member in the wide protocol. Logical
 * import/export fixtures below remain keyed by just entity and attribute. */
static inline LittlebearRecordId scalar_id(uint64_t key) {
#ifdef LB_MEMBER_IDS
  return littlebear_pair(key, 0);
#else
  return key;
#endif
}
static inline bytes physical_record(LittlebearRecordId id, bytes value) {
  LittlebearBuffer w = {0}, input = {0};
  littlebear_write_id(&input, id);
  littlebear_append(&input, value.data, value.size);
  littlebear_u64(&w, datafriend_hash_bytes(input.data, input.size));
  littlebear_buffer_free(&input);
  littlebear_append(&w, value.data, value.size);
  return packet(w);
}
static inline bytes fact_record(uint64_t key, bytes value) {
  LittlebearBuffer w = {0};
  littlebear_u64(&w, datafriend_hash_record(key, value.data, value.size));
  littlebear_append(&w, value.data, value.size);
  return packet(w);
}
static inline bytes entity_record(uint32_t id, records fields) {
  LittlebearBuffer w = {0};
  qsort(fields.items, fields.n, sizeof(record), by_key);
  littlebear_u8(&w, 2);
  littlebear_u32(&w, fields.n);
  for (size_t i = 0; i < fields.n; i++) {
    littlebear_u32(&w, fields.items[i].key);
    littlebear_blob(&w, fields.items[i].value);
  }
  return fact_record(id, packet(w));
}
typedef struct {
  uint32_t entity, attribute;
  bytes value;
} fact;
static inline void edit_namespace(DatafriendDatabase *db, const fact *add, size_t n, const fact *remove,
                              size_t m) {
  DatafriendEdit e = {0};
  for (size_t i = 0; i < m; i++)
    REQUIRE(datafriend_edit_retract(&e, remove[i].entity, remove[i].attribute, raw(remove[i].value)),
            "retract");
  for (size_t i = 0; i < n; i++)
    REQUIRE(datafriend_set(&e, add[i].entity, add[i].attribute, raw(add[i].value)), "set");
  REQUIRE(datafriend_edit_apply(db, &e) == DF_OK, "apply edit");
  datafriend_edit_free(&e);
}
static inline bytes wire_bytes(DatafriendValue v) {
  DatafriendSlice s = datafriend_borrow_encoded(v);
  return littlebear_bytes_make(s.data, s.size);
}
static inline bool has_value(DatafriendView *v, uint32_t e, uint32_t a, bytes expected) {
  DatafriendValue b;
  return datafriend_view_get(v, e, a, &b) == DF_OK && equal(wire_bytes(b), expected);
}
static inline bool absent(DatafriendView *v, uint32_t e, uint32_t a) {
  DatafriendValue b;
  return datafriend_view_get(v, e, a, &b) == DF_ABSENT;
}
#endif
