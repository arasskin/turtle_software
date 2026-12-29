#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend/borrow.h"
#include "datafriend/spaces.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); abort(); } } while (0)

static void replace(df_owned_value *v, df_owned_value next) {
  CHECK(df_value_valid(df_borrow(&next)));
  df_value_release(v);
  *v = next;
}
static void ownership(void) {
  char text[] = "abc";
  df_owned_value a = df_value_retain(df_string_z(text));
  text[0] = 'x';
  df_owned_value b = df_value_retain(df_borrow(&a));
  df_value_release(&a);
  CHECK(!df_value_valid(df_borrow(&a)));
  CHECK(df_equal_values(df_borrow(&b), df_string_z("abc")));
  CHECK(!strcmp(df_value_text_z(df_borrow(&b)), "abc"));
  df_value_release(&b);
  CHECK(df_value_count(df_empty()) == 0 && df_is_empty(df_empty()));
  CHECK(df_value_count(df_string_z("")) == 1 && df_value_count(df_bytes_value(NULL, 0)) == 1);
  CHECK(df_value_count(df_encoded(NULL, 0)) == 1);
  a = df_union(df_int(INT64_MAX), df_int(INT64_MIN));
  replace(&a, df_add(df_borrow(&a), df_int(0)));
  replace(&a, df_add(df_borrow(&a), df_int(-1)));
  const int64_t expected[] = {INT64_MIN, -1, 0, INT64_MAX};
  df_iterator it = df_each(df_borrow(&a));
  df_value member;
  int64_t n;
  CHECK(df_value_int(df_borrow(&a), &n) == DF_ERROR);
  for (size_t i = 0; i < 4; ++i)
    CHECK(df_next(&it, &member) && df_value_int(member, &n) == DF_OK && n == expected[i]);
  CHECK(!df_next(&it, &member) && !df_contains(df_borrow(&a), df_entity(0)));
  df_test_allocation_failure(0);
  b = df_union(df_borrow(&a), df_borrow(&a));
  CHECK(df_equal_values(df_borrow(&b), df_borrow(&a)));
  replace(&b, df_add(df_borrow(&b), df_int(-1)));
  df_owned_value bad = df_remove(df_borrow(&a), df_int(-1));
  df_test_allocation_failure(-1);
  CHECK(!df_value_valid(df_borrow(&bad)) && !df_is_empty(df_borrow(&bad)));
  CHECK(df_value_count(df_borrow(&a)) == 4);
  df_value_release(&a);
  CHECK(df_contains(df_borrow(&b), df_int(-1)));
  df_value_release(&b);
}

