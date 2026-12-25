// Read the literal subset of a df_match initializer. No compiler, preprocessor,
// function calls or name resolution outside this allowlist.
#import <Foundation/Foundation.h>
#include "datafriend/borrow.h"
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
static bool term(Parser *q, bool subject, df_match_term *out) {
  int64_t n;
  bool var = take(q, "df_var");
  if (var || take(q, "df_id")) {
    if (!take(q, "(") || !number(q, &n) || n < 0 || n > (var ? 63 : UINT32_MAX) || !take(q, ")"))
      return false;
    *out = var ? df_var((int)n) : df_id((uint32_t)n);
    return true;
  }
  if (subject || !take(q, "df_const") || !take(q, "("))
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
    *out = df_const(df_string_z(s));
  } else {
    bool integer = take(q, "df_int");
    if ((!integer && !take(q, "df_entity")) || !take(q, "(") || !number(q, &n))
      return false;
    if (!integer && (n < 0 || n > UINT32_MAX))
      return false;
    *out = df_const(integer ? df_int(n) : df_entity((uint32_t)n));
  }
  return take(q, ")") && take(q, ")");
}
// Require the same attribute grants for predicates as for projected facts.
// The extra host-owned clause restricts each subject before it can affect a match.
static bool clause(Parser *q, df_match *m) {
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
static bool sameSubject(df_match_term a, df_match_term b) {
  uint32_t x, y;
  return a.variable == b.variable && (a.variable >= 0 ||
      (df_value_entity(a.value, &x) == DF_OK && df_value_entity(b.value, &y) == DF_OK && x == y));
}
static int runQuery(df_store *s, char *input) {
  Parser q = {.p = input};
  df_match clauses[32] = {0};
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
    clauses[n++] = (df_match){clauses[i].entity, SAMPLE_GRANT, df_const(df_bool(true)), false};
  }
  df_view *v = df_query_once(s, (df_query_spec){clauses, n, false});
  if (!v)
    return 2;
  NSMutableArray *facts = [NSMutableArray array];
  for (size_t i = 0; i < df_view_size(v); i++) {
    uint64_t k;
    df_view_at(v, i, &k);
    unsigned e = k >> 32, a = (unsigned)k;
    df_value raw; df_slice text;
    int64_t number;
    id value = nil;
    NSString *name = a == SOURCE      ? @"source"
                     : a == TITLE     ? @"title"
                     : a == POINTER_X ? @"pointer_x"
                                      : nil;
    if (name && df_view_get(v, e, a, &raw) == DF_OK) {
      if (df_value_text(raw, &text) == DF_OK)
        value = [[NSString alloc] initWithBytes:text.data
                                         length:text.size
                                       encoding:NSUTF8StringEncoding];
      else if (df_value_int(raw, &number) == DF_OK)
        value = @(number);
    }
    if (!value) {
      df_view_release(v);
      return 1;
    }
    [facts addObject:@{@"entity" : @(e), @"attribute" : name, @"value" : value}];
  }
  df_view_release(v);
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
    df_store *s = sampleStore(dir);
    // Only the test host writes SAMPLE_GRANT. Another entity has visible attribute
    // names but must affect neither projections nor non-projecting joins.
    set(s, 0, SAMPLE_GRANT, df_bool(true));
    set(s, 42, SAMPLE_GRANT, df_bool(true));
    set(s, 43, TITLE, df_string_z("Hidden"));
    set(s, 43, SOURCE, df_string_z("private"));
    int rc = runQuery(s, input);
    if (rc == 2)
      fprintf(stderr, "Unsupported, disallowed or invalid df_match query.\n");
    closeSample(s, dir);
    return rc;
  }
}
