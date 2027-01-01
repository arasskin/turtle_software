// Read the literal subset of a DatafriendMatch initializer. No compiler, preprocessor,
// function calls or name resolution outside this allowlist.
#import <Foundation/Foundation.h>
#include "datafriend_borrow.h"
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "sample.h"

typedef struct {
  char *p;
} Parser;
static char *space(Parser *q) {
  while (isspace((unsigned char)*q->p))
    q->p++;
  return q->p;
}
static bool take(Parser *q, const char *s) {
  size_t n = strlen(s);
  if (strncmp(space(q), s, n))
    return false;
  if (isalpha((unsigned char)s[0]) && (isalnum((unsigned char)q->p[n]) || q->p[n] == '_'))
    return false;
  q->p += n;
  return true;
}
static bool number(Parser *q, int64_t *v) {
  char *end, *start = space(q);
  errno = 0;
  *v = strtoll(start, &end, 10);
  if (errno || end == start)
    return false;
  q->p = end;
  return true;
}
static bool term(Parser *q, bool subject, DatafriendValue *out) {
  int64_t n;
  bool var = take(q, "df_var");
  if (var || take(q, "df_entity")) {
    if (!take(q, "(") || !number(q, &n) || n < 0 || n > (var ? 63 : UINT32_MAX) || !take(q, ")"))
      return false;
    *out = var ? datafriend_var((int)n) : datafriend_entity((uint32_t)n);
    return true;
  }
  if (subject)
    return false;
  if (take(q, "df_string_z")) {
    if (!take(q, "(") || !take(q, "\""))
      return false;
    char *s = q->p, *p = s;
    while (*q->p && *q->p != '"') {
      char c = *q->p++;
      if (c == '\\') {
        c = *q->p++;
        if (c == 'n')
          c = '\n';
        else if (c == 't')
          c = '\t';
        else if (c != '"' && c != '\\')
          return false;
      }
      *p++ = c;
    }
    if (!*q->p)
      return false;
    q->p++;
    *p = 0;
    *out = datafriend_string_z(s);
  } else {
    if (!take(q, "df_int") || !take(q, "(") || !number(q, &n))
      return false;
    *out = datafriend_int(n);
  }
  return take(q, ")");
}
// Require the same attribute grants for predicates as for projected facts.
// The extra host-owned clause restricts each subject before it can affect a match.
static bool clause(Parser *q, DatafriendMatch *m) {
  if (!take(q, "{") || !term(q, true, &m->entity) || !take(q, ","))
    return false;
  if (take(q, "DF_LOCAL")) {
    if (!take(q, "|"))
      return false;
    if (take(q, "TITLE"))
      m->attribute = TITLE;
    else if (take(q, "SOURCE"))
      m->attribute = SOURCE;
    else
      return false;
  } else if (take(q, "POINTER_X"))
    m->attribute = POINTER_X;
  else
    return false;
  if (!take(q, ",") || !term(q, false, &m->value) || !take(q, ","))
    return false;
  if (take(q, "true"))
    m->project = true;
  else if (take(q, "false"))
    m->project = false;
  else
    return false;
  return take(q, "}");
}
static bool sameSubject(DatafriendValue a, DatafriendValue b) {
  uint32_t x, y;
  int variable = datafriend_var_index(a);
  return variable == datafriend_var_index(b) && (variable >= 0 ||
      (datafriend_value_entity(a, &x) == DF_OK && datafriend_value_entity(b, &y) == DF_OK && x == y));
}
static int runQuery(DatafriendDatabase *s, char *input) {
  Parser q = {.p = input};
  DatafriendMatch clauses[32] = {0};
  size_t n = 0;
  bool wrapped = take(&q, "df_match");
  if (wrapped) {
    if (!isalpha((unsigned char)*space(&q)) && *q.p != '_')
      return 2;
    while (isalnum((unsigned char)*q.p) || *q.p == '_')
      q.p++;
    if (!take(&q, "[") || !take(&q, "]") || !take(&q, "=") || !take(&q, "{"))
      return 2;
  }
  do {
    if (n == 32 || !clause(&q, &clauses[n]))
      return 2;
    n++;
  } while (take(&q, ",") && *space(&q) == '{');
  if (wrapped && (!take(&q, "}") || !take(&q, ";")))
    return 2;
  if (*space(&q))
    return 2;
  size_t requested = n;
  for (size_t i = 0; i < requested; i++) {
    bool seen = false;
    for (size_t j = 0; j < i; j++)
      seen |= sameSubject(clauses[i].entity, clauses[j].entity);
    if (seen)
      continue;
    if (n == 32)
      return 2;
    clauses[n++] = (DatafriendMatch){clauses[i].entity, SAMPLE_GRANT, datafriend_bool(true), false};
  }
  DatafriendView *v = datafriend_query_once(s, (DatafriendQuerySpec){clauses, n, false});
  if (!v)
    return 2;
  NSMutableArray *facts = [NSMutableArray array];
  for (size_t i = 0; i < datafriend_view_size(v); i++) {
    uint64_t k;
    datafriend_view_at(v, i, &k);
    unsigned e = k >> 32, a = (unsigned)k;
    DatafriendValue raw; DatafriendSlice text;
    int64_t number;
    id value = nil;
    NSString *name = a == SOURCE      ? @"source"
                     : a == TITLE     ? @"title"
                     : a == POINTER_X ? @"pointer_x"
                                      : nil;
    if (name && datafriend_view_get(v, e, a, &raw) == DF_OK) {
      if (datafriend_value_text(raw, &text) == DF_OK)
        value = [[NSString alloc] initWithBytes:text.data
                                         length:text.size
                                       encoding:NSUTF8StringEncoding];
      else if (datafriend_value_int(raw, &number) == DF_OK)
        value = @(number);
    }
    if (!value) {
      datafriend_view_release(v);
      return 1;
    }
    [facts addObject:@{@"entity" : @(e), @"attribute" : name, @"value" : value}];
  }
  datafriend_view_release(v);
  NSData *json = [NSJSONSerialization dataWithJSONObject:facts
                                                 options:NSJSONWritingSortedKeys
                                                   error:nil];
  if (!json)
    return 1;
  fwrite(json.bytes, 1, json.length, stdout);
  putchar('\n');
  return 0;
}
int main(void) {
  @autoreleasepool {
    char input[16385];
    size_t len = fread(input, 1, sizeof(input), stdin);
    if (!len || len == sizeof(input) || ferror(stdin) || memchr(input, 0, len))
      return 2;
    input[len] = 0;
    char dir[] = "/private/tmp/df-query.XXXXXX";
    DatafriendDatabase *s = sampleNamespace(dir);
    // Only the test host writes SAMPLE_GRANT. Another entity has visible attribute
    // names but must affect neither projections nor non-projecting joins.
    set(s, 0, SAMPLE_GRANT, datafriend_bool(true));
    set(s, 42, SAMPLE_GRANT, datafriend_bool(true));
    set(s, 43, TITLE, datafriend_string_z("Hidden"));
    set(s, 43, SOURCE, datafriend_string_z("private"));
    int rc = runQuery(s, input);
    if (rc == 2)
      fprintf(stderr, "Unsupported, disallowed or invalid df_match query.\n");
    closeSample(s, dir);
    return rc;
  }
}
