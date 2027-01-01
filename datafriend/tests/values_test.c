#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_borrow.h"
#include "datafriend_spaces.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); abort(); } } while (0)

static void replace(DatafriendOwnedValue *v, DatafriendOwnedValue next) {
  CHECK(datafriend_value_valid(datafriend_borrow(&next)));
  datafriend_value_release(v);
  *v = next;
}
static void ownership(void) {
  char text[] = "abc";
  DatafriendOwnedValue a = datafriend_value_retain(datafriend_string_z(text));
  text[0] = 'x';
  DatafriendOwnedValue b = datafriend_value_retain(datafriend_borrow(&a));
  datafriend_value_release(&a);
  CHECK(!datafriend_value_valid(datafriend_borrow(&a)));
  CHECK(datafriend_equal_values(datafriend_borrow(&b), datafriend_string_z("abc")));
  CHECK(!strcmp(datafriend_value_text_z(datafriend_borrow(&b)), "abc"));
  datafriend_value_release(&b);
  CHECK(datafriend_value_count(datafriend_empty()) == 0 && datafriend_is_empty(datafriend_empty()));
  CHECK(datafriend_value_count(datafriend_string_z("")) == 1 && datafriend_value_count(datafriend_bytes_value(NULL, 0)) == 1);
  CHECK(datafriend_value_count(datafriend_encoded(NULL, 0)) == 1);
  a = datafriend_union(datafriend_int(INT64_MAX), datafriend_int(INT64_MIN));
  replace(&a, datafriend_add(datafriend_borrow(&a), datafriend_int(0)));
  replace(&a, datafriend_add(datafriend_borrow(&a), datafriend_int(-1)));
  const int64_t expected[] = {INT64_MIN, -1, 0, INT64_MAX};
  DatafriendIterator it = datafriend_each(datafriend_borrow(&a));
  DatafriendValue member;
  int64_t n;
  CHECK(datafriend_value_int(datafriend_borrow(&a), &n) == DF_ERROR);
  for (size_t i = 0; i < 4; ++i)
    CHECK(datafriend_next(&it, &member) && datafriend_value_int(member, &n) == DF_OK && n == expected[i]);
  CHECK(!datafriend_next(&it, &member) && !datafriend_contains(datafriend_borrow(&a), datafriend_entity(0)));
  datafriend_test_allocation_failure(0);
  b = datafriend_union(datafriend_borrow(&a), datafriend_borrow(&a));
  CHECK(datafriend_equal_values(datafriend_borrow(&b), datafriend_borrow(&a)));
  replace(&b, datafriend_add(datafriend_borrow(&b), datafriend_int(-1)));
  DatafriendOwnedValue bad = datafriend_remove(datafriend_borrow(&a), datafriend_int(-1));
  datafriend_test_allocation_failure(-1);
  CHECK(!datafriend_value_valid(datafriend_borrow(&bad)) && !datafriend_is_empty(datafriend_borrow(&bad)));
  CHECK(datafriend_value_count(datafriend_borrow(&a)) == 4);
  datafriend_value_release(&a);
  CHECK(datafriend_contains(datafriend_borrow(&b), datafriend_int(-1)));
  datafriend_value_release(&b);
}

