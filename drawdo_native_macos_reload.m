#import <AppKit/AppKit.h>
#include "drawdo_native_macos_mac.h"
#include "sokol/sokol_app.h"
#include "drawdo_ui_snapshot.h"
#include <time.h>
#include <unistd.h>

/* The build directory belongs to one development session. No PID is signalled.
 * Only the app holding the launch token can acknowledge a request and quit. */
static NSString *base, *launch, *status;
static uint64_t next_poll;

static bool drawdo_native_valid(NSString *token) {
  NSCharacterSet *hex = [NSCharacterSet characterSetWithCharactersInString:@"0123456789abcdef"];
  return token.length == 32 && [token rangeOfCharacterFromSet:hex.invertedSet].location == NSNotFound;
}
static NSString *drawdo_native_path(NSString *name) { return [base stringByAppendingString:name]; }
static NSWindow *drawdo_native_window(void) { return (__bridge NSWindow *)sapp_macos_get_window(); }

static void drawdo_native_finished(void) {
  if (base)
    unlink(drawdo_native_path(@"ready").fileSystemRepresentation);
}

void drawdo_native_mac_reload_start(DatafriendDatabase *ns, bool (*accept)(uint32_t, uint32_t, DatafriendSlice)) {
  NSDictionary *env = NSProcessInfo.processInfo.environment;
  launch = env[@"DRAWDO_LAUNCH"];
  if (!drawdo_native_valid(launch) || ![env[@"DRAWDO_SESSION"] isAbsolutePath])
    return;
  base = [env[@"DRAWDO_SESSION"] stringByAppendingPathComponent:@".drawdo-"];
  atexit(drawdo_native_finished);
  status = @"cold";
  if (!env[@"DRAWDO_RESTORE"])
    return;
  status = @"fallback";
  FILE *file = fopen(drawdo_native_path(launch).fileSystemRepresentation, "rb");
  if (!file)
    return;
  char frame[512];
  if (fgets(frame, sizeof(frame), file) && drawdo_ui_snapshot_read(file, ns, accept)) {
    [drawdo_native_window() setFrameFromString:@(frame)];
    status = @"restored";
    unlink(drawdo_native_path(launch).fileSystemRepresentation);
  }
  fclose(file);
}

static bool drawdo_native_save(DatafriendDatabase *ns, NSString *token) {
  if (datafriend_database_flush(ns) != DF_OK)
    return false;
  NSString *temp = drawdo_native_path(@"writing");
  FILE *file = fopen(temp.fileSystemRepresentation, "wb");
  if (!file)
    return false;
  bool ok = fprintf(file, "%s\n", drawdo_native_window().stringWithSavedFrame.UTF8String) > 0 &&
            drawdo_ui_snapshot_write(file, ns);
  if (!fclose(file) && ok && !rename(temp.fileSystemRepresentation, drawdo_native_path(token).fileSystemRepresentation))
    return true;
  unlink(temp.fileSystemRepresentation);
  return false;
}

static bool drawdo_native_report(NSString *name, NSString *token, NSString *state, uint64_t us) {
  NSString *record = [NSString stringWithFormat:@"%@ %@ %llu %d\n", token, state, us, getpid()];
  return [record writeToFile:drawdo_native_path(name) atomically:YES encoding:NSUTF8StringEncoding error:nil];
}

void drawdo_native_mac_reload_frame(DatafriendDatabase *ns, bool busy) {
  if (!base)
    return;
  uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1000;
  if (status) {
    if (drawdo_native_report(@"ready", launch, status, now))
      status = nil;
    return;
  }
  if (busy || now < next_poll)
    return;
  next_poll = now + 50000;
  NSString *request = drawdo_native_path(@"request");
  if (access(request.fileSystemRepresentation, F_OK))
    return;
  NSString *line = [NSString stringWithContentsOfFile:request encoding:NSUTF8StringEncoding error:nil];
  NSArray<NSString *> *fields = [line componentsSeparatedByString:@" "];
  if (fields.count != 4 || ![fields[0] isEqual:launch] || !drawdo_native_valid(fields[1]) ||
      [fields[1] isEqual:launch] || fields[3].longLongValue < time(NULL))
    return;
  bool cold = [fields[2] isEqual:@"cold"];
  if (!cold && ![fields[2] isEqual:@"save"])
    return;
  bool ok = cold || drawdo_native_save(ns, fields[1]);
  if (drawdo_native_report(@"saved", fields[1], ok ? @"saved" : @"failed", now) && ok) {
    next_poll = UINT64_MAX;
    sapp_quit();
  }
}
