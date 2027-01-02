#define _POSIX_C_SOURCE 200809L
#include "fugue.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define CHECK(c)                                                                                        \
  do {                                                                                                  \
    if (!(c)) {                                                                                         \
      fprintf(stderr, "%d: %s\n", __LINE__, #c);                                                        \
      abort();                                                                                          \
    }                                                                                                   \
  } while (0)
static double fugue_test_now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec + t.tv_nsec * 1e-9;
}
typedef struct FugueTestEdit {
  size_t p, n;
  const char *s;
} FugueTestEdit;
static void fugue_test_check_text(Fugue *d, const char *expected) {
  char *s = fugue_text(d);
  CHECK(s && !strcmp(s, expected));
  free(s);
}
static void fugue_test_run(const char *source, int typing, size_t count, int round) {
  size_t size = strlen(source), n = size, at = 0;
  char *text = malloc(size + count + 1);
  FugueTestEdit *edits = calloc(count, sizeof(*edits));
  FugueUpdate *wire = calloc(count, sizeof(*wire));
  CHECK(text && wire && edits);
  strcpy(text, source);
  for (size_t i = 0; i < count; i++) {
    FugueTestEdit e;
    if (typing) {
      if (i % 32 == 0) at = (i * 7919 + n / 2) % n;
      if (i % 32 >= 28)
        e = (FugueTestEdit){--at, 1, ""};
      else
        e = (FugueTestEdit){at++, 0, "x"};
    } else {
      size_t p = (i * 7919 + 51) % n;
      e = (FugueTestEdit){p, 1, text[p] == 'X' ? "Y" : "X"};
    }
    size_t added = strlen(e.s);
    memmove(text + e.p + added, text + e.p + e.n, n - e.p - e.n + 1);
    memcpy(text + e.p, e.s, added);
    n = n - e.n + added;
    edits[i] = e;
  }
  Fugue *w = fugue_open(2142123456u, source), *r = fugue_open(3182123456u, source);
  double start = fugue_test_now();
  for (size_t i = 0; i < count; i++) {
    FugueTestEdit e = edits[i];
    wire[i] = fugue_splice(w, e.p, e.n, e.s);
    CHECK(wire[i].size);
  }
  double local = fugue_test_now() - start;
  start = fugue_test_now();
  for (size_t i = 0; i < count; i++) CHECK(fugue_receive(r, wire[i]));
  double remote = fugue_test_now() - start;
  fugue_test_check_text(w, text);
  fugue_test_check_text(r, text);
  size_t bytes = 0;
  for (size_t i = 0; i < count; i++) bytes += wire[i].size;
  start = fugue_test_now();
  char *materialized = fugue_text(r);
  double flatten = fugue_test_now() - start;
  CHECK(!strcmp(materialized, text));
  free(materialized);
  printf("%zu,%s,%zu,%d,%.3f,%.3f,%zu,%zu,%.3f\n", size, typing ? "typing" : "scattered", count, round,
         local * 1e6 / count, remote * 1e6 / count, bytes, fugue_memory(r), flatten * 1e6);
  free(text);
  free(edits);
  free(wire);
  fugue_close(w);
  fugue_close(r);
}
int main(int argc, char **argv) {
  CHECK(argc == 3);
  printf(
      "source_bytes,trace,edits,round,edit_export_us,apply_us,delta_bytes,allocated_bytes,flatten_us\n");
  for (int file = 1; file <= 3; file++) {
    FILE *f = fopen(argv[file == 1 ? 1 : 2], "rb");
    CHECK(f);
    CHECK(!fseek(f, 0, SEEK_END));
    long size = ftell(f);
    CHECK(size > 0);
    rewind(f);
    int reps = file == 3 ? 16 : 1;
    char *data = calloc(reps * size + 1, 1);
    CHECK(data);
    CHECK(fread(data, 1, size, f) == (size_t)size);
    fclose(f);
    for (int i = 1; i < reps; i++) memcpy(data + i * size, data, size);
    for (size_t i = 0; i < (size_t)(reps * size); i++)
      CHECK((unsigned char)data[i] > 0 && (unsigned char)data[i] < 128);
    for (int round = 0; round < 5; round++) {
      for (int typing = 1; typing >= 0; typing--) {
        fugue_test_run(data, typing, 1024, round);
        if (file == 2) fugue_test_run(data, typing, 8192, round);
      }
    }
    free(data);
  }
}
