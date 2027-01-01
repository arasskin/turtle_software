#import <UIKit/UIKit.h>
#import <UserNotifications/UserNotifications.h>
#include "drawdo_notifications.h"
#include "drawdo_notifications_apple.h"
#ifdef DRAWDO_NOTIFICATIONS_FCM
#import <FirebaseCore/FirebaseCore.h>
#import <FirebaseMessaging/FirebaseMessaging.h>
#endif

static DrawdoNotificationsTap tap;
void drawdo_notifications_apple_response(UNNotificationResponse *response) {
  if (tap && [response.actionIdentifier isEqual:UNNotificationDefaultActionIdentifier])
    tap(response.notification.request.content.userInfo);
}

#ifdef DRAWDO_NOTIFICATIONS_FCM
@interface DrawdoNotifications : NSObject <UNUserNotificationCenterDelegate, FIRMessagingDelegate>
#else
@interface DrawdoNotifications : NSObject <UNUserNotificationCenterDelegate>
#endif
@end
@implementation DrawdoNotifications
- (void)userNotificationCenter:(UNUserNotificationCenter *)center
 didReceiveNotificationResponse:(UNNotificationResponse *)response
         withCompletionHandler:(void (^)(void))done {
  drawdo_notifications_apple_response(response);
  done();
}
- (void)userNotificationCenter:(UNUserNotificationCenter *)center
       willPresentNotification:(UNNotification *)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))done {
  done(UNNotificationPresentationOptionBanner | UNNotificationPresentationOptionList |
       UNNotificationPresentationOptionSound);
}
#ifdef DRAWDO_NOTIFICATIONS_FCM
- (void)messaging:(FIRMessaging *)messaging didReceiveRegistration:(NSString *)fid {
  if (fid.length)
    drawdo_notifications_registered(fid.UTF8String);
  else
    drawdo_notifications_failed();
}
- (void)messaging:(FIRMessaging *)messaging didUnregister:(NSString *)fid {
  drawdo_notifications_registered("");
}
#endif
@end

void drawdo_notifications_apple_open(DrawdoNotificationsTap on_tap) {
  tap = on_tap;
  static DrawdoNotifications *delegate;
  if (delegate)
    return;
  delegate = [DrawdoNotifications new];
  UNUserNotificationCenter.currentNotificationCenter.delegate = delegate;
#ifdef DRAWDO_NOTIFICATIONS_FCM
  if (![FIRApp defaultApp])
    [FIRApp configure];
  FIRMessaging.messaging.delegate = delegate;
#endif
}
void drawdo_notifications_apple_device(NSData *token) {
#ifdef DRAWDO_NOTIFICATIONS_FCM
  if (!token.length) {
    NSLog(@"DrawDo notifications APNs registration unavailable");
    drawdo_notifications_failed();
    return;
  }
  FIRMessaging.messaging.APNSToken = token;
  [FIRMessaging.messaging registerWithCompletion:^(NSError *error) {
    if (error) {
      NSLog(@"DrawDo notifications FCM registration failed %ld", (long)error.code);
      drawdo_notifications_failed();
    }
  }];
#endif
}
void drawdo_notifications_start(bool ask) {
#ifdef DRAWDO_NOTIFICATIONS_FCM
  UNUserNotificationCenter *center = UNUserNotificationCenter.currentNotificationCenter;
  [center getNotificationSettingsWithCompletionHandler:^(UNNotificationSettings *settings) {
    if (ask && settings.authorizationStatus == UNAuthorizationStatusNotDetermined) {
      [center requestAuthorizationWithOptions:UNAuthorizationOptionAlert | UNAuthorizationOptionSound |
                                             UNAuthorizationOptionBadge
                           completionHandler:^(BOOL allowed, NSError *error) {
        if (error)
          drawdo_notifications_failed();
        else
          drawdo_notifications_start(false);
      }];
    } else if (settings.authorizationStatus == UNAuthorizationStatusAuthorized ||
               settings.authorizationStatus == UNAuthorizationStatusProvisional ||
               settings.authorizationStatus == UNAuthorizationStatusEphemeral) {
      dispatch_async(dispatch_get_main_queue(), ^{
        [UIApplication.sharedApplication registerForRemoteNotifications];
      });
    } else {
      NSLog(@"DrawDo notifications permission inactive");
      drawdo_notifications_registered("");
    }
  }];
#endif
}