static void algebra(void) {
  df_owned_value a = df_value_retain(df_empty()), b = df_value_retain(df_empty());
  for (int i = -512; i <= 512; ++i) {
    if (i % 2 == 0) replace(&a, df_add(df_borrow(&a), df_int(i)));
    if (i % 3 == 0) replace(&b, df_add(df_borrow(&b), df_int(-i)));
  }
  /* These versions share interior branches but differ in two leaves. */
  df_owned_value left = df_add(df_borrow(&a), df_int(INT64_MIN));
  df_owned_value right = df_add(df_borrow(&a), df_int(INT64_MAX));
  df_owned_value merged = df_union(df_borrow(&left), df_borrow(&right));
  CHECK(df_value_count(df_borrow(&merged)) == 515);
  CHECK(df_contains(df_borrow(&merged), df_int(INT64_MIN)));
  CHECK(df_contains(df_borrow(&merged), df_int(INT64_MAX)));
  replace(&merged, df_intersection(df_borrow(&left), df_borrow(&right)));
  CHECK(df_equal_values(df_borrow(&merged), df_borrow(&a)));
  replace(&merged, df_difference(df_borrow(&left), df_borrow(&right)));
  CHECK(df_equal_values(df_borrow(&merged), df_int(INT64_MIN)));
  df_value_release(&left);
  df_value_release(&right);
  df_value_release(&merged);
  df_owned_value u = df_union(df_borrow(&a), df_borrow(&b));
  df_owned_value both = df_intersection(df_borrow(&b), df_borrow(&a));
  df_owned_value diff = df_difference(df_borrow(&a), df_borrow(&b));
  df_owned_value rev = df_difference(df_borrow(&b), df_borrow(&a));
  for (int i = -512; i <= 512; ++i) {
    bool x = i % 2 == 0, y = i % 3 == 0;
    CHECK(df_contains(df_borrow(&a), df_int(i)) == x);
    CHECK(df_contains(df_borrow(&b), df_int(i)) == y);
    CHECK(df_contains(df_borrow(&u), df_int(i)) == (x || y));
    CHECK(df_contains(df_borrow(&both), df_int(i)) == (x && y));
    CHECK(df_contains(df_borrow(&diff), df_int(i)) == (x && !y));
    CHECK(df_contains(df_borrow(&rev), df_int(i)) == (y && !x));
  }
  for (int i = 0; i < 16; ++i) {
    df_test_allocation_failure(i);
    df_owned_value attempt = df_union(df_borrow(&a), df_borrow(&b));
    df_test_allocation_failure(-1);
    CHECK(!df_value_valid(df_borrow(&attempt)) || df_equal_values(df_borrow(&attempt), df_borrow(&u)));
    df_value_release(&attempt);
    CHECK(df_value_count(df_borrow(&a)) == 513 && df_value_count(df_borrow(&b)) == 341);
  }
  df_value_release(&a);
  df_value_release(&b);
  df_value_release(&u);
  df_value_release(&both);
  df_value_release(&diff);
  df_value_release(&rev);
}

