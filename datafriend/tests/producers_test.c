#include "test_support.h"

enum { Layout = 41, Appearance, Counter, Button, Position = 70, Label, Count };
static DatafriendValue get(DatafriendDatabase *s, uint32_t id, uint32_t a) {
  DatafriendValue v;
  DatafriendStatus result = datafriend_get(s, id, a, &v);
  REQUIRE(result == DF_OK || result == DF_ABSENT, "get");
  return v;
}
static DatafriendValue output(uint32_t id, uint32_t a) {
  return datafriend_int((int64_t)pair_key(id, a));
}
static void owner(DatafriendDatabase *s, uint32_t producer, uint32_t id, uint32_t a) {
  DatafriendValue key = output(id, a);
  REQUIRE(datafriend_contains(get(s, producer, DF_OUTPUTS), key), "forward ownership");
  DatafriendMatch m = {datafriend_var(0), DF_OUTPUTS, key, true};
  DatafriendView *v = datafriend_query_once(s, (DatafriendQuerySpec){&m, 1, false});
  DatafriendValue found;
  REQUIRE(v && datafriend_view_size(v) == 1 && datafriend_view_get(v, producer, DF_OUTPUTS, &found) == DF_OK &&
          datafriend_equal_values(found, key), "reverse ownership");
  datafriend_view_release(v);
}
static void release(DatafriendDatabase *s, DatafriendEdit *e, uint32_t id) {
  REQUIRE(datafriend_producer_apply(datafriend_producer_begin(s, e, id)), "empty execution");
}
static void emit(DatafriendDatabase *s, DatafriendEdit *e, uint32_t producer, int x) {
  DatafriendProducer p = datafriend_producer_begin(s, e, producer);
  REQUIRE(datafriend_producer_set(p, Button, Position, datafriend_int(x)) && datafriend_producer_apply(p), "emit");
}
static void check_publication(void *ctx, DatafriendView *v) {
  ++*(int *)ctx;
  DatafriendValue value, keys;
  DatafriendStatus a = datafriend_view_get(v, Button, Position, &value);
  DatafriendStatus b = datafriend_view_get(v, Layout, DF_OUTPUTS, &keys);
  REQUIRE(a == b && (a == DF_ABSENT || (a == DF_OK && datafriend_contains(keys, output(Button, Position)))),
          "partial publication");
}
static void produce(DatafriendDatabase *s, DatafriendEdit *e) {
  int calls = 0;
  DatafriendWatch *watch = datafriend_watch_query(s, (DatafriendQuerySpec){.all = true},
                                   (DatafriendClosure){check_publication, &calls});
  REQUIRE(watch && calls == 1, "initial callback");
  DatafriendProducer a = datafriend_producer_begin(s, e, Layout);
  DatafriendProducer b = datafriend_producer_begin(s, e, Appearance);
  DatafriendBorrowedValue keys;
  REQUIRE(datafriend_producer_pending_outputs(a, &keys) == DF_OK && datafriend_is_empty(keys), "open empty producer");
  char text[] = "Plus";
  REQUIRE(datafriend_producer_set(a, Button, Position, datafriend_int(10)) &&
          datafriend_producer_set(b, Button, Label, datafriend_string_z(text)), "interleaved outputs");
  REQUIRE(datafriend_producer_pending_outputs(a, &keys) == DF_OK &&
          datafriend_contains(keys, output(Button, Position)) && !datafriend_contains(keys, output(Button, Label)),
          "pending keys belong to one execution");
  text[0] = 'X';
  for (uint32_t i = 1; i <= 128; ++i)
    REQUIRE(datafriend_producer_set(a, i, 100, datafriend_int(i)), "grow pending edit");
  REQUIRE(datafriend_set(e, Counter, Count, datafriend_int(1)) &&
          datafriend_producer_set(a, Button, Position, datafriend_int(20)) &&
          datafriend_producer_apply(b) && datafriend_producer_apply(a), "complete");
  REQUIRE(datafriend_producer_pending_outputs(a, &keys) == DF_ERROR, "sealed handle has no pending keys");
  REQUIRE(calls == 1 && datafriend_is_empty(get(s, Layout, DF_OUTPUTS)) &&
          datafriend_is_empty(get(s, Button, Position)), "no commit from producer apply");
  REQUIRE(datafriend_edit_apply(s, e) == DF_OK && calls == 2, "single callback");
  REQUIRE(datafriend_producer_pending_outputs(a, &keys) == DF_ERROR, "stale handle rejected");
  REQUIRE(datafriend_equal_values(get(s, Button, Position), datafriend_int(20)) &&
          !strcmp(datafriend_text_z(s, Button, Label), "Plus"), "last write and copied string");
  REQUIRE(datafriend_value_count(get(s, Layout, DF_OUTPUTS)) == 129, "deduplicated set");
  owner(s, Layout, Button, Position);
  owner(s, Appearance, Button, Label);
  owner(s, Layout, 128, 100);
  REQUIRE(export_records(s).n == 131, "local ownership leaked into shared export");
  emit(s, e, Layout, 20);
  DatafriendEditTrace trace = {0};
  REQUIRE(datafriend_edit_apply_traced(s, e, &trace) == DF_OK && calls == 3 &&
          datafriend_value_count(get(s, Layout, DF_OUTPUTS)) == 1 &&
          datafriend_is_empty(get(s, 128, 100)), "omitted outputs removed");
  REQUIRE(!trace.truncated && trace.count == 129, "trace full ownership edit");
  for (unsigned i = 0; i < trace.count; ++i)
    REQUIRE(trace.writes[i].item == 0, "trace withdrawal source");
  emit(s, e, Layout, 20);
  REQUIRE(datafriend_edit_apply(s, e) == DF_OK && calls == 3, "unchanged execution");
  datafriend_watch_remove(s, &watch);
}
static void conflicts(DatafriendDatabase *s, DatafriendEdit *e) {
  REQUIRE(datafriend_set(e, Counter, Count, datafriend_int(99)), "ordinary write");
  emit(s, e, Appearance, 55);
  REQUIRE(datafriend_edit_apply(s, e) == DF_ERROR && datafriend_equal_values(get(s, Counter, Count), datafriend_int(1)) &&
          datafriend_equal_values(get(s, Button, Position), datafriend_int(20)), "no theft or partial commit");
  owner(s, Appearance, Button, Label);
  owner(s, Layout, Button, Position);
  emit(s, e, Layout, 1);
  emit(s, e, Counter, 2);
  REQUIRE(datafriend_edit_apply(s, e) == DF_ERROR, "two producers one output");
  emit(s, e, Layout, 1);
  release(s, e, Layout);
  REQUIRE(datafriend_edit_apply(s, e) == DF_ERROR, "duplicate execution");
  emit(s, e, Counter, 3);
  REQUIRE(datafriend_edit_delete(e, Counter) && datafriend_edit_apply(s, e) == DF_ERROR,
          "no stranded outputs after conflicting delete");
  emit(s, e, Counter, 3);
  release(s, e, Layout);
  REQUIRE(datafriend_edit_apply(s, e) == DF_OK, "transfer before withdrawal");
  owner(s, Counter, Button, Position);
  release(s, e, Counter);
  emit(s, e, Layout, 4);
  REQUIRE(datafriend_edit_apply(s, e) == DF_OK, "transfer after withdrawal");
  owner(s, Layout, Button, Position);
  REQUIRE(datafriend_equal_values(get(s, Counter, Count), datafriend_int(1)), "independent state preserved");
  release(s, e, Layout);
  datafriend_test_commit_failure(s);
  REQUIRE(datafriend_edit_apply(s, e) == DF_ERROR && datafriend_equal_values(get(s, Button, Position), datafriend_int(4)),
          "rollback withdrawals");
  owner(s, Layout, Button, Position);
  DatafriendEdit pending = {0};
  release(s, &pending, Layout);
  emit(s, e, Layout, 9);
  REQUIRE(datafriend_edit_apply(s, e) == DF_OK && datafriend_edit_apply(s, &pending) == DF_OK &&
          datafriend_is_empty(get(s, Button, Position)) && datafriend_is_empty(get(s, Layout, DF_OUTPUTS)),
          "resolve against committed namespace");
  datafriend_edit_free(&pending);
  REQUIRE(datafriend_edit_delete(e, Appearance) && datafriend_edit_apply(s, e) == DF_OK &&
          datafriend_is_empty(get(s, Button, Label)), "deleting producer releases outputs");
}
static void reserved(DatafriendDatabase *s, DatafriendEdit *e) {
  REQUIRE(datafriend_set(e, Layout, DF_OUTPUTS, datafriend_int(9)) && datafriend_edit_apply(s, e) == DF_ERROR,
          "direct ownership write");
  REQUIRE(datafriend_unset(e, Appearance, DF_OUTPUTS) && datafriend_edit_apply(s, e) == DF_ERROR,
          "direct ownership unset");
  REQUIRE(datafriend_set(e, DF_OUTPUTS, DF_ATTRIBUTE_DISTRIBUTION, datafriend_int(df_published)) &&
          datafriend_edit_apply(s, e) == DF_ERROR, "ownership schema is fixed");
  DatafriendProducer p = datafriend_producer_begin(s, e, Layout);
  REQUIRE(!datafriend_producer_set(p, 1, DF_OUTPUTS, datafriend_int(5)) && datafriend_edit_apply(s, e) == DF_ERROR,
          "recursive ownership");
  p = datafriend_producer_begin(s, e, Layout);
  REQUIRE(!datafriend_producer_set(p, 1, DF_ATTRIBUTE_TYPE, datafriend_int(2)) && datafriend_edit_apply(s, e) == DF_ERROR,
          "reserved attribute");
  p = datafriend_producer_begin(s, e, Layout);
  REQUIRE(datafriend_producer_set(p, Button, Position, datafriend_int(5)) && datafriend_edit_apply(s, e) == DF_ERROR,
          "unsealed producer rejected");
  DatafriendProducer stale = datafriend_producer_begin(s, e, Layout);
  datafriend_edit_clear(e);
  p = datafriend_producer_begin(s, e, Layout);
  REQUIRE(!datafriend_producer_apply(stale) && datafriend_producer_apply(p) && !datafriend_producer_apply(p),
          "expired handles");
  datafriend_edit_clear(e);
  REQUIRE(datafriend_is_empty(get(s, Button, Position)), "discard pending execution");
}
static void failures(DatafriendDatabase *s, DatafriendEdit *e) {
  bool applied = false;
  for (int n = 0; !applied && n < 256; ++n) {
    datafriend_edit_free(e);
    datafriend_test_allocation_failure(n);
    DatafriendProducer p = datafriend_producer_begin(s, e, Layout);
    bool prepared = datafriend_producer_set(p, Button, Position, datafriend_int(9)) &&
                    datafriend_producer_set(p, Button, Label, datafriend_string_z("test")) &&
                    datafriend_producer_apply(p);
    applied = datafriend_edit_apply(s, e) == DF_OK;
    datafriend_test_allocation_failure(-1);
    REQUIRE(!applied || prepared, "no partial producer on allocation failure");
    if (!applied)
      REQUIRE(datafriend_is_empty(get(s, Layout, DF_OUTPUTS)) && datafriend_is_empty(get(s, Button, Position)) &&
              datafriend_is_empty(get(s, Button, Label)), "no leaked ownership");
  }
  REQUIRE(applied, "allocation recovery");
  owner(s, Layout, Button, Label);
  release(s, e, Layout);
  REQUIRE(datafriend_edit_apply(s, e) == DF_OK, "release after recovery");
}
static void sets(DatafriendDatabase *s, DatafriendEdit *e) {
  enum { Tags = 99 };
  REQUIRE(datafriend_set(e, Tags, DF_ATTRIBUTE_TYPE, datafriend_int(df_integer_value)) &&
          datafriend_set(e, Tags, DF_ATTRIBUTE_CARDINALITY, datafriend_int(df_many)) &&
          datafriend_edit_apply(s, e) == DF_OK, "many schema");
  DatafriendProducer p = datafriend_producer_begin(s, e, Layout);
  DatafriendValue keys;
  REQUIRE(datafriend_producer_set(p, Button, Position, datafriend_int(1)) &&
          datafriend_producer_set(p, Button, Label, datafriend_string_z("test")) &&
          datafriend_producer_pending_outputs(p, &keys) == DF_OK, "pending tree");
  REQUIRE(datafriend_producer_set(p, Button, Tags, keys) &&
          datafriend_producer_set(p, Button, Position, datafriend_empty()) &&
          datafriend_producer_apply(p) && datafriend_edit_apply(s, e) == DF_OK, "emit borrowed pending keys");
  DatafriendValue saved = get(s, Button, Tags);
  REQUIRE(datafriend_value_count(saved) == 2 && datafriend_contains(saved, output(Button, Position)) &&
          datafriend_contains(saved, output(Button, Label)), "write retained the earlier snapshot");
  release(s, e, Layout);
  REQUIRE(datafriend_edit_apply(s, e) == DF_OK, "release snapshot");
  DatafriendOwnedValue ab = datafriend_add(datafriend_int(1), datafriend_int(2));
  DatafriendOwnedValue abc = datafriend_add(datafriend_borrow(&ab), datafriend_int(3));
  p = datafriend_producer_begin(s, e, Layout);
  REQUIRE(datafriend_producer_set(p, Button, Tags, datafriend_borrow(&ab)) && datafriend_producer_apply(p) &&
          datafriend_edit_apply(s, e) == DF_OK, "produce whole set");
  owner(s, Layout, Button, Tags);
  REQUIRE(datafriend_set(e, Button, Tags, datafriend_borrow(&abc)) && datafriend_set(e, Counter, Count, datafriend_int(42)) &&
          datafriend_edit_apply(s, e) == DF_ERROR && datafriend_equal_values(get(s, Button, Tags), datafriend_borrow(&ab)) &&
          datafriend_equal_values(get(s, Counter, Count), datafriend_int(1)), "outside addition rejected atomically");
  REQUIRE(datafriend_unset(e, Button, Tags) && datafriend_edit_apply(s, e) == DF_ERROR, "outside removal");
  p = datafriend_producer_begin(s, e, Layout);
  REQUIRE(datafriend_producer_set(p, Button, Tags, datafriend_int(1)) && datafriend_producer_apply(p) &&
          datafriend_set(e, Button, Tags, datafriend_borrow(&abc)) && datafriend_edit_apply(s, e) == DF_ERROR,
          "mixed writes in one edit");
  p = datafriend_producer_begin(s, e, Layout);
  REQUIRE(datafriend_producer_set(p, Button, Tags, datafriend_int(1)) && datafriend_producer_apply(p) &&
          datafriend_edit_apply(s, e) == DF_OK && datafriend_equal_values(get(s, Button, Tags), datafriend_int(1)),
          "producer can remove one member by replacing its set");
  REQUIRE(datafriend_set(e, Button, Tags, datafriend_borrow(&abc)) && datafriend_edit_apply(s, e) == DF_ERROR,
          "one remaining member is still a set");
  release(s, e, Layout);
  REQUIRE(datafriend_edit_apply(s, e) == DF_OK && datafriend_is_empty(get(s, Button, Tags)), "withdraw set");
  REQUIRE(datafriend_set(e, Button, Tags, datafriend_borrow(&abc)) && datafriend_edit_apply(s, e) == DF_OK,
          "ordinary set after release");
  p = datafriend_producer_begin(s, e, Layout);
  REQUIRE(datafriend_producer_set(p, Button, Tags, datafriend_borrow(&ab)) && datafriend_producer_apply(p) &&
          datafriend_edit_apply(s, e) == DF_ERROR && datafriend_equal_values(get(s, Button, Tags), datafriend_borrow(&abc)),
          "cannot take over an ordinary set");
  datafriend_value_release(&abc);
  datafriend_value_release(&ab);
}
static void endpoints(DatafriendDatabase *s, DatafriendEdit *e) {
  DatafriendProducer p = datafriend_producer_begin(s, e, 0);
  uint32_t allocated = datafriend_edit_create_entity(e, s);
  REQUIRE(datafriend_set(e, UINT32_MAX, DF_ATTRIBUTE_TYPE, datafriend_int(df_integer_value)), "local column");
  REQUIRE(allocated && datafriend_producer_set(p, allocated, 45, datafriend_int(0)) &&
          datafriend_producer_set(p, 0, UINT32_MAX, datafriend_int(8)) &&
          datafriend_producer_set(p, UINT32_MAX, UINT32_MAX, datafriend_int(-1)) && datafriend_producer_apply(p) &&
          datafriend_edit_apply(s, e) == DF_OK, "all key bits");
  owner(s, 0, UINT32_MAX, UINT32_MAX);
  owner(s, 0, 0, UINT32_MAX);
  owner(s, 0, allocated, 45);
  release(s, e, 0);
  REQUIRE(datafriend_edit_apply(s, e) == DF_OK && datafriend_is_empty(get(s, UINT32_MAX, UINT32_MAX)),
          "endpoint withdrawal");
}
static void lifetimes(DatafriendDatabase *s, DatafriendEdit *e) {
  enum { Fixed = 755, Screen = 756, Scroll = 757, Width = 758, Draft = 759 };
  DatafriendProducer p = datafriend_producer_begin(s, e, Fixed);
  REQUIRE(datafriend_producer_set(p, Screen, Count, datafriend_int(10)) &&
          datafriend_producer_set(p, Screen, Scroll, datafriend_int(22)) &&
          datafriend_producer_set(p, Screen, Width, datafriend_int(44)) && datafriend_producer_apply(p) &&
          datafriend_set(e, Scroll, DF_ATTRIBUTE_LIFETIME, datafriend_int(df_session)) &&
          datafriend_set(e, Width, DF_ATTRIBUTE_LIFETIME, datafriend_int(df_instance)) &&
          datafriend_edit_apply(s, e) == DF_OK, "late declarations in mixed execution");
  const uint32_t fields[] = {Count, Scroll, Width};
  for (unsigned i = 0; i < 3; ++i) {
    DatafriendValue key = output(Screen, fields[i]);
    REQUIRE(datafriend_equal_values(get(s, Fixed, DF_OUTPUTS+i), key), "partitioned outputs");
    DatafriendMatch q = {datafriend_var(0), DF_OUTPUTS+i, key, true};
    DatafriendView *v = datafriend_query_once(s, (DatafriendQuerySpec){&q, 1, false});
    REQUIRE(v && datafriend_view_size(v) == 1, "partitioned reverse ownership");
    datafriend_view_release(v);
    REQUIRE(datafriend_unset(e, Fixed, DF_OUTPUTS+i) && datafriend_edit_apply(s,e)==DF_ERROR, "read only");
    REQUIRE(datafriend_set(e, DF_OUTPUTS+i, DF_ATTRIBUTE_TYPE, datafriend_int(df_integer_value)) &&
            datafriend_edit_apply(s,e)==DF_ERROR, "reserved schema");
  }
  p = datafriend_producer_begin_instance(s, e, Draft);
  REQUIRE(datafriend_producer_set(p, Screen, Scroll, datafriend_int(99)) && datafriend_producer_apply(p) &&
          datafriend_edit_apply(s, e) == DF_ERROR, "instance cannot own session state");
  p = datafriend_producer_begin_instance(s, e, Draft);
  REQUIRE(datafriend_producer_set(p, Draft, Count, datafriend_int(9)) && datafriend_producer_apply(p) &&
          datafriend_edit_apply(s, e) == DF_ERROR && datafriend_is_empty(get(s, Draft, Count)),
          "instance cannot own persistent state");
  p = datafriend_producer_begin_instance(s,e,Fixed);
  REQUIRE(datafriend_producer_apply(p) && datafriend_edit_apply(s,e)==DF_OK &&
          datafriend_is_empty(get(s,Screen,Width)) && !datafriend_is_empty(get(s,Screen,Scroll)) &&
          !datafriend_is_empty(get(s,Screen,Count)), "instance release cannot delete retained outputs");
  p = datafriend_producer_begin_instance(s,e,Draft);
  REQUIRE(datafriend_producer_set(p,Screen,Width,datafriend_int(12)) && datafriend_producer_apply(p) &&
          datafriend_edit_apply(s,e)==DF_OK, "instance execution");
  REQUIRE(datafriend_set(e, Width, DF_ATTRIBUTE_LIFETIME, datafriend_int(df_persistent)) &&
          datafriend_edit_apply(s,e)==DF_ERROR, "do not silently promote instance ownership");
  p = datafriend_producer_begin(s,e,Fixed);
  REQUIRE(datafriend_set(e, Scroll, DF_ATTRIBUTE_LIFETIME, datafriend_int(df_persistent)) &&
          datafriend_producer_set(p,Screen,Scroll,datafriend_int(77)) && datafriend_producer_apply(p) &&
          datafriend_edit_apply(s,e)==DF_OK && datafriend_is_empty(get(s,Fixed,DF_SESSION_OUTPUTS)),
          "stable producer can move its output with policy");
  owner(s,Fixed,Screen,Scroll);
  release(s,e,Fixed);
  REQUIRE(datafriend_edit_apply(s,e)==DF_OK && datafriend_is_empty(get(s,Screen,Scroll)) &&
          datafriend_is_empty(get(s,Screen,Count)) && !datafriend_is_empty(get(s,Screen,Width)), "stable release");
  REQUIRE(datafriend_edit_delete(e,Draft) && datafriend_edit_apply(s,e)==DF_OK &&
          datafriend_is_empty(get(s,Screen,Width)), "delete instance producer");
}
int main(void) {
  char *path = directory();
  DatafriendDatabase *s = open_options(path, DF_BUFFERED, 1 << 26, "producer", true);
  DatafriendEdit edit = {0};
  produce(s, &edit);
  close_namespace(s);
  s = open_options(path, DF_BUFFERED, 1 << 26, "producer", true);
  owner(s, Layout, Button, Position);
  owner(s, Appearance, Button, Label);
  conflicts(s, &edit);
  reserved(s, &edit);
  failures(s, &edit);
  sets(s, &edit);
  lifetimes(s, &edit);
  endpoints(s, &edit);
  datafriend_edit_free(&edit);
  close_namespace(s);
  cleanup();
}