static void owned_updates(void) {
  DatafriendOwnedValue set = {0};
  CHECK(!datafriend_insert(NULL, datafriend_int(0)) && !datafriend_erase(&set, datafriend_int(0)));
  set = datafriend_value_retain(datafriend_empty());
  CHECK(!datafriend_insert(&set, datafriend_empty()) && !datafriend_erase(&set, datafriend_var(0)));
  CHECK(datafriend_insert(&set, datafriend_string_z("tag")) && !datafriend_insert(&set, datafriend_string_z("other")));
  CHECK(datafriend_erase(&set, datafriend_borrow(&set)) && datafriend_is_empty(datafriend_borrow(&set)));
  for (int i = -256; i < 256; ++i) CHECK(datafriend_insert(&set, datafriend_int(i)));
  DatafriendOwnedValue snapshot = datafriend_value_retain(datafriend_borrow(&set));
  CHECK(!datafriend_insert(&set, datafriend_borrow(&snapshot)) && !datafriend_erase(&set, datafriend_empty()));
  CHECK(!datafriend_insert(&set, datafriend_entity(1)) && !datafriend_erase(&set, datafriend_entity(1)));
  datafriend_test_allocation_failure(0);
  CHECK(datafriend_insert(&set, datafriend_int(1)) && datafriend_erase(&set, datafriend_int(500)));
  datafriend_test_allocation_failure(-1);
  /* An allocation can fail after private ancestors have been installed.
   * The owner must remain readable, retryable and safe to release. */
  for (int i = 0; i < 8; ++i) {
    DatafriendOwnedValue copy = datafriend_value_retain(datafriend_borrow(&set));
    datafriend_test_allocation_failure(i);
    bool ok = datafriend_erase(&copy, datafriend_int(7));
    datafriend_test_allocation_failure(-1);
    if (!ok) CHECK(datafriend_equal_values(datafriend_borrow(&copy), datafriend_borrow(&snapshot)));
    CHECK(datafriend_erase(&copy, datafriend_int(7)) && datafriend_value_count(datafriend_borrow(&copy)) == 511);
    CHECK(datafriend_insert(&copy, datafriend_int(7)) && datafriend_equal_values(datafriend_borrow(&copy), datafriend_borrow(&snapshot)));
    datafriend_value_release(&copy);
  }
  CHECK(datafriend_insert(&set, datafriend_int(INT64_MIN)) && datafriend_insert(&set, datafriend_int(INT64_MAX)));
  for (int i = -256; i < 256; ++i) CHECK(datafriend_erase(&set, datafriend_int(i)));
  CHECK(datafriend_erase(&set, datafriend_int(INT64_MAX)) && datafriend_equal_values(datafriend_borrow(&set), datafriend_int(INT64_MIN)));
  CHECK(datafriend_erase(&set, datafriend_int(INT64_MIN)) && datafriend_is_empty(datafriend_borrow(&set)));
  datafriend_value_release(&set);
  CHECK(datafriend_value_count(datafriend_borrow(&snapshot)) == 512);
  for (int i = -256; i < 256; ++i) CHECK(datafriend_contains(datafriend_borrow(&snapshot), datafriend_int(i)));
  datafriend_value_release(&snapshot);
}

static void algebra(void) {
  DatafriendOwnedValue a = datafriend_value_retain(datafriend_empty()), b = datafriend_value_retain(datafriend_empty());
  for (int i = -512; i <= 512; ++i) {
    if (i % 2 == 0) replace(&a, datafriend_add(datafriend_borrow(&a), datafriend_int(i)));
    if (i % 3 == 0) replace(&b, datafriend_add(datafriend_borrow(&b), datafriend_int(-i)));
  }
  /* These versions share interior branches but differ in two leaves. */
  DatafriendOwnedValue left = datafriend_add(datafriend_borrow(&a), datafriend_int(INT64_MIN));
  DatafriendOwnedValue right = datafriend_add(datafriend_borrow(&a), datafriend_int(INT64_MAX));
  DatafriendOwnedValue merged = datafriend_union(datafriend_borrow(&left), datafriend_borrow(&right));
  CHECK(datafriend_value_count(datafriend_borrow(&merged)) == 515);
  CHECK(datafriend_contains(datafriend_borrow(&merged), datafriend_int(INT64_MIN)));
  CHECK(datafriend_contains(datafriend_borrow(&merged), datafriend_int(INT64_MAX)));
  replace(&merged, datafriend_intersection(datafriend_borrow(&left), datafriend_borrow(&right)));
  CHECK(datafriend_equal_values(datafriend_borrow(&merged), datafriend_borrow(&a)));
  replace(&merged, datafriend_difference(datafriend_borrow(&left), datafriend_borrow(&right)));
  CHECK(datafriend_equal_values(datafriend_borrow(&merged), datafriend_int(INT64_MIN)));
  datafriend_value_release(&left);
  datafriend_value_release(&right);
  datafriend_value_release(&merged);
  DatafriendOwnedValue u = datafriend_union(datafriend_borrow(&a), datafriend_borrow(&b));
  DatafriendOwnedValue both = datafriend_intersection(datafriend_borrow(&b), datafriend_borrow(&a));
  DatafriendOwnedValue diff = datafriend_difference(datafriend_borrow(&a), datafriend_borrow(&b));
  DatafriendOwnedValue rev = datafriend_difference(datafriend_borrow(&b), datafriend_borrow(&a));
  for (int i = -512; i <= 512; ++i) {
    bool x = i % 2 == 0, y = i % 3 == 0;
    CHECK(datafriend_contains(datafriend_borrow(&a), datafriend_int(i)) == x);
    CHECK(datafriend_contains(datafriend_borrow(&b), datafriend_int(i)) == y);
    CHECK(datafriend_contains(datafriend_borrow(&u), datafriend_int(i)) == (x || y));
    CHECK(datafriend_contains(datafriend_borrow(&both), datafriend_int(i)) == (x && y));
    CHECK(datafriend_contains(datafriend_borrow(&diff), datafriend_int(i)) == (x && !y));
    CHECK(datafriend_contains(datafriend_borrow(&rev), datafriend_int(i)) == (y && !x));
  }
  for (int i = 0; i < 16; ++i) {
    datafriend_test_allocation_failure(i);
    DatafriendOwnedValue attempt = datafriend_union(datafriend_borrow(&a), datafriend_borrow(&b));
    datafriend_test_allocation_failure(-1);
    CHECK(!datafriend_value_valid(datafriend_borrow(&attempt)) || datafriend_equal_values(datafriend_borrow(&attempt), datafriend_borrow(&u)));
    datafriend_value_release(&attempt);
    CHECK(datafriend_value_count(datafriend_borrow(&a)) == 513 && datafriend_value_count(datafriend_borrow(&b)) == 341);
  }
  datafriend_value_release(&a);
  datafriend_value_release(&b);
  datafriend_value_release(&u);
  datafriend_value_release(&both);
  datafriend_value_release(&diff);
  datafriend_value_release(&rev);
}

