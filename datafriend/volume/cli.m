#import "channel.h"
#include <stdio.h>
#include <unistd.h>
int main(int argc, const char **argv) {
  @autoreleasepool {
    if (argc < 2 || argc > 4 || !getenv("GENESIS_LINK")) {
      fprintf(stderr, "Usage in a Genesis session: genesis list [namespace[/entity]] | read PATH | "
                      "put PATH [type] | remove PATH | query NAMESPACE | selection | reload | "
                      "screenshot\nSupply file contents or "
                      "df_match clauses on stdin.\n");
      return 2;
    }
    NSString *op = @(argv[1]), *path = argc >= 3 ? @(argv[2]) : @"";
    BOOL action = [@[ @"selection", @"reload", @"screenshot" ] containsObject:op];
    if (action) {
      if (argc > 3 || (argc == 2 && !getenv("GENESIS_NAMESPACE")))
        return 2;
      if (argc == 2)
        path = @(getenv("GENESIS_NAMESPACE"));
      if ([op isEqual:@"screenshot"] && isatty(STDOUT_FILENO)) {
        fprintf(stderr, "Redirect the PNG to a file.\n");
        return 2;
      }
    }
    if (!action && ![@[ @"list", @"read", @"put", @"remove", @"query" ] containsObject:op])
      return 2;
    NSMutableDictionary *q = [@{@"op" : op, @"path" : path} mutableCopy];
    if ([op isEqual:@"selection"]) {
      op = @"query";
      q[@"op"] = op;
      q[@"data"] =
          [@"{df_var(0), UI_INSPECTED, df_const(df_bool(true)), false},"
            "{df_var(0), UI_LABEL, df_var(1), true},{df_var(0), UI_SUBJECT, df_var(2), true},"
            "{df_var(0), UI_DRAW, df_var(3), true},{df_var(0), UI_X, df_var(4), true},"
            "{df_var(0), UI_Y, df_var(5), true},{df_var(0), UI_WIDTH, df_var(6), true},"
            "{df_var(0), UI_HEIGHT, df_var(7), true}" dataUsingEncoding:NSUTF8StringEncoding];
    } else if ([op isEqual:@"put"] || [op isEqual:@"query"]) {
      char data[65523];
      size_t n = fread(data, 1, sizeof data, stdin);
      if (n == sizeof data || ferror(stdin))
        return 2;
      q[@"data"] = [NSData dataWithBytes:data length:n];
      if (argc == 4)
        q[@"type"] = @(argv[3]);
    }
    NSDictionary *reply = DFRequest(@(getenv("GENESIS_LINK")), q);
    int status = [reply[@"error"] intValue];
    if (status) {
      fprintf(stderr, "genesis: %s: %s\n", path.UTF8String,
              [reply[@"diagnostic"] UTF8String] ?: strerror(status));
      return 1;
    }
    for (NSDictionary *item in reply[@"entries"])
      printf("%s%s\n", [item[@"name"] UTF8String], [item[@"dir"] boolValue] ? "/" : "");
    NSData *out = reply[@"data"];
    if (out && fwrite(out.bytes, 1, out.length, stdout) != out.length)
      return 1;
    if ([op isEqual:@"query"])
      putchar('\n');
    return 0;
  }
}
