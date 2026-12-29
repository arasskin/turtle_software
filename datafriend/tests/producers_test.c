#include "test_support.h"

enum { Layout = 41, Appearance, Counter, Button, Position = 70, Label, Count };
static df_value get(df_store *s, uint32_t id, uint32_t a) {
  df_value v;
  df_status result = df_store_get(s, id, a, &v);
  require(result == DF_OK || result == DF_ABSENT, "get");
  return v;
}
static df_value output(uint32_t id, uint32_t a) {
  return df_int((int64_t)pair_key(id, a));
}
static void owner(df_store *s, uint32_t producer, uint32_t id, uint32_t a) {
  df_value key = output(id, a);
  require(df_contains(get(s, producer, DF_OUTPUTS), key), "forward ownership");
  df_match m = {df_var(0), DF_OUTPUTS, key, true};
  df_view *v = df_query_once(s, (df_query_spec){&m, 1, false});
  df_value found;
  require(v && df_view_size(v) == 1 && df_view_get(v, producer, DF_OUTPUTS, &found) == DF_OK &&
          df_equal_values(found, key), "reverse ownership");
  df_view_release(v);
}
static void release(df_store *s, df_edit *e, uint32_t id) {
  require(df_producer_apply(df_producer_begin(s, e, id)), "empty execution");
}
static void emit(df_store *s, df_edit *e, uint32_t producer, int x) {
  df_producer p = df_producer_begin(s, e, producer);
  require(df_producer_set(p, Button, Position, df_int(x)) && df_producer_apply(p), "emit");
}
static void check_publication(void *ctx, df_view *v) {
  ++*(int *)ctx;
  df_value value, keys;
  df_status a = df_view_get(v, Button, Position, &value);
  df_status b = df_view_get(v, Layout, DF_OUTPUTS, &keys);
  require(a == b && (a == DF_ABSENT || (a == DF_OK && df_contains(keys, output(Button, Position)))),
          "partial publication");
}
static void produce(df_store *s, df_edit *e) {
  int calls = 0;
  df_watch *watch = df_watch_query(s, (df_query_spec){.all = true},
                                   (df_closure){check_publication, &calls});
  require(watch && calls == 1, "initial callback");
  df_producer a = df_producer_begin(s, e, Layout);
  df_producer b = df_producer_begin(s, e, Appearance);
  char text[] = "Plus";
  require(df_producer_set(a, Button, Position, df_int(10)) &&
          df_producer_set(b, Button, Label, df_string_z(text)), "interleaved outputs");
  text[0] = 'X';
  for (uint32_t i = 1; i <= 128; ++i)
    require(df_producer_set(a, i, 100, df_int(i)), "grow pending edit");
  require(df_edit_set(e, Counter, Count, df_int(1)) &&
          df_producer_set(a, Button, Position, df_int(20)) &&
          df_producer_apply(b) && df_producer_apply(a), "complete");
  require(calls == 1 && df_is_empty(get(s, Layout, DF_OUTPUTS)) &&
          df_is_empty(get(s, Button, Position)), "no commit from producer apply");
  require(df_edit_apply(s, e) == DF_OK && calls == 2, "single callback");
  require(df_equal_values(get(s, Button, Position), df_int(20)) &&
          !strcmp(df_store_text_z(s, Button, Label), "Plus"), "last write and copied string");
  require(df_value_count(get(s, Layout, DF_OUTPUTS)) == 129, "deduplicated set");
  owner(s, Layout, Button, Position);
  owner(s, Appearance, Button, Label);
  owner(s, Layout, 128, 100);
  require(export_records(s).n == 131, "local ownership leaked into shared export");
  emit(s, e, Layout, 20);
  df_edit_trace trace = {0};
  require(df_edit_apply_traced(s, e, &trace) == DF_OK && calls == 3 &&
          df_value_count(get(s, Layout, DF_OUTPUTS)) == 1 &&
          df_is_empty(get(s, 128, 100)), "omitted outputs removed");
  require(!trace.truncated && trace.count == 129, "trace full ownership edit");
  for (unsigned i = 0; i < trace.count; ++i)
    require(trace.writes[i].item == 0, "trace withdrawal source");
  emit(s, e, Layout, 20);
  require(df_edit_apply(s, e) == DF_OK && calls == 3, "unchanged execution");
  df_watch_remove(s, &watch);
}
static void conflicts(df_store *s, df_edit *e) {
  require(df_edit_set(e, Counter, Count, df_int(99)), "ordinary write");
  emit(s, e, Appearance, 55);
  require(df_edit_apply(s, e) == DF_ERROR && df_equal_values(get(s, Counter, Count), df_int(1)) &&
          df_equal_values(get(s, Button, Position), df_int(20)), "no theft or partial commit");
  owner(s, Appearance, Button, Label);
  owner(s, Layout, Button, Position);
  emit(s, e, Layout, 1);
  emit(s, e, Counter, 2);
  require(df_edit_apply(s, e) == DF_ERROR, "two producers one output");
  emit(s, e, Layout, 1);
  release(s, e, Layout);
  require(df_edit_apply(s, e) == DF_ERROR, "duplicate execution");
  emit(s, e, Counter, 3);
  require(df_edit_delete(e, Counter) && df_edit_apply(s, e) == DF_ERROR,
          "no stranded outputs after conflicting delete");
  emit(s, e, Counter, 3);
  release(s, e, Layout);
  require(df_edit_apply(s, e) == DF_OK, "transfer before withdrawal");
  owner(s, Counter, Button, Position);
  release(s, e, Counter);
  emit(s, e, Layout, 4);
  require(df_edit_apply(s, e) == DF_OK, "transfer after withdrawal");
  owner(s, Layout, Button, Position);
  require(df_equal_values(get(s, Counter, Count), df_int(1)), "independent state preserved");
  release(s, e, Layout);
  df_test_commit_failure(s);
  require(df_edit_apply(s, e) == DF_ERROR && df_equal_values(get(s, Button, Position), df_int(4)),
          "rollback withdrawals");
  owner(s, Layout, Button, Position);
  df_edit pending = {0};
  release(s, &pending, Layout);
  emit(s, e, Layout, 9);
  require(df_edit_apply(s, e) == DF_OK && df_edit_apply(s, &pending) == DF_OK &&
          df_is_empty(get(s, Button, Position)) && df_is_empty(get(s, Layout, DF_OUTPUTS)),
          "resolve against committed store");
  df_edit_free(&pending);
  require(df_edit_delete(e, Appearance) && df_edit_apply(s, e) == DF_OK &&
          df_is_empty(get(s, Button, Label)), "deleting producer releases outputs");
}
static void reserved(df_store *s, df_edit *e) {
  require(df_edit_set(e, Layout, DF_OUTPUTS, df_int(9)) && df_edit_apply(s, e) == DF_ERROR,
          "direct ownership write");
  require(df_edit_unset(e, Appearance, DF_OUTPUTS) && df_edit_apply(s, e) == DF_ERROR,
          "direct ownership unset");
  require(df_edit_set(e, DF_OUTPUTS, DF_ATTRIBUTE_DISTRIBUTION, df_int(df_published)) &&
          df_edit_apply(s, e) == DF_ERROR, "ownership schema is fixed");
  df_producer p = df_producer_begin(s, e, Layout);
  require(!df_producer_set(p, 1, DF_OUTPUTS, df_int(5)) && df_edit_apply(s, e) == DF_ERROR,
          "recursive ownership");
  p = df_producer_begin(s, e, Layout);
  require(!df_producer_set(p, 1, DF_ATTRIBUTE_TYPE, df_int(2)) && df_edit_apply(s, e) == DF_ERROR,
          "reserved attribute");
  p = df_producer_begin(s, e, Layout);
  require(df_producer_set(p, Button, Position, df_int(5)) && df_edit_apply(s, e) == DF_ERROR,
          "unsealed producer rejected");
  df_producer stale = df_producer_begin(s, e, Layout);
  df_edit_clear(e);
  p = df_producer_begin(s, e, Layout);
  require(!df_producer_apply(stale) && df_producer_apply(p) && !df_producer_apply(p),
          "expired handles");
  df_edit_clear(e);
  require(df_is_empty(get(s, Button, Position)), "discard pending execution");
}
static void failures(df_store *s, df_edit *e) {
  bool applied = false;
  for (int n = 0; !applied && n < 256; ++n) {
    df_edit_free(e);
    df_test_allocation_failure(n);
    df_producer p = df_producer_begin(s, e, Layout);
    bool prepared = df_producer_set(p, Button, Position, df_int(9)) &&
                    df_producer_set(p, Button, Label, df_string_z("test")) &&
                    df_producer_apply(p);
    applied = df_edit_apply(s, e) == DF_OK;
    df_test_allocation_failure(-1);
    require(!applied || prepared, "no partial producer on allocation failure");
    if (!applied)
      require(df_is_empty(get(s, Layout, DF_OUTPUTS)) && df_is_empty(get(s, Button, Position)) &&
              df_is_empty(get(s, Button, Label)), "no leaked ownership");
  }
  require(applied, "allocation recovery");
  owner(s, Layout, Button, Label);
  release(s, e, Layout);
  require(df_edit_apply(s, e) == DF_OK, "release after recovery");
}
static void sets(df_store *s, df_edit *e) {
  enum { Tags = 99 };
  require(df_edit_set(e, Tags, DF_ATTRIBUTE_TYPE, df_int(df_integer_value)) &&
          df_edit_set(e, Tags, DF_ATTRIBUTE_CARDINALITY, df_int(df_many)) &&
          df_edit_apply(s, e) == DF_OK, "many schema");
  df_owned_value ab = df_add(df_int(1), df_int(2));
  df_owned_value abc = df_add(df_borrow(&ab), df_int(3));
  df_producer p = df_producer_begin(s, e, Layout);
  require(df_producer_set(p, Button, Tags, df_borrow(&ab)) && df_producer_apply(p) &&
          df_edit_apply(s, e) == DF_OK, "produce whole set");
  owner(s, Layout, Button, Tags);
  require(df_edit_set(e, Button, Tags, df_borrow(&abc)) && df_edit_set(e, Counter, Count, df_int(42)) &&
          df_edit_apply(s, e) == DF_ERROR && df_equal_values(get(s, Button, Tags), df_borrow(&ab)) &&
          df_equal_values(get(s, Counter, Count), df_int(1)), "outside addition rejected atomically");
  require(df_edit_unset(e, Button, Tags) && df_edit_apply(s, e) == DF_ERROR, "outside removal");
  p = df_producer_begin(s, e, Layout);
  require(df_producer_set(p, Button, Tags, df_int(1)) && df_producer_apply(p) &&
          df_edit_set(e, Button, Tags, df_borrow(&abc)) && df_edit_apply(s, e) == DF_ERROR,
          "mixed writes in one edit");
  p = df_producer_begin(s, e, Layout);
  require(df_producer_set(p, Button, Tags, df_int(1)) && df_producer_apply(p) &&
          df_edit_apply(s, e) == DF_OK && df_equal_values(get(s, Button, Tags), df_int(1)),
          "producer can remove one member by replacing its set");
  require(df_edit_set(e, Button, Tags, df_borrow(&abc)) && df_edit_apply(s, e) == DF_ERROR,
          "one remaining member is still a set");
  release(s, e, Layout);
  require(df_edit_apply(s, e) == DF_OK && df_is_empty(get(s, Button, Tags)), "withdraw set");
  require(df_edit_set(e, Button, Tags, df_borrow(&abc)) && df_edit_apply(s, e) == DF_OK,
          "ordinary set after release");
  p = df_producer_begin(s, e, Layout);
  require(df_producer_set(p, Button, Tags, df_borrow(&ab)) && df_producer_apply(p) &&
          df_edit_apply(s, e) == DF_ERROR && df_equal_values(get(s, Button, Tags), df_borrow(&abc)),
          "cannot take over an ordinary set");
  df_value_release(&abc);
  df_value_release(&ab);
}
static void endpoints(df_store *s, df_edit *e) {
  df_producer p = df_producer_begin(s, e, 0);
  uint32_t allocated = df_edit_create(e, s);
  require(df_edit_set(e, UINT32_MAX, DF_ATTRIBUTE_TYPE, df_int(df_integer_value)), "local column");
  require(allocated && df_producer_set(p, allocated, 45, df_int(0)) &&
          df_producer_set(p, 0, UINT32_MAX, df_int(8)) &&
          df_producer_set(p, UINT32_MAX, UINT32_MAX, df_int(-1)) && df_producer_apply(p) &&
          df_edit_apply(s, e) == DF_OK, "all key bits");
  owner(s, 0, UINT32_MAX, UINT32_MAX);
  owner(s, 0, 0, UINT32_MAX);
  owner(s, 0, allocated, 45);
  release(s, e, 0);
  require(df_edit_apply(s, e) == DF_OK && df_is_empty(get(s, UINT32_MAX, UINT32_MAX)),
          "endpoint withdrawal");
}
int main(void) {
  char *path = directory();
  df_store *s = open_options(path, DF_BUFFERED, 1 << 26, "producer", true);
  df_edit edit = {0};
  produce(s, &edit);
  close_store(s);
  s = open_options(path, DF_BUFFERED, 1 << 26, "producer", true);
  owner(s, Layout, Button, Position);
  owner(s, Appearance, Button, Label);
  conflicts(s, &edit);
  reserved(s, &edit);
  failures(s, &edit);
  sets(s, &edit);
  endpoints(s, &edit);
  df_edit_free(&edit);
  close_store(s);
  cleanup();
}
