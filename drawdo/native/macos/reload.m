#import <AppKit/AppKit.h>
#include "mac.h"
#include "sokol/sokol_app.h"
#include "ui/snapshot.h"
#include <time.h>
#include <unistd.h>

/* The build directory belongs to one development session. No PID is signalled.
 * Only the app holding the launch token can acknowledge a request and quit. */
static NSString *base, *launch, *status;
static uint64_t next_poll;

static bool valid(NSString *token) {
  NSCharacterSet *hex = [NSCharacterSet characterSetWithCharactersInString:@"0123456789abcdef"];
  return token.length == 32 && [token rangeOfCharacterFromSet:hex.invertedSet].location == NSNotFound;
}
static NSString *path(NSString *name) { return [base stringByAppendingString:name]; }
static NSWindow *window(void) { return (__bridge NSWindow *)sapp_macos_get_window(); }

static void finished(void) {
  if (base)
    unlink(path(@"ready").fileSystemRepresentation);
}

void drawdo_mac_reload_start(df_store *store, bool (*accept)(uint32_t, uint32_t, df_slice)) {
  NSDictionary *env = NSProcessInfo.processInfo.environment;
  launch = env[@"DRAWDO_LAUNCH"];
  if (!valid(launch) || ![env[@"DRAWDO_SESSION"] isAbsolutePath])
    return;
  base = [env[@"DRAWDO_SESSION"] stringByAppendingPathComponent:@".drawdo-"];
  atexit(finished);
  status = @"cold";
  if (!env[@"DRAWDO_RESTORE"])
    return;
  status = @"fallback";
  FILE *file = fopen(path(launch).fileSystemRepresentation, "rb");
  if (!file)
    return;
  char frame[512];
  if (fgets(frame, sizeof(frame), file) && drawdo_snapshot_read(file, store, accept)) {
    [window() setFrameFromString:@(frame)];
    status = @"restored";
    unlink(path(launch).fileSystemRepresentation);
  }
  fclose(file);
}

static bool save(df_store *store, NSString *token) {
  if (df_store_flush(store) != DF_OK)
    return false;
  NSString *temp = path(@"writing");
  FILE *file = fopen(temp.fileSystemRepresentation, "wb");
  if (!file)
    return false;
  bool ok = fprintf(file, "%s\n", window().stringWithSavedFrame.UTF8String) > 0 &&
            drawdo_snapshot_write(file, store);
  if (!fclose(file) && ok && !rename(temp.fileSystemRepresentation, path(token).fileSystemRepresentation))
    return true;
  unlink(temp.fileSystemRepresentation);
  return false;
}

static bool report(NSString *name, NSString *token, NSString *state, uint64_t us) {
  NSString *record = [NSString stringWithFormat:@"%@ %@ %llu %d\n", token, state, us, getpid()];
  return [record writeToFile:path(name) atomically:YES encoding:NSUTF8StringEncoding error:nil];
}

void drawdo_mac_reload_frame(df_store *store, bool busy) {
  if (!base)
    return;
  uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1000;
  if (status) {
    if (report(@"ready", launch, status, now))
      status = nil;
    return;
  }
  if (busy || now < next_poll)
    return;
  next_poll = now + 50000;
  NSString *request = path(@"request");
  if (access(request.fileSystemRepresentation, F_OK))
    return;
  NSString *line = [NSString stringWithContentsOfFile:request encoding:NSUTF8StringEncoding error:nil];
  NSArray<NSString *> *fields = [line componentsSeparatedByString:@" "];
  if (fields.count != 4 || ![fields[0] isEqual:launch] || !valid(fields[1]) ||
      [fields[1] isEqual:launch] || fields[3].longLongValue < time(NULL))
    return;
  bool cold = [fields[2] isEqual:@"cold"];
  if (!cold && ![fields[2] isEqual:@"save"])
    return;
  bool ok = cold || save(store, fields[1]);
  if (report(@"saved", fields[1], ok ? @"saved" : @"failed", now) && ok) {
    next_poll = UINT64_MAX;
    sapp_quit();
  }
}