static void query_values(DatafriendDatabase *s) {
  CHECK(datafriend_var_index(datafriend_var(0)) == 0 && datafriend_var_index(datafriend_var(63)) == 63);
  CHECK(datafriend_var_index(datafriend_int(0)) == -1 && datafriend_var_index(datafriend_entity(0)) == -1);
  CHECK(!datafriend_value_valid(datafriend_var(0)) && !datafriend_value_type(datafriend_var(1)));
  DatafriendOwnedValue invalid = datafriend_add(datafriend_entity(7), datafriend_var(0));
  CHECK(!datafriend_value_valid(datafriend_borrow(&invalid)));
  datafriend_value_release(&invalid);
  DatafriendMatch m = {datafriend_entity(0), 32, datafriend_var(63), true};
  DatafriendQuerySpec spec = {&m, 1, false};
  DatafriendView *view = datafriend_query_once(s, spec);
  CHECK(view);
  datafriend_view_release(view);
  m.value = datafriend_var(-1);
  CHECK(!datafriend_query_once(s, spec));
  m.value = datafriend_var(64);
  CHECK(!datafriend_query_once(s, spec));
  m.value = datafriend_int(7);
  m.entity = datafriend_int(0);
  CHECK(!datafriend_query_once(s, spec));
  DatafriendEdit edit = {0};
  CHECK(datafriend_set(&edit, 0, 32, datafriend_int(7)));
  CHECK(!datafriend_set(&edit, 0, 33, datafriend_var(0)) && datafriend_edit_apply(s, &edit) == DF_ERROR);
  DatafriendValue v;
  CHECK(datafriend_get(s, 0, 32, &v) == DF_ABSENT);
  CHECK(!datafriend_edit_retract(&edit, 0, 32, datafriend_var(1)) && datafriend_edit_apply(s, &edit) == DF_ERROR);
  datafriend_edit_free(&edit);
}
static void checked_access(DatafriendDatabase *s) {
  const DatafriendAttribute n = {.id = 72, .type = df_integer_value};
  const DatafriendAttribute wrong = {.id = n.id, .type = df_boolean};
  const DatafriendAttribute remote = {.id = n.id, .type = df_integer_value, .database_name = "other"};
  DatafriendEdit e = {0};
  DatafriendValue v;
  /* The checked helper validates its input, but cannot declare a column. */
  CHECK(datafriend_set_checked(&e, 7, &n, datafriend_int(3)) && datafriend_edit_apply(s, &e) == DF_ERROR);
  CHECK(datafriend_ensure_attribute(&e, s, n));
  CHECK(datafriend_set_checked(&e, 7, &n, datafriend_int(3)) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_get_checked(s, 7, &n, &v) == DF_OK && datafriend_equal_values(v, datafriend_int(3)));
  CHECK(datafriend_get_fresh_checked(s, 7, &n, &v) == DF_OK && datafriend_equal_values(v, datafriend_int(3)));
  CHECK(datafriend_get_checked(s, 7, &wrong, &v) == DF_ERROR && !datafriend_value_type(v));
  DatafriendMatch m = {datafriend_entity(7), n.id, datafriend_var(0), true};
  DatafriendView *view = datafriend_query_once(s, (DatafriendQuerySpec){&m, 1, false});
  CHECK(view && datafriend_view_get_checked(view, 7, &n, &v) == DF_OK && datafriend_equal_values(v, datafriend_int(3)));
  CHECK(datafriend_view_get_checked(view, 7, &wrong, &v) == DF_ERROR && !datafriend_value_type(v));
  datafriend_view_release(view);
  CHECK(!datafriend_set_checked(&e, 7, &n, datafriend_bool(false)) && e.failed);
  datafriend_edit_clear(&e);
  CHECK(!datafriend_unset_checked(&e, 7, &remote) && e.failed);
  datafriend_edit_clear(&e);
  CHECK(datafriend_unset_checked(&e, 7, &n) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_get_checked(s, 7, &n, &v) == DF_ABSENT);
  DatafriendProducer p = datafriend_producer_begin(s, &e, 60);
  CHECK(!datafriend_producer_set_checked(p, 7, &n, datafriend_bool(true)) && e.failed);
  datafriend_edit_clear(&e);
  DatafriendOwnedValue pair = datafriend_add(datafriend_int(1), datafriend_int(2));
  p = datafriend_producer_begin(s, &e, 60);
  CHECK(!datafriend_producer_set_checked(p, 7, &n, datafriend_borrow(&pair)) && e.failed);
  datafriend_value_release(&pair);
  datafriend_edit_clear(&e);
  p = datafriend_producer_begin(s, &e, 60);
  CHECK(datafriend_producer_set_checked(p, 7, &n, datafriend_int(8)) && datafriend_producer_apply(p));
  CHECK(datafriend_edit_apply(s, &e) == DF_OK && datafriend_get(s, 7, n.id, &v) == DF_OK);
  CHECK(datafriend_equal_values(v, datafriend_int(8)));
  CHECK(datafriend_producer_apply(datafriend_producer_begin(s, &e, 60)) && datafriend_edit_apply(s, &e) == DF_OK);
  CHECK(datafriend_get_checked(s, 7, &n, &v) == DF_ABSENT);
  datafriend_edit_free(&e);
}
static void edits(void) {
  char path[] = "/tmp/datafriend-owned-XXXXXX";
  CHECK(mkdtemp(path));
  DatafriendOptions options = {path, "tags", DF_BUFFERED, 1 << 24};
  DatafriendBuffer error = {0};
  DatafriendDatabase *s = datafriend_database_open_scoped(&options, &error);
  CHECK(s);
  query_values(s);
  checked_access(s);
  DatafriendEdit a = {0}, b = {0};
  const DatafriendAttribute tags = {.id = 80, .type = df_reference, .cardinality = df_many};
  const DatafriendAttribute one = {.id = 81, .type = df_reference};
  DatafriendOwnedValue set = datafriend_union(datafriend_entity(UINT32_MAX), datafriend_entity(0));
  CHECK(s && datafriend_set_checked(&a, 5, &tags, datafriend_borrow(&set)));
  CHECK(datafriend_set_checked(&b, 6, &tags, datafriend_borrow(&set)));
  CHECK(!a.size && !b.size); /* Both edits retain the root until apply. */
  CHECK(datafriend_insert(&set, datafriend_entity(42)) && datafriend_erase(&set, datafriend_entity(0)));
  datafriend_value_release(&set);
  CHECK(datafriend_ensure_attribute(&a, s, one) && datafriend_ensure_attribute(&a, s, tags));
  CHECK(datafriend_edit_apply(s, &a) == DF_OK && datafriend_edit_apply(s, &b) == DF_OK);
  set = datafriend_union(datafriend_entity(0), datafriend_entity(UINT32_MAX));
  DatafriendMatch match = {datafriend_entity(5), tags.id, datafriend_borrow(&set), true};
  DatafriendView *view = datafriend_query_once(s, (DatafriendQuerySpec){&match, 1, false});
  datafriend_value_release(&set);
  DatafriendBorrowedValue v, w;
  CHECK(view && datafriend_view_get_checked(view, 5, &tags, &v) == DF_OK && datafriend_value_count(v) == 2);
  CHECK(datafriend_contains(v, datafriend_entity(0)) && datafriend_contains(v, datafriend_entity(UINT32_MAX)));
  CHECK(datafriend_view_get(view, 6, tags.id, &w) == DF_ABSENT && datafriend_is_empty(w));
  CHECK(datafriend_get(s, 6, tags.id, &w) == DF_OK && datafriend_equal_values(v, w));
  DatafriendOwnedValue keep = datafriend_value_retain(v);
  DatafriendOwnedValue packed = datafriend_value_retain(v);
  CHECK(datafriend_insert(&packed, datafriend_entity(42)) && !datafriend_contains(v, datafriend_entity(42)));
  CHECK(datafriend_erase(&packed, datafriend_entity(42)) && datafriend_equal_values(datafriend_borrow(&packed), v));
  datafriend_value_release(&packed);
  CHECK(datafriend_set(&b, 9, tags.id, datafriend_borrow(&keep)) && datafriend_edit_apply(s, &b) == DF_OK);
  DatafriendOwnedValue next = datafriend_add(v, datafriend_entity(42));
  CHECK(datafriend_set_checked(&a, 5, &tags, datafriend_borrow(&next)));
  CHECK(datafriend_set(&a, 6, tags.id, v));
  datafriend_view_release(view);
  datafriend_value_release(&next);
  CHECK(datafriend_edit_apply(s, &a) == DF_OK);
  CHECK(datafriend_database_close(s, &error) == DF_OK);
  CHECK(datafriend_value_count(datafriend_borrow(&keep)) == 2 && !datafriend_contains(datafriend_borrow(&keep), datafriend_entity(42)));
  s = datafriend_database_open_scoped(&options, &error);
  CHECK(s && datafriend_get(s, 5, tags.id, &v) == DF_OK && datafriend_contains(v, datafriend_entity(42)));
  CHECK(datafriend_value_count(v) == 3);
  DatafriendSlice wire = datafriend_borrow_encoded(v);
  CHECK(datafriend_equal_values(v, datafriend_encoded(wire.data, wire.size)));
  uint8_t malformed[29];
  CHECK(wire.size == sizeof malformed);
  memcpy(malformed, wire.data, sizeof malformed);
  memcpy(malformed + 5, malformed + 13, 8);
  CHECK(!datafriend_value_type(datafriend_encoded(malformed, sizeof malformed)));
  CHECK(datafriend_set(&a, 5, one.id, v) && datafriend_edit_apply(s, &a) == DF_ERROR);
  CHECK(datafriend_set(&a, datafriend_attribute_entity(s, tags.id), DF_ATTRIBUTE_CARDINALITY, datafriend_int(df_one)));
  CHECK(datafriend_edit_apply(s, &a) == DF_ERROR);
  CHECK(datafriend_set(&a, 5, tags.id, datafriend_entity(1)));
  DatafriendOwnedValue bad = datafriend_union(datafriend_int(1), datafriend_entity(1));
  CHECK(!datafriend_set(&a, 6, tags.id, datafriend_borrow(&bad)) && datafriend_edit_apply(s, &a) == DF_ERROR);
  CHECK(datafriend_get(s, 5, tags.id, &v) == DF_OK && datafriend_value_count(v) == 3);
  next = datafriend_remove(v, datafriend_entity(42));
  CHECK(datafriend_equal_values(datafriend_borrow(&next), datafriend_borrow(&keep)));
  CHECK(datafriend_set(&a, 5, tags.id, datafriend_borrow(&next)));
  CHECK(datafriend_edit_retract(&a, 5, tags.id, datafriend_borrow(&keep)));
  datafriend_value_release(&keep);
  DatafriendEditTrace trace = {0};
  CHECK(datafriend_edit_apply_traced(s, &a, &trace) == DF_OK && trace.count == 1 && trace.writes[0].item == 1);
  CHECK(datafriend_get(s, 5, tags.id, &v) == DF_ABSENT && datafriend_is_empty(v));
  CHECK(datafriend_set(&b, 5, tags.id, datafriend_borrow(&next)));
  datafriend_edit_clear(&b);
  datafriend_edit_free(&b);
  CHECK(datafriend_set(&b, 5, tags.id, datafriend_borrow(&next)));
  datafriend_test_allocation_failure(0);
  CHECK(datafriend_edit_apply(s, &b) == DF_ERROR);
  datafriend_test_allocation_failure(-1);
  CHECK(datafriend_get(s, 5, tags.id, &v) == DF_ABSENT && datafriend_is_empty(v));
  CHECK(datafriend_set(&b, 5, tags.id, datafriend_borrow(&next)));
  datafriend_edit_free(&b);
  replace(&next, datafriend_remove(datafriend_borrow(&next), datafriend_entity(0)));
  CHECK(datafriend_equal_values(datafriend_borrow(&next), datafriend_entity(UINT32_MAX)));
  replace(&next, datafriend_remove(datafriend_borrow(&next), datafriend_entity(UINT32_MAX)));
  CHECK(datafriend_is_empty(datafriend_borrow(&next)) && datafriend_set_checked(&a, 6, &tags, datafriend_borrow(&next)));
  datafriend_value_release(&next);
  CHECK(datafriend_edit_apply(s, &a) == DF_OK && datafriend_get(s, 6, tags.id, &v) == DF_ABSENT);
  datafriend_edit_free(&a);
  CHECK(datafriend_database_close(s, &error) == DF_OK);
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
  owned_updates();
  algebra();
  edits();
  puts("PASS eager set values, snapshots and edit ownership");
  return 0;
}
