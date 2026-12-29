#include "notifications/notifications.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); return 1; } } while (0)

static int wakes;
static void wake(void) { ++wakes; }
static void *register_device(void *unused) {
  (void)unused;
  drawdo_notifications_registered("device_1");
  drawdo_notifications_failed();
  return NULL;
}
int main(void) {
  pthread_t thread;
  CHECK(!pthread_create(&thread, NULL, register_device, NULL));
  CHECK(!pthread_join(thread, NULL));
  drawdo_notifications_wake(wake);
  notification_registration r = drawdo_notifications_take();
  CHECK(wakes == 1 && r.changed && !r.retry && !strcmp(r.fid, "device_1"));
  drawdo_notifications_registered(NULL);
  drawdo_notifications_registered("bad\"id");
  CHECK(!drawdo_notifications_take().changed && wakes == 1);
  drawdo_notifications_failed();
  CHECK(drawdo_notifications_take().retry && wakes == 2);
  drawdo_notifications_registered("replacement");
  drawdo_notifications_registered("");
  r = drawdo_notifications_take();
  CHECK(r.changed && !r.retry && !*r.fid && wakes == 4);
  drawdo_notifications_wake(NULL);
  drawdo_notifications_failed();
  CHECK(drawdo_notifications_take().retry && wakes == 4);
  return 0;
}
