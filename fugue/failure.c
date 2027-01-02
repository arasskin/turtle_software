// Exercise every allocation site without exposing test hooks in the public API.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t fugue_attempt, fugue_fail_at, fugue_live;
static void *fugue_test_malloc(size_t n) {
  if (++fugue_attempt == fugue_fail_at) return NULL;
  void *p = malloc(n);
  if (p) fugue_live++;
  return p;
}
static void fugue_test_free(void *p) {
  if (p) fugue_live--;
  free(p);
}
#define malloc fugue_test_malloc
#define free fugue_test_free
#include "../fugue.c"
#undef free
#undef malloc

#define CHECK(c)                                                                                        \
  do {                                                                                                  \
    if (!(c)) {                                                                                         \
      fprintf(stderr, "allocation %zu, failed %s at %d\n", fugue_fail_at, #c, __LINE__);                \
      abort();                                                                                          \
    }                                                                                                   \
  } while (0)
static void fugue_test_failures(void) {
  Fugue *a = fugue_open(1, "abc"), *b = fugue_open(2, "abc");
  if (!a || !b) goto close;
  char text[300];
  memset(text, 'x', sizeof(text) - 1);
  text[sizeof(text) - 1] = 0;
  for (size_t i = 0; i < 40; i++) {
    FugueUpdate u = fugue_splice(a, i, 0, i == 39 ? text : "x");
    if (!u.data) {
      CHECK(fugue_error(a) == FUGUE_NOMEM && fugue_update_count(a) == i);
      u = fugue_splice(a, i, 0, i == 39 ? text : "x");
      CHECK(u.data);
    }
  }
  for (size_t i = 40; i > 0; i--) {
    FugueUpdate u = fugue_update_at(a, i - 1);
    if (!fugue_receive(b, u)) {
      CHECK(fugue_error(b) == FUGUE_NOMEM && !fugue_update_count(b));
      CHECK(fugue_receive(b, u));
    }
  }
  CHECK(fugue_complete(b) && fugue_update_count(b) == 40);
  for (int i = 0; i < 2; i++) {
    Fugue *d = i ? a : b;
    char *s = fugue_text(d);
    if (!s) s = fugue_text(d);
    CHECK(s && strspn(s, "x") == 338 && !strcmp(s + 338, "abc"));
    fugue_test_free(s);
  }
close:
  fugue_close(a);
  fugue_close(b);
  CHECK(!fugue_live);
}
int main(void) {
  fugue_test_failures();
  size_t total = fugue_attempt;
  for (size_t i = 1; i <= total; i++) {
    fugue_attempt = 0;
    fugue_fail_at = i;
    fugue_test_failures();
  }
  printf("ok: %zu injected allocation failures\n", total);
}
