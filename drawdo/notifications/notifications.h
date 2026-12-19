#ifndef DRAWDO_NOTIFICATIONS_H
#define DRAWDO_NOTIFICATIONS_H
#include <stdbool.h>
/* Platform callbacks may arrive on any thread. Empty registration means revoked. */
void notifications_start(bool ask_permission);
void notifications_registered(const char *fid);
void notifications_failed(void);
typedef struct {
  bool changed, retry;
  char fid[129];
} notification_registration;
notification_registration notifications_take(void);
void notifications_wake(void (*wake)(void));
#endif
