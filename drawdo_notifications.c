#include "drawdo_notifications.h"
#include <pthread.h>
#include <string.h>
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static DrawdoNotificationsRegistration pending;
static void (*notify)(void);
void drawdo_notifications_wake(void (*wake)(void)) {
  pthread_mutex_lock(&lock);
  notify = wake;
  bool waiting = pending.changed || pending.retry;
  pthread_mutex_unlock(&lock);
  if (waiting && wake)
    wake();
}
static void drawdo_notifications_publish(DrawdoNotificationsRegistration event) {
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
  DrawdoNotificationsRegistration r = {.changed = true};
  strcpy(r.fid, fid);
  drawdo_notifications_publish(r);
}
void drawdo_notifications_failed(void) { drawdo_notifications_publish((DrawdoNotificationsRegistration){.retry = true}); }
DrawdoNotificationsRegistration drawdo_notifications_take(void) {
  pthread_mutex_lock(&lock);
  DrawdoNotificationsRegistration r = pending;
  pending = (DrawdoNotificationsRegistration){0};
  pthread_mutex_unlock(&lock);
  return r;
}
