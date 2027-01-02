#include "fugue.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c)                                                                                        \
  do {                                                                                                  \
    if (!(c)) {                                                                                         \
      fprintf(stderr, "failed: %s at %d (random state %u)\n", #c, __LINE__, state);                     \
      abort();                                                                                          \
    }                                                                                                   \
  } while (0)
static uint32_t state = 42;
static uint32_t fugue_test_pick(uint32_t n) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state % n;
}
static void fugue_test_check_text(Fugue *d, const char *s) {
  char *out = fugue_text(d);
  if (!out || strcmp(s, out)) {
    fprintf(stderr, "expected [%s], got [%s]\n", s, out ? out : "incomplete");
    CHECK(0);
  }
  free(out);
}
typedef struct FugueTestEdit {
  size_t index, n;
  const char *s;
} FugueTestEdit;
static void fugue_test_two(const char *src, FugueTestEdit a, FugueTestEdit b, const char *expected) {
  Fugue *x = fugue_open(1, src), *y = fugue_open(2, src);
  FugueUpdate p = fugue_splice(x, a.index, a.n, a.s), q = fugue_splice(y, b.index, b.n, b.s);
  CHECK(fugue_receive(x, q));
  CHECK(fugue_receive(y, p));
  CHECK(fugue_receive(y, p));
  char *s = fugue_text(x);
  CHECK(s);
  fugue_test_check_text(y, s);
  if (expected) CHECK(!strcmp(s, expected));
  printf("%s -> %s\n", src, s);
  free(s);
  fugue_close(x);
  fugue_close(y);
}
static void fugue_test_delivery(void) {
  Fugue *x = fugue_open(1, "a"), *y = fugue_open(2, "a");
  FugueUpdate insert = fugue_splice(x, 1, 0, "bb");
  FugueUpdate del = fugue_splice(x, 0, 3, "");
  CHECK(fugue_receive(y, del));
  CHECK(fugue_receive(y, del));
  CHECK(!fugue_complete(y) && !fugue_text(y));
  CHECK(fugue_receive(y, insert));
  fugue_test_check_text(y, "");
  // Replay original writer's packets before continuing under its ID.
  Fugue *resume = fugue_open(1, "a");
  CHECK(fugue_receive(resume, insert));
  CHECK(fugue_receive(resume, del));
  FugueUpdate next = fugue_splice(resume, 0, 0, "ok");
  CHECK(fugue_receive(y, next));
  fugue_test_check_text(y, "ok");
  Fugue *collision = fugue_open(1, "a");
  CHECK(!fugue_receive(y, fugue_splice(collision, 1, 0, "different")));
  fugue_test_check_text(y, "ok");
  fugue_close(collision);
  fugue_close(resume);
  fugue_close(x);
  fugue_close(y);
}
static void fugue_test_examples(void) {
  fugue_test_two("1 + 2", (FugueTestEdit){1, 0, "0"}, (FugueTestEdit){5, 0, "0"}, "10 + 20");
  fugue_test_two("return 1;", (FugueTestEdit){8, 0, "0"}, (FugueTestEdit){8, 0, "0"}, "return 100;");
  fugue_test_two("return 1;", (FugueTestEdit){7, 1, "2"}, (FugueTestEdit){7, 1, "3"}, "return 23;");
  fugue_test_two("1 + 2", (FugueTestEdit){1, 0, "0"}, (FugueTestEdit){0, 5, "1 + 20"}, NULL);
  fugue_test_two("a🐢éz", (FugueTestEdit){1, 6, "tree"}, (FugueTestEdit){7, 0, "!"}, "atree!z");
  fugue_test_two("abc", (FugueTestEdit){0, 3, ""}, (FugueTestEdit){2, 0, "X"}, "X");
  fugue_test_two("", (FugueTestEdit){0, 0, "first"}, (FugueTestEdit){0, 0, "second"}, "firstsecond");
  Fugue *x = fugue_open(1, "();"), *y = fugue_open(2, "();");
  FugueUpdate p[3], q[3];
  for (int i = 0; i < 3; i++) {
    p[i] = fugue_splice(x, 1, 0, (char[]){(char)('a' + i), 0});
    q[i] = fugue_splice(y, 1, 0, (char[]){(char)('x' + i), 0});
  }
  for (int i = 2; i >= 0; i--) {
    CHECK(fugue_receive(x, q[i]));
    CHECK(fugue_receive(y, p[i]));
  }
  fugue_test_check_text(x, "(cbazyx);");
  fugue_test_check_text(y, "(cbazyx);");
  fugue_close(x);
  fugue_close(y);
  x = fugue_open(1, "");
  y = fugue_open(2, "");
  FugueUpdate chain[32];
  for (int i = 0; i < 32; i++) chain[i] = fugue_splice(x, i, 0, "X");
  for (int i = 31; i >= 0; i--) {
    CHECK(fugue_receive(y, chain[i]));
    CHECK(fugue_complete(y) == (i == 0));
  }
  fugue_test_check_text(y, "XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX");
  fugue_close(x);
  fugue_close(y);
  CHECK(!fugue_open(0, ""));
  CHECK(!fugue_open(1, "\xc0\x80"));
  x = fugue_open(1, "🐢");
  CHECK(!fugue_splice(x, 2, 0, "!").size);
  CHECK(!fugue_splice(x, 0, 2, "").size);
  CHECK(!fugue_splice(x, 0, 0, "\xf4\x90\x80\x80").size);
  CHECK(!fugue_splice(x, 0, 5, "").size);
  CHECK(!fugue_splice(x, 8, 0, "").size);
  fugue_test_check_text(x, "🐢");
  CHECK(fugue_splice(x, 0, 4, "é").size);
  fugue_test_check_text(x, "é");
  fugue_close(x);
}
static void fugue_test_shuffle(FugueUpdate *v, int n) {
  for (int i = n - 1; i > 0; i--) {
    int j = (int)fugue_test_pick(i + 1);
    FugueUpdate t = v[i];
    v[i] = v[j];
    v[j] = t;
  }
}
static FugueUpdate fugue_test_random_edit(Fugue *d) {
  char *s = fugue_text(d);
  CHECK(s);
  size_t n = strlen(s), at = fugue_test_pick((uint32_t)n + 1);
  while (at < n && ((unsigned char)s[at] & 192) == 128) at++;
  size_t end = at;
  if (fugue_test_pick(3)) {
    end += fugue_test_pick(9);
    if (end > n) end = n;
    while (end < n && ((unsigned char)s[end] & 192) == 128) end++;
  }
  const char *choices[] = {"a", "β", "🐢", "long", "abcde", "/", "😸x", "", "", ""};
  const char *ins = choices[fugue_test_pick(10)];
  if (at == end && !*ins) ins = "Z";
  int extra = at < n && fugue_test_pick(4) == 0;
  char *expected = malloc(n + strlen(ins) + 2);
  CHECK(expected);
  memcpy(expected, s, at);
  strcpy(expected + at, ins);
  strcpy(expected + at + strlen(ins), s + end);
  if (extra) strcat(expected, "!");
  FugueEdit edits[] = {{at, end - at, ins}, {n, 0, "!"}};
  FugueUpdate u = fugue_edit(d, edits, 1 + extra);
  CHECK(u.size);
  fugue_test_check_text(d, expected);
  free(expected);
  free(s);
  return u;
}
static void fugue_test_randomized(void) {
  enum { ACTORS = 3, ROUNDS = 5, EDITS = 8, N = ACTORS * ROUNDS * EDITS };
  const char *seed = fugue_test_pick(2) ? "int x = a + b; /* é */" : "";
  Fugue *docs[ACTORS];
  for (int a = 0; a < ACTORS; a++) docs[a] = fugue_open(a + 1, seed);
  FugueUpdate packets[N];
  int count = 0;
  for (int round = 0; round < ROUNDS; round++) {
    int start = count;
    for (int a = 0; a < ACTORS; a++) {
      if (a && fugue_test_pick(2))
        for (int j = start; j < count; j++) CHECK(fugue_receive(docs[a], packets[j]));
      for (int j = 0; j < EDITS; j++) packets[count++] = fugue_test_random_edit(docs[a]);
    }
    for (int a = 0; a < ACTORS; a++) {
      fugue_test_shuffle(packets + start, count - start);
      for (int j = start; j < count; j++) CHECK(fugue_receive(docs[a], packets[j]));
      CHECK(fugue_complete(docs[a]));
    }
    char *reference = fugue_text(docs[0]);
    for (int a = 1; a < ACTORS; a++) fugue_test_check_text(docs[a], reference);
    free(reference);
  }
  Fugue *late = fugue_open(9, seed);
  fugue_test_shuffle(packets, count);
  for (int i = 0; i < count; i++) CHECK(fugue_receive(late, packets[i]));
  char *reference = fugue_text(docs[0]);
  fugue_test_check_text(late, reference);
  free(reference);
  fugue_close(late);
  for (int a = 0; a < ACTORS; a++) fugue_close(docs[a]);
}
static void fugue_test_transactions(void) {
  const char *seed = "a🐢bcz";
  Fugue *a = fugue_open(1, seed), *b = fugue_open(2, seed);
  FugueEdit edits[] = {{0, 1, "A"}, {1, 4, "é"}, {5, 1, "B"}, {7, 1, ""}, {8, 0, "!"}};
  FugueUpdate packet = fugue_edit(a, edits, 5);
  CHECK(packet.size && fugue_update_count(a) == 1);
  fugue_test_check_text(a, "AéBc!");
  // A truncated deletion tail must never be interpreted as a valid insert.
  for (size_t i = 0; i < packet.size; i++) {
    CHECK(!fugue_receive(b, (FugueUpdate){packet.data, i}));
    CHECK(fugue_error(b) == FUGUE_INVALID);
    CHECK(!fugue_update_count(b));
    fugue_test_check_text(b, seed);
  }
  CHECK(fugue_receive(b, packet));
  CHECK(fugue_receive(b, packet));
  fugue_test_check_text(b, "AéBc!");
  FugueEdit more[] = {{1, 2, "🐢"}, {3, 2, "λ"}, {5, 1, "."}};
  FugueUpdate next = fugue_edit(b, more, 3);
  CHECK(next.size && fugue_receive(a, next));
  fugue_test_check_text(a, "A🐢λ.");
  // Save and restore the log in a different order and resume actor 2.
  Fugue *c = fugue_open(2, seed);
  CHECK(!fugue_update_at(a, 2).data);
  CHECK(fugue_receive(c, fugue_update_at(a, 1)) && !fugue_complete(c));
  CHECK(!fugue_splice(c, 0, 0, "?").size && fugue_error(c) == FUGUE_INCOMPLETE);
  CHECK(fugue_receive(c, fugue_update_at(a, 0)));
  fugue_close(a);
  fugue_test_check_text(c, "A🐢λ.");
  CHECK(fugue_receive(b, fugue_splice(c, 1, 6, "*")));
  fugue_test_check_text(b, "A*.");
  CHECK(fugue_update_count(b) == 3);
  FugueEdit invalid[] = {{0, 1, "X"}, {2, 0, "\xc0\x81"}};
  CHECK(!fugue_edit(b, invalid, 2).size);
  invalid[1] = (FugueEdit){0, 0, "X"};
  CHECK(!fugue_edit(b, invalid, 2).size);
  invalid[0] = (FugueEdit){0, 2, ""};
  invalid[1] = (FugueEdit){1, 1, "x"};
  CHECK(!fugue_edit(b, invalid, 2).size);
  CHECK(!fugue_edit(b, NULL, 0).size);
  CHECK(!fugue_splice(b, 0, 1, NULL).size);
  CHECK(fugue_update_count(b) == 3);
  fugue_test_check_text(b, "A*.");
  fugue_close(b);
  fugue_close(c);
}
static void fugue_test_malformed(void) {
  // Version, actor, sequence, inserted runs, removed bytes, records.
  const uint8_t bad[][16] = {
      {2, 1, 1, 1, 0, 0, 0, 0, 0, 1, 'a'},                                  // version
      {1, 1, 1, 1, 0, 0, 0, 0, 0, 1, 0},                                    // NUL
      {1, 1, 1, 1, 0, 1, 1, 0, 0, 1, 'a'},                                  // self reference
      {1, 1, 1, 1, 0, 0, 1, 0, 2, 1, 'a'},                                  // beyond seed
      {1, 1, 1, 1, 0, 0, 1, 0, 0, 1, 0xff}, {1, 1, 1, 0, 1, 0, 1, 0, 1, 1}, // delete past seed
  };
  Fugue *d = fugue_open(2, "s");
  for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
    CHECK(!fugue_receive(d, (FugueUpdate){bad[i], i == 5 ? 10 : 11}));
    CHECK(fugue_error(d) == FUGUE_INVALID);
  }
  uint8_t noncanonical[] = {1, 129, 0, 1, 1, 0, 0, 0, 0, 0, 1, 'x'};
  CHECK(!fugue_receive(d, (FugueUpdate){noncanonical, sizeof(noncanonical)}));
  uint8_t overflow[] = {1, 255, 255, 255, 255, 255, 255, 255, 255, 255, 2, 1, 1, 0, 0, 0, 0, 0, 1, 'x'};
  CHECK(!fugue_receive(d, (FugueUpdate){overflow, sizeof(overflow)}));
  // Deferred validation rejects a bad anchor without consuming its ID.
  uint8_t deferred[] = {1, 1, 2, 1, 0, 1, 1, 0, 4, 1, 'x'};
  CHECK(fugue_receive(d, (FugueUpdate){deferred, sizeof(deferred)}));
  CHECK(!fugue_complete(d));
  Fugue *w = fugue_open(1, "s");
  CHECK(fugue_receive(d, fugue_splice(w, 1, 0, "a")));
  CHECK(fugue_rejected(d) == 1 && fugue_complete(d));
  fugue_test_check_text(d, "sa");
  CHECK(fugue_receive(d, fugue_splice(w, 2, 0, "x")));
  fugue_test_check_text(d, "sax");
  deferred[8] = 1;
  deferred[10] = 'z';
  CHECK(!fugue_receive(d, (FugueUpdate){deferred, sizeof(deferred)}));
  CHECK(fugue_error(d) == FUGUE_CONFLICT);
  fugue_test_check_text(d, "sax");
  fugue_close(w);
  fugue_close(d);
}
static void fugue_test_limits(void) {
  Fugue *a = fugue_open(UINT64_MAX, "");
  FugueUpdate one = fugue_splice(a, 0, 0, "1"), two = fugue_splice(a, 1, 0, "2");
  FugueUpdate three = fugue_splice(a, 2, 0, "3");
  Fugue *b = fugue_open_with_limits(2, "", (FugueLimits){.pending = 1});
  CHECK(fugue_receive(b, three) && fugue_receive(b, three));
  CHECK(!fugue_receive(b, two) && fugue_error(b) == FUGUE_LIMIT);
  CHECK(fugue_receive(b, one) && fugue_receive(b, two));
  fugue_test_check_text(b, "123");
  fugue_close(b);
  b = fugue_open_with_limits(2, "", (FugueLimits){.packet = one.size - 1});
  CHECK(!fugue_receive(b, one) && fugue_error(b) == FUGUE_LIMIT);
  CHECK(!fugue_splice(b, 0, 0, "0123456789abcdef").data && fugue_error(b) == FUGUE_LIMIT);
  CHECK(fugue_splice(b, 0, 0, "1").data);
  fugue_close(b);
  CHECK(!fugue_open_with_limits(2, "", (FugueLimits){.memory = 1}));
  b = fugue_open_with_limits(2, "", (FugueLimits){.memory = 16384});
  CHECK(b);
  for (size_t i = 0; i < 512; i++) {
    if (fugue_splice(b, i, 0, "a").data) continue;
    CHECK(i && fugue_error(b) == FUGUE_LIMIT);
    char *s = fugue_text(b);
    CHECK(s && strlen(s) == i && fugue_update_count(b) == i);
    free(s);
    break;
  }
  CHECK(fugue_memory(b) <= 16384 && fugue_update_count(b) < 512);
  fugue_close(a);
  fugue_close(b);
}
static void fugue_test_reversed(void) {
  enum { N = 16384 };
  Fugue *a = fugue_open(1, ""), *b = fugue_open(2, "");
  for (int i = 0; i < N; i++) CHECK(fugue_splice(a, i, 0, "x").size);
  for (int i = N; i > 0; i--) CHECK(fugue_receive(b, fugue_update_at(a, i - 1)));
  fugue_close(a);
  char *s = fugue_text(b);
  CHECK(s && strlen(s) == N && fugue_update_count(b) == N);
  free(s);
  CHECK(fugue_splice(b, 0, N, "done").size);
  fugue_test_check_text(b, "done");
  fugue_close(b);
}

int main(int argc, char **argv) {
  int n = argc > 1 ? atoi(argv[1]) : 200;
  fugue_test_transactions();
  fugue_test_malformed();
  fugue_test_limits();
  fugue_test_reversed();
  fugue_test_delivery();
  fugue_test_examples();
  for (int i = 0; i < n; i++) fugue_test_randomized();
  printf("ok: %d schedules, %d randomized transactions\n", n, n * 120);
  return 0;
}
