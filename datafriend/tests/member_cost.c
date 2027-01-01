/* Run a release build of this executable with and without DATAFRIEND_MEMBER_IDS.
 * Report packet sizes and CPU work separately. Peers start with the same set. */
#include "test_support.h"
#include <time.h>

static DatafriendDatabase *open_peer(char *path) {
  DatafriendDatabase *s = open_options(path, DF_BUFFERED, 1 << 27, "cost", true);
  DatafriendEdit edit = {0};
  REQUIRE(datafriend_set(&edit, 99, DF_ATTRIBUTE_TYPE, datafriend_int(df_integer_value)) &&
          datafriend_set(&edit, 99, DF_ATTRIBUTE_CARDINALITY, datafriend_int(df_many)) &&
          datafriend_set(&edit, 99, DF_ATTRIBUTE_DISTRIBUTION, datafriend_int(df_published)) &&
          datafriend_edit_apply(s, &edit) == DF_OK, "schema");
  datafriend_edit_free(&edit);
  return s;
}
static void measure(int n) {
  char *path = directory(), *peer_path = directory();
  DatafriendDatabase *s = open_peer(path), *peer = open_peer(peer_path);
  DatafriendOwnedValue base = datafriend_value_retain(datafriend_empty());
  for (int i = 0; i < n; ++i) {
    DatafriendOwnedValue next = datafriend_add(datafriend_borrow(&base), datafriend_int(2 * i));
    datafriend_value_release(&base);
    base = next;
  }
  DatafriendEdit edit = {0};
  REQUIRE(datafriend_set(&edit, 1, 99, datafriend_borrow(&base)) && datafriend_edit_apply(s, &edit) == DF_OK &&
          datafriend_set(&edit, 1, 99, datafriend_borrow(&base)) && datafriend_edit_apply(peer, &edit) == DF_OK,
          "seed");
  datafriend_value_release(&base);
  datafriend_track(s);
  const int rounds = 20;
  size_t bytes[2] = {0};
  double update = 0, encode = 0, apply = 0;
  for (int i = 0; i < rounds; ++i) {
    uint64_t revision = datafriend_revision(s);
    DatafriendValue before;
    DatafriendValue middle = datafriend_int(n | 1);
    clock_t start = clock();
    REQUIRE(datafriend_get(s, 1, 99, &before) == DF_OK, "read");
    DatafriendOwnedValue next = i % 2 ? datafriend_remove(before, middle) : datafriend_add(before, middle);
    REQUIRE(datafriend_set(&edit, 1, 99, datafriend_borrow(&next)) &&
            datafriend_edit_apply(s, &edit) == DF_OK, "change");
    datafriend_value_release(&next);
    clock_t committed = clock();
    DatafriendBuffer delta = {0}, reply = {0};
    REQUIRE(datafriend_delta(s, revision, &delta) == 0, "delta");
    clock_t sent = clock();
    REQUIRE(datafriend_apply_delta(peer, delta.data, delta.size, &reply) == 0, "apply");
    clock_t end = clock();
    bytes[i % 2] = delta.size;
#ifdef LB_MEMBER_IDS
    REQUIRE(delta.size == (size_t)(i % 2 ? 29 : 42), "one member per packet");
#endif
    DatafriendValue after;
    REQUIRE(datafriend_get(peer, 1, 99, &after) == DF_OK &&
            datafriend_value_count(after) == (size_t)(n + 1 - i % 2) &&
            datafriend_contains(after, middle) == !(i % 2), "replica contents");
    update += committed - start;
    encode += sent - committed;
    apply += end - sent;
    datafriend_free(delta.data);
    datafriend_free(reply.data);
  }
  double us = 1e6 / CLOCKS_PER_SEC / rounds;
  printf("%6d  %8zu  %8zu  %10.1f  %10.1f  %10.1f\n", n, bytes[0], bytes[1],
         update * us, encode * us, apply * us);
  datafriend_edit_free(&edit);
  close_namespace(s);
  close_namespace(peer);
  peer = open_peer(peer_path);
  DatafriendValue after;
  REQUIRE(datafriend_get(peer, 1, 99, &after) == DF_OK &&
          datafriend_value_count(after) == (size_t)n, "reopened cardinality");
  close_namespace(peer);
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
