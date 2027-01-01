#import "../../datafriend_volume_channel.h"
#include <stdio.h>
#include <unistd.h>
int main(int argc, const char **argv) {
  @autoreleasepool {
    if (argc < 2 || argc > 4 || !getenv("GENESIS_LINK")) {
      fprintf(stderr, "Usage in a Genesis session: genesis list [namespace[/entity]] | read PATH | "
                      "put PATH [type] | remove PATH | query NAMESPACE | selection | reload [ID] | "
                      "workspace list | workspace create [TITLE] | screenshot [ID] | inspect [ID] FILE.png "
                      "| stage [NAMESPACE] | publish [NAMESPACE] | "
                      "rollback [NAMESPACE]\nSupply file contents or "
                      "df_match clauses on stdin.\n");
      return 2;
    }
    NSString *op = @(argv[1]), *path = argc >= 3 ? @(argv[2]) : @"";
    NSString *imagePath = nil;
    BOOL catalog = [op isEqual:@"workspace"];
    if (catalog) {
      if ([path isEqual:@"list"] && argc == 3)
        op = @"workspace-list";
      else if ([path isEqual:@"create"])
        op = @"workspace-create";
      else
        return 2;
      path = argc == 4 ? @(argv[3]) : @"";
    }
    if ([op isEqual:@"inspect"]) {
      if (argc < 3 || !getenv("GENESIS_NAMESPACE"))
        return 2;
      imagePath = @(argv[argc - 1]);
      path = argc == 4 ? path : @(getenv("GENESIS_NAMESPACE"));
      op = @"screenshot";
    }
    BOOL action =
        [@[ @"selection", @"reload", @"screenshot", @"stage", @"publish", @"rollback" ] containsObject:op];
    if (action) {
      if ((!imagePath && argc > 3) || (argc == 2 && !getenv("GENESIS_NAMESPACE")))
        return 2;
      if (argc == 2) {
        BOOL code = ![op isEqual:@"selection"] && ![op isEqual:@"screenshot"];
        const char *source = code ? getenv("GENESIS_SOURCE") : NULL;
        path = @(source && *source ? source : getenv("GENESIS_NAMESPACE"));
      }
      if (path.length &&
          [path rangeOfCharacterFromSet:NSCharacterSet.decimalDigitCharacterSet.invertedSet].location ==
              NSNotFound)
        path = [NSString
            stringWithFormat:@"w%@-%@", path,
                             [op isEqual:@"selection"] || [op isEqual:@"screenshot"] ? @"data" : @"source"];
      if (!imagePath && [op isEqual:@"screenshot"] && isatty(STDOUT_FILENO)) {
        fprintf(stderr, "Redirect the PNG to a file.\n");
        return 2;
      }
    }
    if (!catalog && !action && ![@[ @"list", @"read", @"put", @"remove", @"query" ] containsObject:op])
      return 2;
    NSMutableDictionary *q = [@{@"op" : op, @"path" : path} mutableCopy];
    if (imagePath) {
      q[@"data"] = [@"{datafriend_var(0), UI_DRAW, datafriend_var(1), DF_PULL},{datafriend_var(0), UI_PAINT_Z, datafriend_var(2), true},"
                     "{datafriend_var(0), UI_HIT, datafriend_var(3), true},{datafriend_var(0), UI_X, datafriend_var(4), true},"
                     "{datafriend_var(0), UI_Y, datafriend_var(5), true},{datafriend_var(0), UI_WIDTH, datafriend_var(6), true},"
                     "{datafriend_var(0), UI_HEIGHT, datafriend_var(7), true},{datafriend_var(0), UI_LABEL, datafriend_var(8), true},"
                     "{datafriend_var(0), UI_SUBJECT, datafriend_var(9), true}" dataUsingEncoding:NSUTF8StringEncoding];
    } else if ([op isEqual:@"selection"]) {
      op = @"query";
      q[@"op"] = op;
      q[@"data"] = [@"{datafriend_var(0), UI_INSPECTED, df_bool(true), false},"
                     "{datafriend_var(0), UI_LABEL, datafriend_var(1), true},{datafriend_var(0), UI_SUBJECT, datafriend_var(2), true},"
                     "{datafriend_var(0), UI_DRAW, datafriend_var(3), DF_PULL},{datafriend_var(0), UI_X, datafriend_var(4), true},"
                     "{datafriend_var(0), UI_Y, datafriend_var(5), true},{datafriend_var(0), UI_WIDTH, datafriend_var(6), true},"
                     "{datafriend_var(0), UI_HEIGHT, datafriend_var(7), true}" dataUsingEncoding:NSUTF8StringEncoding];
    } else if ([op isEqual:@"put"] || [op isEqual:@"query"]) {
      char data[65523];
      size_t n = fread(data, 1, sizeof data, stdin);
      if (n == sizeof data || ferror(stdin))
        return 2;
      q[@"data"] = [NSData dataWithBytes:data length:n];
      if (argc == 4)
        q[@"type"] = @(argv[3]);
    }
    NSDictionary *reply = datafriend_volume_request(@(getenv("GENESIS_LINK")), q);
    int status = [reply[@"error"] intValue];
    if (status) {
      fprintf(stderr, "genesis: %s: %s\n", path.UTF8String,
              [reply[@"diagnostic"] UTF8String] ?: strerror(status));
      return 1;
    }
    for (NSDictionary *item in reply[@"entries"])
      printf("%s%s\n", [item[@"name"] UTF8String], [item[@"dir"] boolValue] ? "/" : "");
    NSData *out = reply[@"data"];
    if (imagePath) {
      NSError *error = nil;
      NSData *png = reply[@"image"];
      if (!out || !png || ![png writeToFile:imagePath options:NSDataWritingWithoutOverwriting error:&error]) {
        fprintf(stderr, "genesis inspect: %s\n", error.localizedDescription.UTF8String ?: "missing snapshot");
        return 1;
      }
    }
    if (out && fwrite(out.bytes, 1, out.length, stdout) != out.length)
      return 1;
    if (catalog || imagePath || [op isEqual:@"query"])
      putchar('\n');
    return 0;
  }
}
