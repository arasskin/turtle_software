#include "drawdo_native_loop.h"
#include <CoreFoundation/CoreFoundation.h>
#include <pthread.h>
static CFRunLoopRef owner;
static CFRunLoopSourceRef wake_source, socket_source;
static CFRunLoopTimerRef timer;
static CFFileDescriptorRef socket_ref;
static int socket_fd = -1;
static void (*process_events)(void);
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static void drawdo_native_dispatch(void *unused) {
  (void)unused;
  if (process_events)
    process_events();
}
static void drawdo_native_timed(CFRunLoopTimerRef t, void *unused) {
  (void)t;
  drawdo_native_dispatch(unused);
}
static void drawdo_native_readable(CFFileDescriptorRef f, CFOptionFlags flags, void *unused) {
  (void)f;
  (void)flags;
  drawdo_native_dispatch(unused);
}
bool drawdo_native_loop_open(void (*process)(void)) {
  pthread_mutex_lock(&lock);
  owner = CFRunLoopGetCurrent();
  CFRunLoopSourceContext context = {0};
  context.perform = drawdo_native_dispatch;
  wake_source = CFRunLoopSourceCreate(NULL, 0, &context);
  pthread_mutex_unlock(&lock);
  timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 1e9, 1e9, 0, 0, drawdo_native_timed, NULL);
  if (!wake_source || !timer) {
    drawdo_native_loop_close();
    return false;
  }
  CFRunLoopAddSource(owner, wake_source, kCFRunLoopCommonModes);
  CFRunLoopAddTimer(owner, timer, kCFRunLoopCommonModes);
  process_events = process;
  return true;
}
void drawdo_native_loop_wake(void) {
  pthread_mutex_lock(&lock);
  if (wake_source) {
    CFRunLoopSourceSignal(wake_source);
    CFRunLoopWakeUp(owner);
  }
  pthread_mutex_unlock(&lock);
}
bool drawdo_native_loop_watch(DatafriendNetworkWatch w) {
  if (socket_fd != w.fd) {
    if (socket_source) {
      CFRunLoopSourceInvalidate(socket_source);
      CFRelease(socket_source);
      socket_source = NULL;
    }
    if (socket_ref) {
      CFFileDescriptorInvalidate(socket_ref);
      CFRelease(socket_ref);
      socket_ref = NULL;
    }
    socket_fd = w.fd;
    if (socket_fd >= 0) {
      socket_ref = CFFileDescriptorCreate(NULL, socket_fd, false, drawdo_native_readable, NULL);
      if (!socket_ref)
        return false;
      socket_source = CFFileDescriptorCreateRunLoopSource(NULL, socket_ref, 0);
      if (!socket_source)
        return false;
      CFRunLoopAddSource(owner, socket_source, kCFRunLoopCommonModes);
    }
  }
  if (socket_ref) {
    CFOptionFlags flags = kCFFileDescriptorReadCallBack;
    if (w.events & DF_NETWORK_WRITE)
      flags |= kCFFileDescriptorWriteCallBack;
    CFFileDescriptorDisableCallBacks(socket_ref, kCFFileDescriptorReadCallBack |
                                                     kCFFileDescriptorWriteCallBack);
    CFFileDescriptorEnableCallBacks(socket_ref, flags);
  }
  double delay = w.timeout_us == UINT64_MAX ? 1e9 : (double)w.timeout_us / 1e6;
  CFRunLoopTimerSetNextFireDate(timer, CFAbsoluteTimeGetCurrent() + delay);
  return true;
}
void drawdo_native_loop_close(void) {
  process_events = NULL;
  pthread_mutex_lock(&lock);
  if (wake_source) {
    CFRunLoopSourceInvalidate(wake_source);
    CFRelease(wake_source);
    wake_source = NULL;
  }
  if (timer) {
    CFRunLoopTimerInvalidate(timer);
    CFRelease(timer);
    timer = NULL;
  }
  if (socket_source) {
    CFRunLoopSourceInvalidate(socket_source);
    CFRelease(socket_source);
    socket_source = NULL;
  }
  if (socket_ref) {
    CFFileDescriptorInvalidate(socket_ref);
    CFRelease(socket_ref);
    socket_ref = NULL;
  }
  socket_fd = -1;
  owner = NULL;
  pthread_mutex_unlock(&lock);
}