static void query_values(df_store *s) {
  CHECK(df_var_index(df_var(0)) == 0 && df_var_index(df_var(63)) == 63);
  CHECK(df_var_index(df_int(0)) == -1 && df_var_index(df_entity(0)) == -1);
  CHECK(!df_value_valid(df_var(0)) && !df_value_type(df_var(1)));
  df_owned_value invalid = df_add(df_entity(7), df_var(0));
  CHECK(!df_value_valid(df_borrow(&invalid)));
  df_value_release(&invalid);
  df_match m = {df_entity(0), 32, df_var(63), true};
  df_query_spec spec = {&m, 1, false};
  df_view *view = df_query_once(s, spec);
  CHECK(view);
  df_view_release(view);
  m.value = df_var(-1);
  CHECK(!df_query_once(s, spec));
  m.value = df_var(64);
  CHECK(!df_query_once(s, spec));
  m.value = df_int(7);
  m.entity = df_int(0);
  CHECK(!df_query_once(s, spec));
  df_edit edit = {0};
  CHECK(df_set(&edit, 0, 32, df_int(7)));
  CHECK(!df_set(&edit, 0, 33, df_var(0)) && df_edit_apply(s, &edit) == DF_ERROR);
  df_value v;
  CHECK(df_store_get(s, 0, 32, &v) == DF_ABSENT);
  CHECK(!df_edit_retract(&edit, 0, 32, df_var(1)) && df_edit_apply(s, &edit) == DF_ERROR);
  df_edit_free(&edit);
}
static void checked_access(df_store *s) {
  const df_attribute n = {.id = 72, .type = df_integer_value};
  const df_attribute wrong = {.id = n.id, .type = df_boolean};
  const df_attribute remote = {.id = n.id, .type = df_integer_value, .store = "other"};
  df_edit e = {0};
  df_value v;
  /* A declaration provides checks even with no stored policy. */
  CHECK(df_set_checked(&e, 7, &n, df_int(3)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(df_store_get_checked(s, 7, &n, &v) == DF_OK && df_equal_values(v, df_int(3)));
  CHECK(df_store_get_fresh_checked(s, 7, &n, &v) == DF_OK && df_equal_values(v, df_int(3)));
  CHECK(df_store_get_checked(s, 7, &wrong, &v) == DF_ERROR && !df_value_type(v));
  df_match m = {df_entity(7), n.id, df_var(0), true};
  df_view *view = df_query_once(s, (df_query_spec){&m, 1, false});
  CHECK(view && df_view_get_checked(view, 7, &n, &v) == DF_OK && df_equal_values(v, df_int(3)));
  CHECK(df_view_get_checked(view, 7, &wrong, &v) == DF_ERROR && !df_value_type(v));
  df_view_release(view);
  CHECK(!df_set_checked(&e, 7, &n, df_bool(false)) && e.failed);
  df_edit_clear(&e);
  CHECK(!df_unset_checked(&e, 7, &remote) && e.failed);
  df_edit_clear(&e);
  CHECK(df_unset_checked(&e, 7, &n) && df_edit_apply(s, &e) == DF_OK);
  CHECK(df_store_get_checked(s, 7, &n, &v) == DF_ABSENT);
  df_producer p = df_producer_begin(s, &e, 60);
  CHECK(!df_producer_set_checked(p, 7, &n, df_bool(true)) && e.failed);
  df_edit_clear(&e);
  df_owned_value pair = df_add(df_int(1), df_int(2));
  p = df_producer_begin(s, &e, 60);
  CHECK(!df_producer_set_checked(p, 7, &n, df_borrow(&pair)) && e.failed);
  df_value_release(&pair);
  df_edit_clear(&e);
  p = df_producer_begin(s, &e, 60);
  CHECK(df_producer_set_checked(p, 7, &n, df_int(8)) && df_producer_apply(p));
  CHECK(df_edit_apply(s, &e) == DF_OK && df_store_get(s, 7, n.id, &v) == DF_OK);
  CHECK(df_equal_values(v, df_int(8)));
  CHECK(df_producer_apply(df_producer_begin(s, &e, 60)) && df_edit_apply(s, &e) == DF_OK);
  CHECK(df_store_get_checked(s, 7, &n, &v) == DF_ABSENT);
  df_edit_free(&e);
}
static void edits(void) {
  char path[] = "/tmp/datafriend-owned-XXXXXX";
  CHECK(mkdtemp(path));
  df_options options = {path, "tags", DF_BUFFERED, 1 << 24};
  df_buffer error = {0};
  df_store *s = df_store_open_scoped(&options, &error);
  CHECK(s);
  query_values(s);
  checked_access(s);
  df_edit a = {0}, b = {0};
  const df_attribute tags = {.id = 80, .type = df_reference, .cardinality = df_many};
  const df_attribute one = {.id = 81, .type = df_reference};
  df_owned_value set = df_union(df_entity(UINT32_MAX), df_entity(0));
  CHECK(s && df_set_checked(&a, 5, &tags, df_borrow(&set)));
  CHECK(df_set_checked(&b, 6, &tags, df_borrow(&set)));
  CHECK(!a.size && !b.size); /* Both edits retain the root until apply. */
  df_value_release(&set);
  CHECK(df_declare_attribute(&a, &one) && df_declare_attribute(&a, &tags));
  CHECK(df_edit_apply(s, &a) == DF_OK && df_edit_apply(s, &b) == DF_OK);
  set = df_union(df_entity(0), df_entity(UINT32_MAX));
  df_match match = {df_entity(5), tags.id, df_borrow(&set), true};
  df_view *view = df_query_once(s, (df_query_spec){&match, 1, false});
  df_value_release(&set);
  df_borrowed_value v, w;
  CHECK(view && df_view_get_checked(view, 5, &tags, &v) == DF_OK && df_value_count(v) == 2);
  CHECK(df_contains(v, df_entity(0)) && df_contains(v, df_entity(UINT32_MAX)));
  CHECK(df_view_get(view, 6, tags.id, &w) == DF_ABSENT && df_is_empty(w));
  CHECK(df_store_get(s, 6, tags.id, &w) == DF_OK && df_equal_values(v, w));
  df_owned_value keep = df_value_retain(v);
  CHECK(df_set(&b, 9, tags.id, df_borrow(&keep)) && df_edit_apply(s, &b) == DF_OK);
  df_owned_value next = df_add(v, df_entity(42));
  CHECK(df_set_checked(&a, 5, &tags, df_borrow(&next)));
  CHECK(df_set(&a, 6, tags.id, v));
  df_view_release(view);
  df_value_release(&next);
  CHECK(df_edit_apply(s, &a) == DF_OK);
  CHECK(df_store_close(s, &error) == DF_OK);
  CHECK(df_value_count(df_borrow(&keep)) == 2 && !df_contains(df_borrow(&keep), df_entity(42)));
  s = df_store_open_scoped(&options, &error);
  CHECK(s && df_store_get(s, 5, tags.id, &v) == DF_OK && df_contains(v, df_entity(42)));
  CHECK(df_value_count(v) == 3);
  df_slice wire = df_borrow_encoded(v);
  CHECK(df_equal_values(v, df_encoded(wire.data, wire.size)));
  uint8_t malformed[29];
  CHECK(wire.size == sizeof malformed);
  memcpy(malformed, wire.data, sizeof malformed);
  memcpy(malformed + 5, malformed + 13, 8);
  CHECK(!df_value_type(df_encoded(malformed, sizeof malformed)));
  CHECK(df_set(&a, 5, one.id, v) && df_edit_apply(s, &a) == DF_ERROR);
  CHECK(df_set(&a, tags.id, DF_ATTRIBUTE_CARDINALITY, df_int(df_one)));
  CHECK(df_edit_apply(s, &a) == DF_ERROR);
  CHECK(df_set(&a, 5, tags.id, df_entity(1)));
  df_owned_value bad = df_union(df_int(1), df_entity(1));
  CHECK(!df_set(&a, 6, tags.id, df_borrow(&bad)) && df_edit_apply(s, &a) == DF_ERROR);
  CHECK(df_store_get(s, 5, tags.id, &v) == DF_OK && df_value_count(v) == 3);
  next = df_remove(v, df_entity(42));
  CHECK(df_equal_values(df_borrow(&next), df_borrow(&keep)));
  CHECK(df_set(&a, 5, tags.id, df_borrow(&next)));
  CHECK(df_edit_retract(&a, 5, tags.id, df_borrow(&keep)));
  df_value_release(&keep);
  df_edit_trace trace = {0};
  CHECK(df_edit_apply_traced(s, &a, &trace) == DF_OK && trace.count == 1 && trace.writes[0].item == 1);
  CHECK(df_store_get(s, 5, tags.id, &v) == DF_ABSENT && df_is_empty(v));
  CHECK(df_set(&b, 5, tags.id, df_borrow(&next)));
  df_edit_clear(&b);
  df_edit_free(&b);
  CHECK(df_set(&b, 5, tags.id, df_borrow(&next)));
  df_test_allocation_failure(0);
  CHECK(df_edit_apply(s, &b) == DF_ERROR);
  df_test_allocation_failure(-1);
  CHECK(df_store_get(s, 5, tags.id, &v) == DF_ABSENT && df_is_empty(v));
  CHECK(df_set(&b, 5, tags.id, df_borrow(&next)));
  df_edit_free(&b);
  replace(&next, df_remove(df_borrow(&next), df_entity(0)));
  CHECK(df_equal_values(df_borrow(&next), df_entity(UINT32_MAX)));
  replace(&next, df_remove(df_borrow(&next), df_entity(UINT32_MAX)));
  CHECK(df_is_empty(df_borrow(&next)) && df_set_checked(&a, 6, &tags, df_borrow(&next)));
  df_value_release(&next);
  CHECK(df_edit_apply(s, &a) == DF_OK && df_store_get(s, 6, tags.id, &v) == DF_ABSENT);
  df_edit_free(&a);
  CHECK(df_store_close(s, &error) == DF_OK);
  char file[256];
  const char *names[] = {"data.mdb", "lock.mdb", "datafriend.owner"};
  for (unsigned i = 0; i < 3; ++i) {
    snprintf(file, sizeof file, "%s/%s", path, names[i]);
    unlink(file);
  }
  rmdir(path);
}
int main(void) {
  ownership();
  algebra();
  edits();
  puts("PASS eager set values, snapshots and edit ownership");
  return 0;
}
