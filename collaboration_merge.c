#include "collaboration_internal.h"
#include <stdlib.h>
#include <string.h>

// Byte coordinates in the common base. An equal run always contains whole
// UTF-8 scalars, even when two different characters share their first byte.
typedef struct CollaborationChange {
  size_t start, end, size;
  const char *text;
} CollaborationChange;
typedef struct CollaborationChanges {
  CollaborationChange *items;
  size_t count;
} CollaborationChanges;

static size_t collaboration_equal_scalar(const char *a, const char *b) {
  unsigned char c = (unsigned char)*a;
  if (*a != *b || (c & 192) == 128) return 0;
  size_t n = c < 128 ? 1 : c < 224 ? 2 : c < 240 ? 3 : 4;
  return memcmp(a, b, n) == 0 ? n : 0;
}

// Myers' shortest edit path, with a bounded trace. For very large rewrites
// keep the common prefix and suffix and conservatively replace the middle.
enum { COLLABORATION_DIFF_LIMIT = 2048 };
static bool collaboration_diff(const char *a, const char *b, CollaborationChanges *out) {
  size_t n = strlen(a), m = strlen(b), prefix = 0;
  if (n > INT32_MAX || m > INT32_MAX) return false;
  while (prefix < n && prefix < m && a[prefix] == b[prefix]) prefix++;
  if (prefix == n && prefix == m) return true;
  while (prefix && ((unsigned char)a[prefix] & 192) == 128) prefix--;
  while (n > prefix && m > prefix && a[n - 1] == b[m - 1]) {
    n--;
    m--;
  }
  while (((unsigned char)a[n] & 192) == 128) {
    n++;
    m++;
  }
  n -= prefix;
  m -= prefix;
  a += prefix;
  b += prefix;
  size_t delta = n > m ? n - m : m - n;
  int limit = (int)(n + m > COLLABORATION_DIFF_LIMIT ? COLLABORATION_DIFF_LIMIT : n + m);
  int *trace[COLLABORATION_DIFF_LIMIT + 1] = {0};
  bool ok = false;
  if (n && m && delta <= COLLABORATION_DIFF_LIMIT) {
    // Row d stores diagonals -d, -d+2, ..., d. Index i counts deletions.
    for (int d = 0; d <= limit; d++) {
      int *row = trace[d] = malloc(((size_t)d + 1) * sizeof(int));
      if (!row) goto done;
      for (int i = 0; i <= d; i++) {
        int k = 2 * i - d;
        int *prev = d ? trace[d - 1] : NULL;
        bool del = i && (i == d || prev[i - 1] >= prev[i]);
        int x = d ? (del ? prev[i - 1] + 1 : prev[i]) : 0;
        int y = x - k;
        while (x < (int)n && y < (int)m) {
          int step = (int)collaboration_equal_scalar(a + x, b + y);
          if (!step) break;
          x += step;
          y += step;
        }
        row[i] = x;
        if (x != (int)n || y != (int)m) continue;
        out->items = calloc((size_t)d, sizeof(*out->items));
        if (!out->items) goto done;
        for (int j = d; j > 0; j--) {
          prev = trace[j - 1];
          del = i && (i == j || prev[i - 1] >= prev[i]);
          if (del) i--;
          size_t left = (size_t)prev[i];
          size_t right = (size_t)(prev[i] - (2 * i - (j - 1)));
          CollaborationChange *last = out->count ? &out->items[out->count - 1] : NULL;
          if (last && last->start == prefix + left + del) {
            last->start = prefix + left;
            last->text = b + right;
            last->size += !del;
          } else {
            out->items[out->count++] =
                (CollaborationChange){prefix + left, prefix + left + del, !del, b + right};
          }
        }
        for (size_t j = 0; j < out->count / 2; j++) {
          size_t other = out->count - 1 - j;
          CollaborationChange t = out->items[j];
          out->items[j] = out->items[other];
          out->items[other] = t;
        }
        ok = true;
        goto done;
      }
    }
  }
  out->items = malloc(sizeof(*out->items));
  if (out->items) {
    out->items[0] = (CollaborationChange){prefix, prefix + n, m, b};
    out->count = 1;
    ok = true;
  }
done:
  for (int d = 0; d <= limit; d++) free(trace[d]);
  return ok;
}

