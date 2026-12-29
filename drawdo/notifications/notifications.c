#include "notifications.h"
#include <pthread.h>
#include <string.h>
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static notification_registration pending;
static void (*notify)(void);
void drawdo_notifications_wake(void (*wake)(void)) {
  pthread_mutex_lock(&lock);
  notify = wake;
  bool waiting = pending.changed || pending.retry;
  pthread_mutex_unlock(&lock);
  if (waiting && wake)
    wake();
}
static void publish(notification_registration event) {
  pthread_mutex_lock(&lock);
  if (!event.retry || !pending.changed)
    pending = event;
  void (*wake)(void) = notify;
  pthread_mutex_unlock(&lock);
  if (wake)
    wake();
}
void drawdo_notifications_registered(const char *fid) {
  if (!fid || strlen(fid) > 128 || strspn(fid, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != strlen(fid))
    return;
  notification_registration r = {.changed = true};
  strcpy(r.fid, fid);
  publish(r);
}
void drawdo_notifications_failed(void) { publish((notification_registration){.retry = true}); }
notification_registration drawdo_notifications_take(void) {
  pthread_mutex_lock(&lock);
  notification_registration r = pending;
  pending = (notification_registration){0};
  pthread_mutex_unlock(&lock);
  return r;
}
