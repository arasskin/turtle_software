#include "test_support.h"
#include "../../littlebear/tests/cache_driver.h"
typedef struct {
  lb_test_cache *server;
  uint64_t epoch, revision;
  bool absent;
  uint8_t name[16];
} exchange;
static bytes handle(exchange *x, unsigned op, bytes payload, bool writable, bool reject) {
  lb_buffer out = {0};
  bool ok = lb_test_handle(x->server, op, lb_name(x->name), writable, x->epoch, x->revision,
                           payload, &out);
  if (!ok) {
    require(reject, "server request");
    lb_buffer_free(&out);
    return (bytes){0};
  }
  return packet(out);
}
static bytes send_request(exchange *x, unsigned op, bytes payload, bool writable, bool reject) {
  bytes b = handle(x, op, payload, writable, reject);
  if (!b.data && reject)
    return b;
  lb_reader r = {b, false};
  unsigned status = lb_read_u8(&r);
  x->epoch = lb_read_u64(&r);
  x->revision = lb_read_u64(&r);
  require(!r.failed, "reply header");
  if (!op)
    x->absent = status == 3;
  require((status != 0 && !(op == 0 && status == 3)) == reject, "server status");
  return r.data;
}
static bytes send_op(exchange *x, unsigned op, bytes b) {
  return send_request(x, op, b, true, false);
}
static bytes sync_op(df_store *db, unsigned op, bytes b) {
  lb_buffer w = request(14);
  lb_u8(&w, op);
  lb_blob(&w, b);
  return call(db, &w);
}
static bytes begin_op(df_store *db, unsigned op) { return sync_op(db, op, (bytes){0}); }
static notifications apply(df_store *db, bytes b, bool reject) {
  lb_buffer w = request(15);
  lb_blob(&w, b);
  bytes result = invoke(db, &w, reject);
  return reject ? (notifications){0} : changes(result);
}
static bytes delta_packet(df_store *db, uint64_t after) {
  df_buffer out = {0};
  int rc = df_delta(db, after, &out);
  if (rc == 2) {
    df_free(out.data);
    return (bytes){0};
  }
  require(!rc, "delta");
  return reply_data(out);
}
static notifications apply_delta(df_store *db, bytes b) {
  df_buffer out = {0};
  int rc = df_apply_delta(db, b.data, b.size, &out);
  if (rc == 2) {
    df_free(out.data);
    return (notifications){SIZE_MAX, 0};
  }
  require(!rc, "apply delta");
  return changes(reply_data(out));
}
static void reconcile(exchange *x, df_store *db, bool starts) {
  bytes b;
  if (starts) {
    lb_buffer out = {0};
    lb_namespace_entry *e = lb_test_cache_entry(x->server, lb_name(x->name));
    require(e && !e->writing, "server opening");
    lb_reply_header(&out, 0, x->server->epoch, e->revision);
    require(lb_exchange_begin(lb_index_source(&e->value), &out), "opening");
    lb_reader r = {packet(out), false};
    require(lb_read_u8(&r) == 0, "server opening failed");
    x->epoch = lb_read_u64(&r);
    x->revision = lb_read_u64(&r);
    b = sync_op(db, 5, r.data);
  } else
    b = sync_op(db, 1, send_op(x, 0, begin_op(db, 0)));
  for (unsigned i = 0; b.size != 4; i++) {
    require(i < 128, "round limit");
    b = sync_op(db, 1, send_op(x, 1, b));
  }
}
static void push(exchange *x, df_store *db) {
  allocation *mark = allocations;
  reconcile(x, db, false);
  for (;;) {
    bytes b = begin_op(db, 2);
    lb_reader r = {b, false};
    if (!lb_read_u32(&r) && !x->absent)
      break;
    send_op(x, 3, b);
    x->absent = false;
  }
  begin_op(db, 4);
  release_to(mark);
}
static bytes fetch(exchange *x, df_store *db, bool reject, bool *last) {
  bytes b = begin_op(db, 3);
  require(b.size, "keys");
  if (last)
    *last = b.data[0] != 0;
  return send_request(x, 2, lb_bytes_make(b.data + 1, b.size - 1), true, reject);
}
static notifications pull(exchange *x, df_store *db) {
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
static void namespace_sync(lb_test_cache *server) {
  exchange x = {.server = server};
  memset(x.name, 'z', sizeof(x.name));
  df_buffer err = {0};
  df_database *db = df_database_open(directory(), DF_BUFFERED, 1 << 26, &err);
  require(db, "database");
  df_store *left = df_namespace_open(db, "left", &err);
  df_store *middle = df_namespace_open(db, "middle", &err);
  df_store *right = df_namespace_open(db, "right", &err);
  df_store *peer = open_options(directory(), DF_BUFFERED, 1 << 26, "middle", true);
  require(left && middle && right, "namespace handles");
  edit_store(left, (fact[]){{0, DF_ATTR_TITLE, LIT("left")}}, 1, NULL, 0);
  edit_store(right, (fact[]){{0, DF_ATTR_TITLE, LIT("right")}}, 1, NULL, 0);
  require(!export_records(middle).n, "empty namespace leaked adjacent records");
  df_edit edit = {0};
  for (uint32_t i = 0; i < 1500; ++i)
    require(df_edit_set(&edit, i, DF_ATTR_TITLE, raw(LIT("shared"))), "middle fixture");
  require(df_edit_set(&edit, UINT32_MAX, DF_LOCAL - 1, raw(LIT("last"))) &&
              df_edit_set(&edit, 1, DF_LOCAL | 1, raw(LIT("private"))) &&
              df_edit_apply(middle, &edit) == DF_OK, "middle edit");
  df_edit_free(&edit);
  push(&x, middle);
  pull(&x, peer);
  require(converged(middle, peer) && export_records(peer).n == 1501, "prefixed push");
  require(same_records(export_op(middle, 6), export_op(peer, 6)), "entity export");
  edit_store(peer, (fact[]){{12, DF_ATTR_TITLE, LIT("new")}}, 1,
             (fact[]){{15, DF_ATTR_TITLE, LIT("shared")}}, 1);
  push(&x, peer);
  pull(&x, middle);
  require(converged(middle, peer), "prefixed pull");
  df_track(middle);
  df_track(peer);
  uint64_t baseline = df_revision(middle);
  edit_store(middle, (fact[]){{1, DF_ATTR_DONE, LIT("true")}}, 1, NULL, 0);
  bytes delta = delta_packet(middle, baseline);
  require(delta.data && !apply_delta(peer, delta).count && converged(middle, peer), "delta out");
  begin_op(middle, 4);
  baseline = df_revision(peer);
  edit_store(peer, (fact[]){{2, DF_ATTR_DONE, LIT("true")}}, 1, NULL, 0);
  delta = delta_packet(peer, baseline);
  require(delta.data && !apply_delta(middle, delta).count && converged(middle, peer), "delta in");
  begin_op(peer, 4);
  require(export_records(left).n == 1 && export_records(right).n == 1 &&
              df_revision(left) == 1 && df_revision(right) == 1, "neighbor changed");
  close_store(peer);
  require(df_database_close(db, &err) == DF_OK, "close namespaces");
}
#ifdef LB_MEMBER_IDS
static void declare_many(df_store *s, uint32_t a, unsigned type) {
  df_edit edit = {0};
  require(df_edit_set(&edit, a, DF_ATTRIBUTE_TYPE, df_int(type)) &&
          df_edit_set(&edit, a, DF_ATTRIBUTE_CARDINALITY, df_int(df_many)) &&
          df_edit_set(&edit, a, DF_ATTRIBUTE_DISTRIBUTION, df_int(df_published)) &&
          df_edit_apply(s, &edit) == DF_OK, "declare many");
  df_edit_free(&edit);
}
static void member_sync(lb_test_cache *server) {
  exchange x = {.server = server};
  memset(x.name, 'm', sizeof(x.name));
  char *path = directory();
  df_buffer err = {0};
  df_database *db = df_database_open(path, DF_BUFFERED, 1 << 26, &err);
  df_store *a = df_namespace_open(db, "source", &err);
  df_store *b = df_namespace_open(db, "receiver", &err);
  require(a && b, "member namespaces");
  const uint32_t ints = UINT32_MAX, refs = 81, entity = UINT32_MAX;
  declare_many(a, ints, df_integer_value);
  declare_many(a, refs, df_reference);
  declare_many(b, ints, df_integer_value);
  declare_many(b, refs, df_reference);
  df_owned_value v = df_union(df_int(INT64_MIN), df_int(INT64_MAX));
  for (int i = -128; i < 128; ++i) {
    df_owned_value next = df_add(df_borrow(&v), df_int(i));
    df_value_release(&v);
    v = next;
  }
  df_edit edit = {0};
  require(df_edit_set(&edit, entity, ints, df_borrow(&v)) &&
          df_edit_set(&edit, 0, refs, df_entity(0)) && df_edit_apply(a, &edit) == DF_OK,
          "publish endpoints");
  df_value_release(&v);
  push(&x, a);
  df_watch *all = df_watch_query(b, (df_query_spec){.all = true}, (df_closure){0});
  require(all && only(pull(&x, b), all->id), "multi-page member publication");
  df_value current;
  require(export_records(a).n == 2 && converged(a,b) &&
          df_store_get(b, entity, ints, &current) == DF_OK && df_value_count(current) == 258 &&
          df_contains(current, df_int(INT64_MIN)) && df_contains(current, df_int(INT64_MAX)),
          "full range reconstruction");
  df_track(a);
  uint64_t cursor = df_revision(a);
  v = df_remove(current, df_int(INT64_MAX));
  require(df_edit_set(&edit, entity, ints, df_borrow(&v)), "stage delete");
  df_test_commit_failure(a);
  require(df_edit_apply(a, &edit) == DF_ERROR && df_revision(a) == cursor && converged(a,b),
          "failed member commit published");
  require(df_edit_set(&edit, entity, ints, df_borrow(&v)) && df_edit_apply(a, &edit) == DF_OK,
          "remove endpoint");
  df_value_release(&v);
  bytes delta = delta_packet(a, cursor);
  lb_reader r = {delta, false};
  lb_read_u64(&r);
  require(lb_read_u32(&r) == 1 && lb_read_id(&r) == lb_pair(UINT64_MAX, UINT64_MAX) &&
          !lb_read_u8(&r) && lb_reader_end(&r), "one maximum-key delete");
  send_op(&x, 6, delta);
  require(only(apply_delta(b, delta), all->id) && converged(a,b), "apply one delete");
  cursor = df_revision(a);
  v = df_union(df_entity(0), df_entity(UINT32_MAX));
  require(df_edit_set(&edit, 0, refs, df_borrow(&v)) && df_edit_apply(a, &edit) == DF_OK,
          "extend reference singleton");
  df_value_release(&v);
  delta = delta_packet(a, cursor);
  require(delta.size == 42, "single reference add size");
  send_op(&x, 6, delta);
  uint8_t *bad = fixture_data(delta.size);
  memcpy(bad, delta.data, delta.size);
  bad[0] ^= 1;
  require(apply_delta(b, lb_bytes_make(bad, delta.size)).count == SIZE_MAX &&
          df_store_get(b, 0, refs, &current) == DF_OK && df_value_count(current) == 1,
          "mismatched member delta leaked");
  require(only(apply_delta(b, delta), all->id) && !apply_delta(b, delta).count &&
          converged(a,b), "idempotent member add");
  begin_op(a, 4);
  require(df_database_close(db, &err) == DF_OK, "close member database");
  db = df_database_open(path, DF_BUFFERED, 1 << 26, &err);
  a = df_namespace_find(db, "source", &err);
  b = df_namespace_find(db, "receiver", &err);
  require(a && b && converged(a,b) && df_store_get(a, entity, ints, &current) == DF_OK &&
          df_value_count(current) == 257 && !df_contains(current, df_int(INT64_MAX)),
          "reopen member records");
  require(df_edit_set(&edit, 0, refs, df_entity(0)) && df_edit_unset(&edit, entity, ints) &&
          df_edit_apply(a, &edit) == DF_OK, "remove members");
  push(&x, a);
  pull(&x, b);
  require(converged(a,b) && df_store_get(b, entity, ints, &current) == DF_ABSENT &&
          df_store_get(b, 0, refs, &current) == DF_OK && df_contains(current, df_entity(0)) &&
          df_value_count(current) == 1, "singleton and empty after pull");
  df_edit_free(&edit);
  require(df_database_close(db, &err) == DF_OK, "close reopened database");
}
#endif
int main(void) {
  char *cache = directory(), file[128];
  snprintf(file, sizeof(file), "%s/cache", cache);
  df_store *owner = open_store(directory()), *replica = open_store(directory());
  lb_test_cache server = {0};
  require(lb_test_cache_create(&server, file, 77, 1 << 26).code == lb_error_ok, "server create");
  exchange x = {.server = &server};
  memset(x.name, 'a', 16);
  df_watch *all = df_watch_query(replica, (df_query_spec){.all = true}, (df_closure){0});
  require(all, "watch");
  df_view *view_all = all->result;
  df_edit edit = {0};
  for (uint32_t i = 0; i < 4000; i++) {
    char title[32];
    snprintf(title, sizeof(title), "task%u", i);
    require(df_edit_set(&edit, i, DF_ATTR_TITLE, raw(str(title))) &&
                df_edit_set(&edit, i, DF_ATTR_DONE, raw(LIT("false"))),
            "fixture");
  }
  require(df_edit_set(&edit, UINT32_MAX, DF_ATTR_TITLE, raw(LIT("last"))) &&
              df_edit_apply(owner, &edit) == DF_OK,
          "initial batch");
  push(&x, owner);
  require(only(pull(&x, replica), all->id), "pull notification");
  require(converged(owner, replica) && df_view_size(view_all) == 8001, "initial convergence");
  require(!pull(&x, replica).count, "equal pull notified");
  /* Cases */
  edit_store(owner, (fact[]){{5, DF_ATTR_TITLE, LIT("changed")}, {7000, DF_ATTR_DONE, LIT("true")}},
             2, (fact[]){{3, DF_ATTR_TITLE, LIT("task3")}}, 1);
  push(&x, owner);
  pull(&x, replica);
  require(converged(owner, replica), "edit/delete convergence");
  // Stable snapshot survives local edits; a later exchange publishes the latest.
  reconcile(&x, owner, false);
  records before = export_records(owner);
  edit_store(owner, (fact[]){{5, DF_ATTR_TITLE, LIT("during exchange")}}, 1, NULL, 0);
  send_op(&x, 3, begin_op(owner, 2));
  begin_op(owner, 4);
  pull(&x, replica);
  require(same_records(export_records(replica), before), "snapshot changed during exchange");
  push(&x, owner);
  pull(&x, replica);
  // Pull must not overwrite a local transaction that happened during the exchange.
  reconcile(&x, replica, false);
  edit_store(replica, (fact[]){{0, DF_ATTR_TITLE, LIT("local concurrent edit")}}, 1, NULL, 0);
  apply(replica, fetch(&x, replica, false, NULL), true);
  begin_op(replica, 4);
  pull(&x, replica);
  require(converged(owner, replica), "retry convergence");
  exchange old = {.server = &server};
  memset(old.name, 'a', 16);
  reconcile(&old, replica, false);
  edit_store(owner, (fact[]){{4, DF_ATTR_DONE, LIT("true")}}, 1, NULL, 0);
  push(&x, owner);
  fetch(&old, replica, true, NULL);
  begin_op(replica, 4);
  // Authentication's write decision reaches storage before mutation.

  lb_buffer empty = {0};
  lb_u32(&empty, 0);
  send_request(&x, 3, lb_buffer_bytes(&empty), false, true);
  // Malformed entire batch is rejected before a valid earlier record is changed.
  lb_buffer bad = {0};
  lb_u32(&bad, 2);
  uint64_t key = export_records(owner).items[0].key;
  lb_write_id(&bad, scalar_id(key));
  lb_u8(&bad, 0);
  lb_write_id(&bad, scalar_id(key + 1));
  lb_u8(&bad, 1);
  lb_blob(&bad, LIT("bad"));
  send_request(&x, 3, lb_buffer_bytes(&bad), true, true);
  pull(&x, replica);
  require(converged(owner, replica), "malformed batch partially applied");
  // Namespace separation, empty-owner deletions, and uint32 endpoint IDs.
  memset(x.name, 'b', 16);
  df_store *emptyOwner = open_store(directory());
  push(&x, emptyOwner);
  pull(&x, replica);
  require(!export_records(replica).n, "remote authoritative deletion");
  memset(x.name, 'a', 16);
  pull(&x, replica);
  require(converged(owner, replica), "namespace isolation");
  // Every truncation fails without importing anything.
  reconcile(&x, replica, false);
  bytes records_packet = fetch(&x, replica, false, NULL);
  for (size_t n = 0; n < records_packet.size; n++)
    apply(replica, lb_bytes_make(records_packet.data, n), true);
  begin_op(replica, 4);
  // Prepared async writes own their buffers, block conflicting namespace
  // exchanges, and can be cancelled before submission without changing facts.
  lb_buffer asyncBatch = {0};
  lb_u32(&asyncBatch, 1);
  lb_write_id(&asyncBatch, scalar_id(pair_key(9000, 1)));
  lb_u8(&asyncBatch, 1);
  lb_blob(&asyncBatch, physical_record(scalar_id(pair_key(9000, 1)), LIT("async")));
  lb_task task = {0};
  require(lb_test_task_prepare(&task, 3, lb_name(x.name), true, x.epoch, x.revision,
                               lb_bytes_make(asyncBatch.data, asyncBatch.size)),
          "task init");
  lb_test_task_step(&task, &server);
  require(task.pending.first.owner && task.pending.first.state == lb_phase_ready &&
              !(task.phase == lb_task_done),
          "async write did not suspend");
  bytes busy = handle(&x, 0, lb_bytes_make("", 1), true, false);
  require(busy.data[0] == 1, "concurrent request observed transferring namespace");
  lb_test_task_dispose(&task,
                       &server); // cancels a prepared request and releases the namespace guard
  pull(&x, replica);
  require(converged(owner, replica), "cancelled async write published");
  // A subscriber pins one file read, not its whole namespace. An owner can
  // publish another record while that read is outstanding; the old fetch then
  // returns a fresh opening instead of publishing its stale bytes.
  lb_buffer fetchOne = {0};
  lb_u32(&fetchOne, 1);
  lb_write_id(&fetchOne, scalar_id(export_records(owner).items[0].key));
  lb_task reading = {0};
  require(lb_test_task_prepare(&reading, 2, lb_name(x.name), false, x.epoch, x.revision,
                               lb_bytes_make(fetchOne.data, fetchOne.size)),
          "task init");
  lb_test_task_step(&reading, &server);
  require(reading.pending.first.owner && reading.pending.first.state == lb_phase_ready,
          "fetch did not suspend");
  lb_store_io_operation readIO = {0};
  require(lb_store_start_io(&reading.pending.first, &readIO).code == lb_error_ok,
          "start pinned read");
  ssize_t readBytes = pread(readIO.fd, readIO.buffer, readIO.length, readIO.offset);
  edit_store(owner, (fact[]){{9001, DF_ATTR_TITLE, LIT("owner continues during subscriber fetch")}},
             1, NULL, 0);
  push(&x, owner);
  lb_store_complete_io(&reading.pending.first, readBytes < 0 ? -errno : (int)readBytes);
  lb_test_task_step(&reading, &server);
  require((reading.phase == lb_task_done), "stale read did not finish");
  bytes restart = lb_buffer_bytes(&reading.reply);
  lb_reader restartReader = {restart, false};
  require(lb_read_u8(&restartReader) == 1, "stale read did not restart");
  lb_read_u64(&restartReader);
  lb_read_u64(&restartReader);
  require(restartReader.data.size >= 4 && !memcmp(restartReader.data.data, lb_recon_MAGIC, 4),
          "restart omitted new opening");
  lb_test_task_dispose(&reading, &server);
  pull(&x, replica);
  require(converged(owner, replica), "subscriber restart convergence");
  // Complete a write through short kernel-style completions, then read it.
  require(lb_test_task_prepare(&task, 3, lb_name(x.name), true, x.epoch, x.revision,
                               lb_bytes_make(asyncBatch.data, asyncBatch.size)),
          "task init");
  lb_test_task_step(&task, &server);
  while (!(task.phase == lb_task_done)) {
    lb_store_request *pending = &task.pending.first;
    require(pending != NULL, "missing pending request");
    while (pending->state == lb_phase_ready) {
      lb_store_io_operation operation = {0};
      require(lb_store_start_io(pending, &operation).code == lb_error_ok, "start async I/O");
      ssize_t n = pwrite(operation.fd, operation.buffer,
                         operation.length < 3 ? operation.length : 3, operation.offset);
      lb_store_complete_io(pending, n < 0 ? -errno : (int)n);
    }
    lb_test_task_step(&task, &server);
  }
  require(task.reply.data[0] == 0, "async completion failed");
  lb_test_task_dispose(&task, &server);
  push(&x, owner); // removes the test-only record before the large transfer
  // Transfer larger than a wire frame: pages must publish exactly once.
  char large[60000];
  memset(large, 'x', sizeof(large));
  for (uint32_t i = 10000; i < 10160; i++)
    require(df_edit_set(&edit, i, DF_ATTR_TITLE, raw(lb_bytes_make(large, sizeof(large)))),
            "large title");
  require(df_edit_apply(owner, &edit) == DF_OK, "large batch");
  push(&x, owner);
  require(only(pull(&x, replica), all->id), "paged import notification");
  require(converged(owner, replica), "large paged transfer");
  // Optimistic batches are paired with the same stable snapshot fingerprint.
  // Subscriber mismatch must leave durable data, indexes and live views intact.
  memset(x.name, 'c', 16);
  df_store *fast = open_options(directory(), DF_BUFFERED, 1 << 26, "default", true);
  df_store *follower = open_options(directory(), DF_BUFFERED, 1 << 26, "default", true);
  df_track(fast);
  push(&x, fast);
  pull(&x, follower);
  df_watch *watch = df_watch_query(follower, (df_query_spec){.all = true}, (df_closure){0});
  require(watch, "watch");
  df_view *view = watch->result;
  uint64_t baseline = df_revision(fast);
  edit_store(fast, (fact[]){{1, DF_LOCAL | 1, LIT("layout")}, {1, DF_TRANSIENT | 1, LIT("scroll")}},
             2, NULL, 0);
  require(df_revision(fast) == baseline && !export_records(fast).n, "private changes escaped");
  edit_store(fast,
             (fact[]){{1, DF_ATTR_TITLE, LIT("first")},
                      {2, DF_ATTR_DONE, LIT("false")},
                      {1, DF_LOCAL | 1, LIT("layout 2")},
                      {1, DF_TRANSIENT | 1, LIT("new scroll")}},
             4, NULL, 0);
  require(export_records(fast).n == 2, "mixed export includes private attributes");
  bytes delta = delta_packet(fast, baseline);
  require(delta.data, "missing optimistic batch");
  send_op(&x, 6, delta);
  begin_op(fast, 4);
  notifications published = apply_delta(follower, delta);
  require(only(published, watch->id) && df_view_size(view) == 2, "optimistic publication");
  require(!apply_delta(follower, delta).count, "duplicate delta notified");
  baseline = df_revision(fast);
  edit_store(fast, (fact[]){{1, DF_ATTR_TITLE, LIT("second")}}, 1,
             (fact[]){{2, DF_ATTR_DONE, LIT("false")}}, 1);
  delta = delta_packet(fast, baseline);
  edit_store(follower, (fact[]){{3, DF_ATTR_TITLE, LIT("extra")}}, 1, NULL, 0);
  records unchanged = export_records(follower);
  uint64_t rev = df_revision(follower);
  require(apply_delta(follower, delta).count == SIZE_MAX, "mismatch accepted");
  require(same_records(export_records(follower), unchanged) && df_revision(follower) == rev &&
              df_view_size(view) == 3,
          "mismatch partially published");
  send_op(&x, 6, delta);
  begin_op(fast, 4);
  pull(&x, follower);
  require(converged(follower, fast), "subscriber mismatch recovery");
  // Missed server record: applying only the new frame cannot repair the missing
  // prior fact, so continue reconciliation against the retained owner snapshot.
  lb_namespace ns = lb_name(x.name);
  require(lb_store_erase_record(&server.cache, ns, scalar_id(pair_key(1, DF_ATTR_TITLE))).code == lb_error_ok,
          "erase server record");
  baseline = df_revision(fast);
  edit_store(fast, (fact[]){{2, DF_ATTR_DONE, LIT("true")}}, 1, NULL, 0);
  delta = delta_packet(fast, baseline);
  bytes mismatch = handle(&x, 6, delta, true, false);
  lb_reader mr = {mismatch, false};
  require(lb_read_u8(&mr) == 1, "server fingerprint mismatch not detected");
  x.epoch = lb_read_u64(&mr);
  x.revision = lb_read_u64(&mr);
  bytes continuation = sync_op(fast, 1, mr.data);
  while (continuation.size != 4)
    continuation = sync_op(fast, 1, send_op(&x, 1, continuation));
  // An intervening local edit must not change that retained snapshot.
  records snapshot = export_records(fast);
  edit_store(fast, (fact[]){{4, DF_ATTR_TITLE, LIT("during fallback")}}, 1, NULL, 0);
  for (;;) {
    bytes batch = begin_op(fast, 2);
    lb_reader r = {batch, false};
    if (!lb_read_u32(&r))
      break;
    send_op(&x, 3, batch);
  }
  begin_op(fast, 4);
  pull(&x, follower);
  require(same_records(export_records(follower), snapshot), "optimistic fallback snapshot changed");
  bytes next = delta_packet(fast, baseline + 1);
  require(next.data, "pending edit lost");
  send_op(&x, 6, next);
  begin_op(fast, 4);
  pull(&x, follower);
  require(converged(fast, follower), "following delta mismatch");
  require(df_view_size(view) == export_records(fast).n, "private facts leaked during full sync");
  edit_store(follower,
             (fact[]){{1, DF_LOCAL | 1, LIT("my layout")}, {1, DF_TRANSIENT | 1, LIT("my scroll")}},
             2, NULL, 0);
  require(same_records(export_op(fast, 6), export_op(follower, 6)),
          "entity export includes private facts");
  lb_buffer private_delete = {0};
  lb_u64(&private_delete, 0);
  lb_u32(&private_delete, 1);
  lb_write_id(&private_delete, scalar_id(pair_key(1, DF_LOCAL | 1)));
  lb_u8(&private_delete, 0);
  df_buffer err = {0};
  require(df_apply_delta(follower, private_delete.data, private_delete.size, &err) == 1,
          "private delta key accepted");
  df_free(err.data);
  lb_buffer_free(&private_delete);
  // Bounded journal drops to ordinary reconciliation, never loses an edit.
  baseline = df_revision(fast);
  for (unsigned i = 100; i < 4300; ++i)
    require(df_edit_set(&edit, i, DF_ATTR_TITLE, raw(LIT("x"))), "churn");
  require(df_edit_apply(fast, &edit) == DF_OK, "churn batch");
  df_edit_free(&edit);
  require(!delta_packet(fast, baseline).data, "journal cap did not fall back");
  push(&x, fast);
  pull(&x, follower);
  require(converged(fast, follower), "journal overflow convergence");
  df_value local = {0};
  require(df_store_get(follower, 1, DF_LOCAL | 1, &local) == DF_OK && equal(wire_bytes(local), LIT("my layout")),
          "pull replaced replica layout");
  lb_buffer_free(&empty);
  lb_buffer_free(&bad);
  lb_buffer_free(&asyncBatch);
  lb_buffer_free(&fetchOne);
  namespace_sync(&server);
#ifdef LB_MEMBER_IDS
  member_sync(&server);
#endif
  lb_test_cache_destroy(&server);
  close_store(owner);
  close_store(replica);
  close_store(emptyOwner);
  close_store(fast);
  close_store(follower);
  cleanup();
  puts("PASS: AELMDB/Littlebear reconciliation, snapshots, versions, imports, notifications and "
       "namespaces");
}
