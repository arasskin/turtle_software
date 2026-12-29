#ifndef DRAWDO_NOTIFICATIONS_H
#define DRAWDO_NOTIFICATIONS_H
#include <stdbool.h>
/* Platform callbacks may arrive on any thread. Empty registration means revoked. */
void drawdo_notifications_start(bool ask_permission);
void drawdo_notifications_registered(const char *fid);
void drawdo_notifications_failed(void);
typedef struct {
  bool changed, retry;
  char fid[129];
} notification_registration;
notification_registration drawdo_notifications_take(void);
void drawdo_notifications_wake(void (*wake)(void));
#endif
