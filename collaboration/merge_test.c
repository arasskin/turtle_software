// Probe the internal edit script without a database commit per trial.
#include "../collaboration_merge.c"
#include <stdio.h>
#define CHECK(x)                                                                                        \
  do {                                                                                                  \
    if (!(x)) {                                                                                         \
      fprintf(stderr, "failed %d: %s\n", __LINE__, #x);                                                 \
      abort();                                                                                          \
    }                                                                                                   \
  } while (0)

static uint32_t collaboration_test_random(void) {
  static uint32_t state = 62;
  state = state * 1664525u + 1013904223u;
  return state >> 8;
}
static void collaboration_test_string(char *out) {
  const char *alphabet[] = {"a", "b", "a", "é", "è", "🐢", "😃", "\n", " ", ";", "\r", "λ"};
  *out = 0;
  unsigned count = collaboration_test_random() % 30;
  for (unsigned i = 0; i < count; i++) strcat(out, alphabet[collaboration_test_random() % 12]);
}
static void collaboration_test_diff(const char *a, const char *b) {
  CollaborationChanges diff = {0};
  CHECK(collaboration_diff(a, b, &diff));
  size_t cursor = 0, w = 0;
  char *s = malloc(strlen(a) + strlen(b) + 1);
  CHECK(s);
  for (size_t i = 0; i < diff.count; i++) {
    CollaborationChange c = diff.items[i];
    CHECK(c.start >= cursor && c.end >= c.start && c.end <= strlen(a));
    CHECK(!i || c.start > cursor);
    CHECK(((unsigned char)a[c.start] & 192) != 128 && ((unsigned char)a[c.end] & 192) != 128);
    CHECK(((unsigned char)c.text[0] & 192) != 128 && ((unsigned char)c.text[c.size] & 192) != 128);
    memcpy(s + w, a + cursor, c.start - cursor);
    w += c.start - cursor;
    memcpy(s + w, c.text, c.size);
    w += c.size;
    cursor = c.end;
  }
  strcpy(s + w, a + cursor);
  CHECK(!strcmp(s, b));
  free(diff.items);
  free(s);
}
int main(void) {
  for (unsigned i = 0; i < 10000; i++) {
    char base[128], a[128], b[128];
    collaboration_test_string(base);
    collaboration_test_string(a);
    collaboration_test_string(b);
    collaboration_test_diff(base, a);
    char *x = NULL, *y = NULL;
    CollaborationResult r = collaboration_merge_text(base, a, b, &x, NULL);
    CHECK(r == collaboration_merge_text(base, b, a, &y, NULL));
    CHECK((r == COLLABORATION_OK && x && y && !strcmp(x, y) && fugue_valid_text(x)) ||
          (r == COLLABORATION_CONFLICT && !x && !y));
    free(x);
    free(y);
  }
  char a[4097], b[4097];
  memset(a, 'a', 4096);
  a[4096] = 0;
  memset(b, 'b', 4096);
  b[4096] = 0;
  collaboration_test_diff(a, b);
  puts("ok: 10000 random UTF-8 diffs and symmetric merges");
}
