#ifndef DRAWDO_NOTIFICATIONS_APPLE_H
#define DRAWDO_NOTIFICATIONS_APPLE_H
#import <UserNotifications/UserNotifications.h>

/* Install once during launch. The payload is borrowed for the duration of
 * the callback. A cold launch can also deliver a response via scene options. */
typedef void (*DrawdoNotificationsTap)(NSDictionary *payload);
void drawdo_notifications_apple_open(DrawdoNotificationsTap on_tap);
void drawdo_notifications_apple_response(UNNotificationResponse *response);
void drawdo_notifications_apple_device(NSData *token);
#endif
