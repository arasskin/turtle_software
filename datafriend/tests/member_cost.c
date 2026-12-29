/* Run a release build of this executable with and without DATAFRIEND_MEMBER_IDS.
 * Report packet sizes and CPU work separately. Peers start with the same set. */
#include "test_support.h"
#include <time.h>

static df_store *open_peer(char *path) {
  df_store *s = open_options(path, DF_BUFFERED, 1 << 27, "cost", true);
  df_edit edit = {0};
  require(df_edit_set(&edit, 99, DF_ATTRIBUTE_TYPE, df_int(df_integer_value)) &&
          df_edit_set(&edit, 99, DF_ATTRIBUTE_CARDINALITY, df_int(df_many)) &&
          df_edit_set(&edit, 99, DF_ATTRIBUTE_DISTRIBUTION, df_int(df_published)) &&
          df_edit_apply(s, &edit) == DF_OK, "schema");
  df_edit_free(&edit);
  return s;
}
static void measure(int n) {
  char *path = directory(), *peer_path = directory();
  df_store *s = open_peer(path), *peer = open_peer(peer_path);
  df_owned_value base = df_value_retain(df_empty());
  for (int i = 0; i < n; ++i) {
    df_owned_value next = df_add(df_borrow(&base), df_int(2 * i));
    df_value_release(&base);
    base = next;
  }
  df_edit edit = {0};
  require(df_edit_set(&edit, 1, 99, df_borrow(&base)) && df_edit_apply(s, &edit) == DF_OK &&
          df_edit_set(&edit, 1, 99, df_borrow(&base)) && df_edit_apply(peer, &edit) == DF_OK,
          "seed");
  df_value_release(&base);
  df_track(s);
  const int rounds = 20;
  size_t bytes[2] = {0};
  double update = 0, encode = 0, apply = 0;
  for (int i = 0; i < rounds; ++i) {
    uint64_t revision = df_revision(s);
    df_value before;
    df_value middle = df_int(n | 1);
    clock_t start = clock();
    require(df_store_get(s, 1, 99, &before) == DF_OK, "read");
    df_owned_value next = i % 2 ? df_remove(before, middle) : df_add(before, middle);
    require(df_edit_set(&edit, 1, 99, df_borrow(&next)) &&
            df_edit_apply(s, &edit) == DF_OK, "change");
    df_value_release(&next);
    clock_t committed = clock();
    df_buffer delta = {0}, reply = {0};
    require(df_delta(s, revision, &delta) == 0, "delta");
    clock_t sent = clock();
    require(df_apply_delta(peer, delta.data, delta.size, &reply) == 0, "apply");
    clock_t end = clock();
    bytes[i % 2] = delta.size;
#ifdef LB_MEMBER_IDS
    require(delta.size == (size_t)(i % 2 ? 29 : 42), "one member per packet");
#endif
    df_value after;
    require(df_store_get(peer, 1, 99, &after) == DF_OK &&
            df_value_count(after) == (size_t)(n + 1 - i % 2) &&
            df_contains(after, middle) == !(i % 2), "replica contents");
    update += committed - start;
    encode += sent - committed;
    apply += end - sent;
    df_free(delta.data);
    df_free(reply.data);
  }
  double us = 1e6 / CLOCKS_PER_SEC / rounds;
  printf("%6d  %8zu  %8zu  %10.1f  %10.1f  %10.1f\n", n, bytes[0], bytes[1],
         update * us, encode * us, apply * us);
  df_edit_free(&edit);
  close_store(s);
  close_store(peer);
  peer = open_peer(peer_path);
  df_value after;
  require(df_store_get(peer, 1, 99, &after) == DF_OK &&
          df_value_count(after) == (size_t)n, "reopened cardinality");
  close_store(peer);
}
int main(void) {
  puts(" count   add (B)   del (B)   edit (us)  delta (us)  apply (us)");
  measure(32);
  measure(1024);
  measure(8188);
#ifdef LB_MEMBER_IDS
  measure(16384);
#endif
  cleanup();
}
