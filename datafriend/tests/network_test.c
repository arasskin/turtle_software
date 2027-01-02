#include "test_support.h"
#include "datafriend_spaces.h"
#include "../../littlebear/tests/cache_driver.h"
typedef struct {
  lb_test_cache *server;
  uint64_t epoch, revision;
  bool absent;
  uint8_t name[16];
} exchange;
static bytes handle(exchange *x, unsigned op, bytes payload, bool writable, bool reject) {
  LittlebearBuffer out = {0};
  bool ok = lb_test_handle(x->server, op, littlebear_name(x->name), writable, x->epoch, x->revision,
                           payload, &out);
  if (!ok) {
    REQUIRE(reject, "server request");
    littlebear_buffer_free(&out);
    return (bytes){0};
  }
  return packet(out);
}
static bytes send_request(exchange *x, unsigned op, bytes payload, bool writable, bool reject) {
  bytes b = handle(x, op, payload, writable, reject);
  if (!b.data && reject)
    return b;
  LittlebearReader r = {b, false};
  unsigned status = littlebear_read_u8(&r);
  x->epoch = littlebear_read_u64(&r);
  x->revision = littlebear_read_u64(&r);
  REQUIRE(!r.failed, "reply header");
  if (!op)
    x->absent = status == 3;
  REQUIRE((status != 0 && !(op == 0 && status == 3)) == reject, "server status");
  return r.data;
}
static bytes send_op(exchange *x, unsigned op, bytes b) {
  return send_request(x, op, b, true, false);
}
static bytes sync_op(DatafriendDatabase *db, unsigned op, bytes b) {
  LittlebearBuffer w = request(14);
  littlebear_u8(&w, op);
  littlebear_blob(&w, b);
  return call(db, &w);
}
static bytes begin_op(DatafriendDatabase *db, unsigned op) { return sync_op(db, op, (bytes){0}); }
static notifications apply(DatafriendDatabase *db, bytes b, bool reject) {
  LittlebearBuffer w = request(15);
  littlebear_blob(&w, b);
  bytes result = invoke(db, &w, reject);
  return reject ? (notifications){0} : changes(result);
}
static bytes delta_packet(DatafriendDatabase *db, uint64_t after) {
  DatafriendBuffer out = {0};
  int rc = datafriend_delta(db, after, &out);
  if (rc == 2) {
    datafriend_free(out.data);
    return (bytes){0};
  }
  REQUIRE(!rc, "delta");
  return reply_data(out);
}
static notifications apply_delta(DatafriendDatabase *db, bytes b) {
  DatafriendBuffer out = {0};
  int rc = datafriend_apply_delta(db, b.data, b.size, &out);
  if (rc == 2) {
    datafriend_free(out.data);
    return (notifications){SIZE_MAX, 0};
  }
  REQUIRE(!rc, "apply delta");
  return changes(reply_data(out));
}
static void reconcile(exchange *x, DatafriendDatabase *db, bool starts) {
  bytes b;
  if (starts) {
    LittlebearBuffer out = {0};
    LittlebearNamespaceEntry *e = lb_test_cache_entry(x->server, littlebear_name(x->name));
    REQUIRE(e && !e->writing, "server opening");
    littlebear_reply_header(&out, 0, x->server->epoch, e->revision);
    REQUIRE(littlebear_exchange_begin(littlebear_index_source(&e->value), &out), "opening");
    LittlebearReader r = {packet(out), false};
    REQUIRE(littlebear_read_u8(&r) == 0, "server opening failed");
    x->epoch = littlebear_read_u64(&r);
    x->revision = littlebear_read_u64(&r);
    b = sync_op(db, 5, r.data);
  } else
    b = sync_op(db, 1, send_op(x, 0, begin_op(db, 0)));
  for (unsigned i = 0; b.size != 4; i++) {
    REQUIRE(i < 128, "round limit");
    b = sync_op(db, 1, send_op(x, 1, b));
  }
}
static void push(exchange *x, DatafriendDatabase *db) {
  allocation *mark = allocations;
  reconcile(x, db, false);
  for (;;) {
    bytes b = begin_op(db, 2);
    LittlebearReader r = {b, false};
    if (!littlebear_read_u32(&r) && !x->absent)
      break;
    send_op(x, 3, b);
    x->absent = false;
  }
  begin_op(db, 4);
  release_to(mark);
}
static bytes fetch(exchange *x, DatafriendDatabase *db, bool reject, bool *last) {
  bytes b = begin_op(db, 3);
  REQUIRE(b.size, "keys");
  if (last)
    *last = b.data[0] != 0;
  return send_request(x, 2, littlebear_bytes_make(b.data + 1, b.size - 1), true, reject);
}
static notifications pull(exchange *x, DatafriendDatabase *db) {
  allocation *mark = allocations;
  reconcile(x, db, true);
  bool last = false;
  notifications result = {0};
  while (!last)
    result = apply(db, fetch(x, db, false, &last), false);
  begin_op(db, 4);
  release_to(mark);
  return result;
}
// An owner can withdraw a previously published key via full reconciliation,
// while a pull with that same local policy must never request the old value.
static void withdrawal(lb_test_cache *server) {
  exchange x = {.server = server};
  memset(x.name, 'w', sizeof(x.name));
  DatafriendBuffer error = {0};
  DatafriendOptions options = {directory(), "source", DF_BUFFERED, 1 << 26};
  DatafriendDatabase *db = datafriend_database_open_scoped(&options, &error);
  REQUIRE(db, "open owner");
  DatafriendEdit edit = {0};
  DatafriendAttribute attr = {.id = 2000, .type = df_integer_value, .distribution = df_published};
  uint32_t row = datafriend_ensure_attribute(&edit, db, attr);
  REQUIRE(row && datafriend_set(&edit, 1, attr.id, datafriend_int(12)) &&
          datafriend_edit_apply(db, &edit) == DF_OK, "publish");
  push(&x, db);
  REQUIRE(datafriend_set(&edit, row, DF_ATTRIBUTE_DISTRIBUTION, datafriend_int(df_local)) &&
          datafriend_set(&edit, 1, attr.id, datafriend_int(34)) &&
          datafriend_edit_apply(db, &edit) == DF_OK, "make private");
  datafriend_edit_free(&edit);
  reconcile(&x, db, true);
  LittlebearBuffer request_pull = request(14);
  littlebear_u8(&request_pull, 3);
  littlebear_blob(&request_pull, (bytes){0});
  invoke(db, &request_pull, true);
  begin_op(db, 4);
  push(&x, db);
  reconcile(&x, db, true);
  bytes keys = begin_op(db, 3);
  REQUIRE(keys.size == 5 && keys.data[0] && !memcmp(keys.data + 1, (uint8_t[4]){0}, 4), "remote key survived");
  begin_op(db, 4);
  DatafriendValue value;
  int64_t n;
  REQUIRE(datafriend_get(db, 1, attr.id, &value) == DF_OK &&
          datafriend_value_int(value, &n) == DF_OK && n == 34, "private value changed");
  close_namespace(db);
}
static void namespace_sync(lb_test_cache *server) {
  exchange x = {.server = server};
  memset(x.name, 'z', sizeof(x.name));
  DatafriendBuffer err = {0};
  DatafriendStorage *db = datafriend_storage_open_wire(directory(), DF_BUFFERED, 1 << 26, &err);
  REQUIRE(db, "database");
  DatafriendDatabase *left = datafriend_database_open(db, "left", &err);
  DatafriendDatabase *middle = datafriend_database_open(db, "middle", &err);
  DatafriendDatabase *right = datafriend_database_open(db, "right", &err);
  DatafriendDatabase *peer = open_options(directory(), DF_BUFFERED, 1 << 26, "middle", true);
  REQUIRE(left && middle && right, "namespace handles");
  edit_namespace(left, (fact[]){{0, DF_ATTR_TITLE, LIT("left")}}, 1, NULL, 0);
  edit_namespace(right, (fact[]){{0, DF_ATTR_TITLE, LIT("right")}}, 1, NULL, 0);
  REQUIRE(!export_records(middle).n, "empty namespace leaked adjacent records");
  DatafriendEdit edit = {0};
  for (uint32_t i = 0; i < 1500; ++i)
    REQUIRE(datafriend_set(&edit, i, DF_ATTR_TITLE, raw(LIT("shared"))), "middle fixture");
  REQUIRE(datafriend_set(&edit, UINT32_MAX, DF_LOCAL - 1, raw(LIT("last"))) &&
              datafriend_set(&edit, 1, DF_LOCAL | 1, raw(LIT("private"))) &&
              datafriend_edit_apply(middle, &edit) == DF_OK, "middle edit");
  datafriend_edit_free(&edit);
  push(&x, middle);
  pull(&x, peer);
  REQUIRE(converged(middle, peer) && export_records(peer).n == 1501, "prefixed push");
  REQUIRE(same_records(export_op(middle, 6), export_op(peer, 6)), "entity export");
  edit_namespace(peer, (fact[]){{12, DF_ATTR_TITLE, LIT("new")}}, 1,
             (fact[]){{15, DF_ATTR_TITLE, LIT("shared")}}, 1);
  push(&x, peer);
  pull(&x, middle);
  REQUIRE(converged(middle, peer), "prefixed pull");
  datafriend_track(middle);
  datafriend_track(peer);
  uint64_t baseline = datafriend_revision(middle);
  edit_namespace(middle, (fact[]){{1, DF_ATTR_DONE, LIT("true")}}, 1, NULL, 0);
  bytes delta = delta_packet(middle, baseline);
  REQUIRE(delta.data && !apply_delta(peer, delta).count && converged(middle, peer), "delta out");
  begin_op(middle, 4);
  baseline = datafriend_revision(peer);
  edit_namespace(peer, (fact[]){{2, DF_ATTR_DONE, LIT("true")}}, 1, NULL, 0);
  delta = delta_packet(peer, baseline);
  REQUIRE(delta.data && !apply_delta(middle, delta).count && converged(middle, peer), "delta in");
  begin_op(peer, 4);
  REQUIRE(export_records(left).n == 1 && export_records(right).n == 1 &&
              datafriend_revision(left) == 1 && datafriend_revision(right) == 1, "neighbor changed");
  close_namespace(peer);
  REQUIRE(datafriend_storage_close(db, &err) == DF_OK, "close namespaces");
}
#ifdef LB_MEMBER_IDS
static void declare_many(DatafriendDatabase *s, uint32_t a, unsigned type) {
  DatafriendEdit edit = {0};
  REQUIRE(datafriend_set(&edit, a, DF_ATTRIBUTE_TYPE, datafriend_int(type)) &&
          datafriend_set(&edit, a, DF_ATTRIBUTE_CARDINALITY, datafriend_int(df_many)) &&
          datafriend_set(&edit, a, DF_ATTRIBUTE_DISTRIBUTION, datafriend_int(df_published)) &&
          datafriend_edit_apply(s, &edit) == DF_OK, "declare many");
  datafriend_edit_free(&edit);
}
static void member_sync(lb_test_cache *server) {
  exchange x = {.server = server};
  memset(x.name, 'm', sizeof(x.name));
  char *path = directory();
  DatafriendBuffer err = {0};
  DatafriendStorage *db = datafriend_storage_open_wire(path, DF_BUFFERED, 1 << 26, &err);
  DatafriendDatabase *a = datafriend_database_open(db, "source", &err);
  DatafriendDatabase *b = datafriend_database_open(db, "receiver", &err);
  REQUIRE(a && b, "member namespaces");
  const uint32_t ints = UINT32_MAX, refs = 81, entity = UINT32_MAX;
  declare_many(a, ints, df_integer_value);
  declare_many(a, refs, df_reference);
  declare_many(b, ints, df_integer_value);
  declare_many(b, refs, df_reference);
  DatafriendOwnedValue v = datafriend_union(datafriend_int(INT64_MIN), datafriend_int(INT64_MAX));
  for (int i = -128; i < 128; ++i) {
    DatafriendOwnedValue next = datafriend_add(datafriend_borrow(&v), datafriend_int(i));
    datafriend_value_release(&v);
    v = next;
  }
  DatafriendEdit edit = {0};
  REQUIRE(datafriend_set(&edit, entity, ints, datafriend_borrow(&v)) &&
          datafriend_set(&edit, 0, refs, datafriend_entity(0)) && datafriend_edit_apply(a, &edit) == DF_OK,
          "publish endpoints");
  datafriend_value_release(&v);
  push(&x, a);
  DatafriendWatch *all = datafriend_watch_query(b, (DatafriendQuerySpec){.all = true}, (DatafriendClosure){0});
  REQUIRE(all && only(pull(&x, b), all->id), "multi-page member publication");
  DatafriendValue current;
  REQUIRE(export_records(a).n == 2 && converged(a,b) &&
          datafriend_get(b, entity, ints, &current) == DF_OK && datafriend_value_count(current) == 258 &&
          datafriend_contains(current, datafriend_int(INT64_MIN)) && datafriend_contains(current, datafriend_int(INT64_MAX)),
          "full range reconstruction");
  datafriend_track(a);
  uint64_t cursor = datafriend_revision(a);
  v = datafriend_remove(current, datafriend_int(INT64_MAX));
  REQUIRE(datafriend_set(&edit, entity, ints, datafriend_borrow(&v)), "stage delete");
  datafriend_test_commit_failure(a);
  REQUIRE(datafriend_edit_apply(a, &edit) == DF_ERROR && datafriend_revision(a) == cursor && converged(a,b),
          "failed member commit published");
  REQUIRE(datafriend_set(&edit, entity, ints, datafriend_borrow(&v)) && datafriend_edit_apply(a, &edit) == DF_OK,
          "remove endpoint");
  datafriend_value_release(&v);
  bytes delta = delta_packet(a, cursor);
  LittlebearReader r = {delta, false};
  littlebear_read_u64(&r);
  REQUIRE(littlebear_read_u32(&r) == 1 && littlebear_read_id(&r) == littlebear_pair(UINT64_MAX, UINT64_MAX) &&
          !littlebear_read_u8(&r) && littlebear_reader_end(&r), "one maximum-key delete");
  send_op(&x, 6, delta);
  REQUIRE(only(apply_delta(b, delta), all->id) && converged(a,b), "apply one delete");
  cursor = datafriend_revision(a);
  v = datafriend_union(datafriend_entity(0), datafriend_entity(UINT32_MAX));
  REQUIRE(datafriend_set(&edit, 0, refs, datafriend_borrow(&v)) && datafriend_edit_apply(a, &edit) == DF_OK,
          "extend reference singleton");
  datafriend_value_release(&v);
  delta = delta_packet(a, cursor);
  REQUIRE(delta.size == 42, "single reference add size");
  send_op(&x, 6, delta);
  uint8_t *bad = fixture_data(delta.size);
  memcpy(bad, delta.data, delta.size);
  bad[0] ^= 1;
  REQUIRE(apply_delta(b, littlebear_bytes_make(bad, delta.size)).count == SIZE_MAX &&
          datafriend_get(b, 0, refs, &current) == DF_OK && datafriend_value_count(current) == 1,
          "mismatched member delta leaked");
  REQUIRE(only(apply_delta(b, delta), all->id) && !apply_delta(b, delta).count &&
          converged(a,b), "idempotent member add");
  begin_op(a, 4);
  REQUIRE(datafriend_storage_close(db, &err) == DF_OK, "close member database");
  db = datafriend_storage_open_wire(path, DF_BUFFERED, 1 << 26, &err);
  a = datafriend_database_find(db, "source", &err);
  b = datafriend_database_find(db, "receiver", &err);
  REQUIRE(a && b && converged(a,b) && datafriend_get(a, entity, ints, &current) == DF_OK &&
          datafriend_value_count(current) == 257 && !datafriend_contains(current, datafriend_int(INT64_MAX)),
          "reopen member records");
  REQUIRE(datafriend_set(&edit, 0, refs, datafriend_entity(0)) && datafriend_unset(&edit, entity, ints) &&
          datafriend_edit_apply(a, &edit) == DF_OK, "remove members");
  push(&x, a);
  pull(&x, b);
  REQUIRE(converged(a,b) && datafriend_get(b, entity, ints, &current) == DF_ABSENT &&
          datafriend_get(b, 0, refs, &current) == DF_OK && datafriend_contains(current, datafriend_entity(0)) &&
          datafriend_value_count(current) == 1, "singleton and empty after pull");
  datafriend_edit_free(&edit);
  REQUIRE(datafriend_storage_close(db, &err) == DF_OK, "close reopened database");
}
#endif
int main(void) {
  char *cache = directory(), file[128];
  snprintf(file, sizeof(file), "%s/cache", cache);
  DatafriendDatabase *owner = open_namespace(directory()), *replica = open_namespace(directory());
  lb_test_cache server = {0};
  REQUIRE(lb_test_cache_create(&server, file, 77, 1 << 26).code == lb_error_ok, "server create");
  exchange x = {.server = &server};
  memset(x.name, 'a', 16);
  DatafriendWatch *all = datafriend_watch_query(replica, (DatafriendQuerySpec){.all = true}, (DatafriendClosure){0});
  REQUIRE(all, "watch");
  DatafriendView *view_all = all->result;
  DatafriendEdit edit = {0};
  for (uint32_t i = 0; i < 4000; i++) {
    char title[32];
    snprintf(title, sizeof(title), "task%u", i);
    REQUIRE(datafriend_set(&edit, i, DF_ATTR_TITLE, raw(str(title))) &&
                datafriend_set(&edit, i, DF_ATTR_DONE, raw(LIT("false"))),
            "fixture");
  }
  REQUIRE(datafriend_set(&edit, UINT32_MAX, DF_ATTR_TITLE, raw(LIT("last"))) &&
              datafriend_edit_apply(owner, &edit) == DF_OK,
          "initial batch");
  push(&x, owner);
  REQUIRE(only(pull(&x, replica), all->id), "pull notification");
  REQUIRE(converged(owner, replica) && datafriend_view_size(view_all) == 8001, "initial convergence");
  REQUIRE(!pull(&x, replica).count, "equal pull notified");
  /* Cases */
  edit_namespace(owner, (fact[]){{5, DF_ATTR_TITLE, LIT("changed")}, {7000, DF_ATTR_DONE, LIT("true")}},
             2, (fact[]){{3, DF_ATTR_TITLE, LIT("task3")}}, 1);
  push(&x, owner);
  pull(&x, replica);
  REQUIRE(converged(owner, replica), "edit/delete convergence");
  // Stable snapshot survives local edits; a later exchange publishes the latest.
  reconcile(&x, owner, false);
  records before = export_records(owner);
  edit_namespace(owner, (fact[]){{5, DF_ATTR_TITLE, LIT("during exchange")}}, 1, NULL, 0);
  send_op(&x, 3, begin_op(owner, 2));
  begin_op(owner, 4);
  pull(&x, replica);
  REQUIRE(same_records(export_records(replica), before), "snapshot changed during exchange");
  push(&x, owner);
  pull(&x, replica);
  // Pull must not overwrite a local transaction that happened during the exchange.
  reconcile(&x, replica, false);
  edit_namespace(replica, (fact[]){{0, DF_ATTR_TITLE, LIT("local concurrent edit")}}, 1, NULL, 0);
  apply(replica, fetch(&x, replica, false, NULL), true);
  begin_op(replica, 4);
  pull(&x, replica);
  REQUIRE(converged(owner, replica), "retry convergence");
  exchange old = {.server = &server};
  memset(old.name, 'a', 16);
  reconcile(&old, replica, false);
  edit_namespace(owner, (fact[]){{4, DF_ATTR_DONE, LIT("true")}}, 1, NULL, 0);
  push(&x, owner);
  fetch(&old, replica, true, NULL);
  begin_op(replica, 4);
  // Authentication's write decision reaches storage before mutation.

  LittlebearBuffer empty = {0};
  littlebear_u32(&empty, 0);
  send_request(&x, 3, littlebear_buffer_bytes(&empty), false, true);
  // Malformed entire batch is rejected before a valid earlier record is changed.
  LittlebearBuffer bad = {0};
  littlebear_u32(&bad, 2);
  uint64_t key = export_records(owner).items[0].key;
  littlebear_write_id(&bad, scalar_id(key));
  littlebear_u8(&bad, 0);
  littlebear_write_id(&bad, scalar_id(key + 1));
  littlebear_u8(&bad, 1);
  littlebear_blob(&bad, LIT("bad"));
  send_request(&x, 3, littlebear_buffer_bytes(&bad), true, true);
  pull(&x, replica);
  REQUIRE(converged(owner, replica), "malformed batch partially applied");
  // Namespace separation, empty-owner deletions, and uint32 endpoint IDs.
  memset(x.name, 'b', 16);
  DatafriendDatabase *emptyOwner = open_namespace(directory());
  push(&x, emptyOwner);
  pull(&x, replica);
  REQUIRE(!export_records(replica).n, "remote authoritative deletion");
  memset(x.name, 'a', 16);
  pull(&x, replica);
  REQUIRE(converged(owner, replica), "namespace isolation");
  // Every truncation fails without importing anything.
  reconcile(&x, replica, false);
  bytes records_packet = fetch(&x, replica, false, NULL);
  for (size_t n = 0; n < records_packet.size; n++)
    apply(replica, littlebear_bytes_make(records_packet.data, n), true);
  begin_op(replica, 4);
  // Prepared async writes own their buffers, block conflicting namespace
  // exchanges, and can be cancelled before submission without changing facts.
  LittlebearBuffer asyncBatch = {0};
  littlebear_u32(&asyncBatch, 1);
  littlebear_write_id(&asyncBatch, scalar_id(pair_key(9000, 1)));
  littlebear_u8(&asyncBatch, 1);
  littlebear_blob(&asyncBatch, physical_record(scalar_id(pair_key(9000, 1)), LIT("async")));
  LittlebearTask task = {0};
  REQUIRE(lb_test_task_prepare(&task, 3, littlebear_name(x.name), true, x.epoch, x.revision,
                               littlebear_bytes_make(asyncBatch.data, asyncBatch.size)),
          "task init");
  lb_test_task_step(&task, &server);
  REQUIRE(task.pending.first.owner && task.pending.first.state == lb_phase_ready &&
              !(task.phase == lb_task_done),
          "async write did not suspend");
  bytes busy = handle(&x, 0, littlebear_bytes_make("", 1), true, false);
  REQUIRE(busy.data[0] == 1, "concurrent request observed transferring namespace");
  lb_test_task_dispose(&task,
                       &server); // cancels a prepared request and releases the namespace guard
  pull(&x, replica);
  REQUIRE(converged(owner, replica), "cancelled async write published");
  // A subscriber pins one file read, not its whole namespace. An owner can
  // publish another record while that read is outstanding; the old fetch then
  // returns a fresh opening instead of publishing its stale bytes.
  LittlebearBuffer fetchOne = {0};
  littlebear_u32(&fetchOne, 1);
  littlebear_write_id(&fetchOne, scalar_id(export_records(owner).items[0].key));
  LittlebearTask reading = {0};
  REQUIRE(lb_test_task_prepare(&reading, 2, littlebear_name(x.name), false, x.epoch, x.revision,
                               littlebear_bytes_make(fetchOne.data, fetchOne.size)),
          "task init");
  lb_test_task_step(&reading, &server);
  REQUIRE(reading.pending.first.owner && reading.pending.first.state == lb_phase_ready,
          "fetch did not suspend");
  LittlebearStoreIoOperation readIO = {0};
  REQUIRE(littlebear_store_start_io(&reading.pending.first, &readIO).code == lb_error_ok,
          "start pinned read");
  ssize_t readBytes = pread(readIO.fd, readIO.buffer, readIO.length, readIO.offset);
  edit_namespace(owner, (fact[]){{9001, DF_ATTR_TITLE, LIT("owner continues during subscriber fetch")}},
             1, NULL, 0);
  push(&x, owner);
  littlebear_store_complete_io(&reading.pending.first, readBytes < 0 ? -errno : (int)readBytes);
  lb_test_task_step(&reading, &server);
  REQUIRE((reading.phase == lb_task_done), "stale read did not finish");
  bytes restart = littlebear_buffer_bytes(&reading.reply);
  LittlebearReader restartReader = {restart, false};
  REQUIRE(littlebear_read_u8(&restartReader) == 1, "stale read did not restart");
  littlebear_read_u64(&restartReader);
  littlebear_read_u64(&restartReader);
  REQUIRE(restartReader.data.size >= 4 && !memcmp(restartReader.data.data, lb_recon_MAGIC, 4),
          "restart omitted new opening");
  lb_test_task_dispose(&reading, &server);
  pull(&x, replica);
  REQUIRE(converged(owner, replica), "subscriber restart convergence");
  // Complete a write through short kernel-style completions, then read it.
  REQUIRE(lb_test_task_prepare(&task, 3, littlebear_name(x.name), true, x.epoch, x.revision,
                               littlebear_bytes_make(asyncBatch.data, asyncBatch.size)),
          "task init");
  lb_test_task_step(&task, &server);
  while (!(task.phase == lb_task_done)) {
    LittlebearStoreRequest *pending = &task.pending.first;
    REQUIRE(pending != NULL, "missing pending request");
    while (pending->state == lb_phase_ready) {
      LittlebearStoreIoOperation operation = {0};
      REQUIRE(littlebear_store_start_io(pending, &operation).code == lb_error_ok, "start async I/O");
      ssize_t n = pwrite(operation.fd, operation.buffer,
                         operation.length < 3 ? operation.length : 3, operation.offset);
      littlebear_store_complete_io(pending, n < 0 ? -errno : (int)n);
    }
    lb_test_task_step(&task, &server);
  }
  REQUIRE(task.reply.data[0] == 0, "async completion failed");
  lb_test_task_dispose(&task, &server);
  push(&x, owner); // removes the test-only record before the large transfer
  // Transfer larger than a wire frame: pages must publish exactly once.
  char large[60000];
  memset(large, 'x', sizeof(large));
  for (uint32_t i = 10000; i < 10160; i++)
    REQUIRE(datafriend_set(&edit, i, DF_ATTR_TITLE, raw(littlebear_bytes_make(large, sizeof(large)))),
            "large title");
  REQUIRE(datafriend_edit_apply(owner, &edit) == DF_OK, "large batch");
  push(&x, owner);
  REQUIRE(only(pull(&x, replica), all->id), "paged import notification");
  REQUIRE(converged(owner, replica), "large paged transfer");
  // Optimistic batches are paired with the same stable snapshot fingerprint.
  // Subscriber mismatch must leave durable data, indexes and live views intact.
  memset(x.name, 'c', 16);
  DatafriendDatabase *fast = open_options(directory(), DF_BUFFERED, 1 << 26, "default", true);
  DatafriendDatabase *follower = open_options(directory(), DF_BUFFERED, 1 << 26, "default", true);
  datafriend_track(fast);
  push(&x, fast);
  pull(&x, follower);
  DatafriendWatch *watch = datafriend_watch_query(follower, (DatafriendQuerySpec){.all = true}, (DatafriendClosure){0});
  REQUIRE(watch, "watch");
  DatafriendView *view = watch->result;
  uint64_t baseline = datafriend_revision(fast);
  edit_namespace(fast, (fact[]){{1, DF_LOCAL | 1, LIT("layout")}, {1, DF_TRANSIENT | 1, LIT("scroll")}},
             2, NULL, 0);
  REQUIRE(datafriend_revision(fast) == baseline && !export_records(fast).n, "private changes escaped");
  edit_namespace(fast,
             (fact[]){{1, DF_ATTR_TITLE, LIT("first")},
                      {2, DF_ATTR_DONE, LIT("false")},
                      {1, DF_LOCAL | 1, LIT("layout 2")},
                      {1, DF_TRANSIENT | 1, LIT("new scroll")}},
             4, NULL, 0);
  REQUIRE(export_records(fast).n == 2, "mixed export includes private attributes");
  bytes delta = delta_packet(fast, baseline);
  REQUIRE(delta.data, "missing optimistic batch");
  send_op(&x, 6, delta);
  begin_op(fast, 4);
  notifications published = apply_delta(follower, delta);
  REQUIRE(only(published, watch->id) && datafriend_view_size(view) == 2, "optimistic publication");
  REQUIRE(!apply_delta(follower, delta).count, "duplicate delta notified");
  baseline = datafriend_revision(fast);
  edit_namespace(fast, (fact[]){{1, DF_ATTR_TITLE, LIT("second")}}, 1,
             (fact[]){{2, DF_ATTR_DONE, LIT("false")}}, 1);
  delta = delta_packet(fast, baseline);
  edit_namespace(follower, (fact[]){{3, DF_ATTR_TITLE, LIT("extra")}}, 1, NULL, 0);
  records unchanged = export_records(follower);
  uint64_t rev = datafriend_revision(follower);
  REQUIRE(apply_delta(follower, delta).count == SIZE_MAX, "mismatch accepted");
  REQUIRE(same_records(export_records(follower), unchanged) && datafriend_revision(follower) == rev &&
              datafriend_view_size(view) == 3,
          "mismatch partially published");
  send_op(&x, 6, delta);
  begin_op(fast, 4);
  pull(&x, follower);
  REQUIRE(converged(follower, fast), "subscriber mismatch recovery");
  // Missed server record: applying only the new frame cannot repair the missing
  // prior fact, so continue reconciliation against the retained owner snapshot.
  LittlebearNamespace ns = littlebear_name(x.name);
  REQUIRE(littlebear_store_erase_record(&server.cache, ns, scalar_id(pair_key(1, DF_ATTR_TITLE))).code == lb_error_ok,
          "erase server record");
  baseline = datafriend_revision(fast);
  edit_namespace(fast, (fact[]){{2, DF_ATTR_DONE, LIT("true")}}, 1, NULL, 0);
  delta = delta_packet(fast, baseline);
  bytes mismatch = handle(&x, 6, delta, true, false);
  LittlebearReader mr = {mismatch, false};
  REQUIRE(littlebear_read_u8(&mr) == 1, "server fingerprint mismatch not detected");
  x.epoch = littlebear_read_u64(&mr);
  x.revision = littlebear_read_u64(&mr);
  bytes continuation = sync_op(fast, 1, mr.data);
  while (continuation.size != 4)
    continuation = sync_op(fast, 1, send_op(&x, 1, continuation));
  // An intervening local edit must not change that retained snapshot.
  records snapshot = export_records(fast);
  edit_namespace(fast, (fact[]){{4, DF_ATTR_TITLE, LIT("during fallback")}}, 1, NULL, 0);
  for (;;) {
    bytes batch = begin_op(fast, 2);
    LittlebearReader r = {batch, false};
    if (!littlebear_read_u32(&r))
      break;
    send_op(&x, 3, batch);
  }
  begin_op(fast, 4);
  pull(&x, follower);
  REQUIRE(same_records(export_records(follower), snapshot), "optimistic fallback snapshot changed");
  bytes next = delta_packet(fast, baseline + 1);
  REQUIRE(next.data, "pending edit lost");
  send_op(&x, 6, next);
  begin_op(fast, 4);
  pull(&x, follower);
  REQUIRE(converged(fast, follower), "following delta mismatch");
  REQUIRE(datafriend_view_size(view) == export_records(fast).n, "private facts leaked during full sync");
  edit_namespace(follower,
             (fact[]){{1, DF_LOCAL | 1, LIT("my layout")}, {1, DF_TRANSIENT | 1, LIT("my scroll")}},
             2, NULL, 0);
  REQUIRE(same_records(export_op(fast, 6), export_op(follower, 6)),
          "entity export includes private facts");
  LittlebearBuffer private_delete = {0};
  littlebear_u64(&private_delete, 0);
  littlebear_u32(&private_delete, 1);
  littlebear_write_id(&private_delete, scalar_id(pair_key(1, DF_LOCAL | 1)));
  littlebear_u8(&private_delete, 0);
  DatafriendBuffer err = {0};
  REQUIRE(datafriend_apply_delta(follower, private_delete.data, private_delete.size, &err) == 1,
          "private delta key accepted");
  datafriend_free(err.data);
  littlebear_buffer_free(&private_delete);
  // Bounded journal drops to ordinary reconciliation, never loses an edit.
  baseline = datafriend_revision(fast);
  for (unsigned i = 100; i < 4300; ++i)
    REQUIRE(datafriend_set(&edit, i, DF_ATTR_TITLE, raw(LIT("x"))), "churn");
  REQUIRE(datafriend_edit_apply(fast, &edit) == DF_OK, "churn batch");
  datafriend_edit_free(&edit);
  REQUIRE(!delta_packet(fast, baseline).data, "journal cap did not fall back");
  push(&x, fast);
  pull(&x, follower);
  REQUIRE(converged(fast, follower), "journal overflow convergence");
  DatafriendValue local = {0};
  REQUIRE(datafriend_get(follower, 1, DF_LOCAL | 1, &local) == DF_OK && equal(wire_bytes(local), LIT("my layout")),
          "pull replaced replica layout");
  littlebear_buffer_free(&empty);
  littlebear_buffer_free(&bad);
  littlebear_buffer_free(&asyncBatch);
  littlebear_buffer_free(&fetchOne);
  namespace_sync(&server);
  withdrawal(&server);
#ifdef LB_MEMBER_IDS
  member_sync(&server);
#endif
  lb_test_cache_destroy(&server);
  close_namespace(owner);
  close_namespace(replica);
  close_namespace(emptyOwner);
  close_namespace(fast);
  close_namespace(follower);
  cleanup();
  puts("PASS: AELMDB/Littlebear reconciliation, snapshots, versions, imports, notifications and "
       "namespaces");
}