bool collaboration_markers(const char *s) {
  while (s && *s) {
    if (!strncmp(s, "<<<<<<<", 7) || !strncmp(s, "|||||||", 7) || !strncmp(s, ">>>>>>>", 7) ||
        (!strncmp(s, "=======", 7) && (!s[7] || s[7] == '\n' || s[7] == '\r')))
      return true;
    s = strchr(s, '\n');
    if (s) s++;
  }
  return false;
}

static CollaborationResult collaboration_conflict(const char *base, const char *live,
                                                  const char *incoming, char **preview) {
  if (preview) {
    const char *blocks[] = {live, base, incoming};
    const char *markers[] = {"<<<<<<< live\n", "||||||| base\n", "=======\n", ">>>>>>> incoming\n"};
    char *s = malloc(strlen(live) + strlen(base) + strlen(incoming) + 80);
    if (!s) return COLLABORATION_STORAGE;
    *preview = s;
    for (size_t i = 0; i < 3; i++) {
      strcpy(s, markers[i]);
      s += strlen(markers[i]);
      size_t n = strlen(blocks[i]);
      memcpy(s, blocks[i], n);
      s += n;
      if (n && s[-1] != '\n') *s++ = '\n';
    }
    strcpy(s, markers[3]);
  }
  return COLLABORATION_CONFLICT;
}

CollaborationResult collaboration_merge_text(const char *base, const char *live, const char *incoming,
                                             char **merged, char **preview) {
  *merged = NULL;
  if (preview) *preview = NULL;
  const char *copy = NULL;
  if (!strcmp(base, live))
    copy = incoming;
  else if (!strcmp(base, incoming) || !strcmp(live, incoming))
    copy = live;
  if (copy) {
    *merged = malloc(strlen(copy) + 1);
    if (*merged) strcpy(*merged, copy);
    return *merged ? COLLABORATION_OK : COLLABORATION_STORAGE;
  }
  CollaborationChanges a = {0}, b = {0};
  CollaborationResult status = COLLABORATION_STORAGE;
  if (!collaboration_diff(base, live, &a) || !collaboration_diff(base, incoming, &b)) goto done;
  char *s = malloc(strlen(base) + strlen(live) + strlen(incoming) + 1);
  if (!s) goto done;
  size_t i = 0, j = 0, at = 0, w = 0;
  while (i < a.count || j < b.count) {
    CollaborationChange *x = i < a.count ? &a.items[i] : NULL;
    CollaborationChange *y = j < b.count ? &b.items[j] : NULL;
    if (x && y) {
      if (x->start == y->start && x->end == y->end && x->size == y->size &&
          !memcmp(x->text, y->text, x->size)) {
        j++;
        y = NULL;
      } else if (x->start == y->start || (x->start < y->end && y->start < x->end) ||
                 (x->end == y->start && y->start == y->end) ||
                 (y->end == x->start && x->start == x->end)) {
        free(s);
        status = collaboration_conflict(base, live, incoming, preview);
        goto done;
      }
    }
    CollaborationChange *change;
    if (!y || (x && x->start < y->start))
      change = &a.items[i++];
    else
      change = &b.items[j++];
    size_t gap = change->start - at;
    memcpy(s + w, base + at, gap);
    w += gap;
    memcpy(s + w, change->text, change->size);
    w += change->size;
    at = change->end;
  }
  strcpy(s + w, base + at);
  *merged = s;
  status = COLLABORATION_OK;
done:
  free(a.items);
  free(b.items);
  return status;
}

// The live edit and any associated facts (file base or version head) commit together.
CollaborationResult collaboration_patch(Collaboration *d, const char *live, const char *next,
                                        DatafriendEdit *edit) {
  CollaborationChanges changes = {0};
  if (!collaboration_diff(live, next, &changes)) return COLLABORATION_STORAGE;
  FugueEdit *edits = changes.count ? calloc(changes.count, sizeof(*edits)) : NULL;
  CollaborationResult status = COLLABORATION_STORAGE;
  if (changes.count && !edits) goto done;
  for (size_t i = 0; i < changes.count; i++) {
    CollaborationChange c = changes.items[i];
    char *s = malloc(c.size + 1);
    if (!s) goto done;
    memcpy(s, c.text, c.size);
    s[c.size] = 0;
    edits[i] = (FugueEdit){c.start, c.end - c.start, s};
  }
  status = collaboration_commit(d, edits, changes.count, edit);
done:
  if (edits)
    for (size_t i = 0; i < changes.count; i++) free((void *)edits[i].insert);
  free(edits);
  free(changes.items);
  return status;
}
