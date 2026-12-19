#include "notifications/notifications.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); return 1; } } while (0)

static int wakes;
static void wake(void) { ++wakes; }
static void *register_device(void *unused) {
  (void)unused;
  notifications_registered("device_1");
  notifications_failed();
  return NULL;
}
int main(void) {
  pthread_t thread;
  CHECK(!pthread_create(&thread, NULL, register_device, NULL));
  CHECK(!pthread_join(thread, NULL));
  notifications_wake(wake);
  notification_registration r = notifications_take();
  CHECK(wakes == 1 && r.changed && !r.retry && !strcmp(r.fid, "device_1"));
  notifications_registered(NULL);
  notifications_registered("bad\"id");
  CHECK(!notifications_take().changed && wakes == 1);
  notifications_failed();
  CHECK(notifications_take().retry && wakes == 2);
  notifications_registered("replacement");
  notifications_registered("");
  r = notifications_take();
  CHECK(r.changed && !r.retry && !*r.fid && wakes == 4);
  notifications_wake(NULL);
  notifications_failed();
  CHECK(notifications_take().retry && wakes == 4);
  return 0;
}
