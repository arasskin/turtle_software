# DrawDo notifications

Link the CMake target `drawdo_notifications` and include
`drawdo_notifications.h`. The library delivers registration changes
to a single process-wide mailbox. Each app decides when to request
permission, where to publish the Firebase installation ID and how to
handle taps. The library has no dependency on a routing or storage library.

Configure a thread-safe scheduler with `drawdo_notifications_wake` and drain
`drawdo_notifications_take()` on the owner thread. A changed registration carries
an FID or an empty string on revocation. A retry result indicates a
temporary error. The application owns retry timing. Detach the scheduler
with `drawdo_notifications_wake(NULL)` on shutdown.

On mobile, `drawdo_notifications_start(false)` checks current authorization and
starts registration if allowed. Use `drawdo_notifications_start(true)` in response
to an explicit user action to allow a system permission prompt.

## Apple

Set `DRAWDO_NOTIFICATIONS_FCM` before adding the directory to CMake.
Provide the FirebaseCore and FirebaseMessaging headers to the library
and link their SDKs into the app. The host supplies Firebase client
configuration, APNs entitlements and the installation ID feature flag.
The adapter forwards APNs tokens manually with delegate proxying disabled.

During launch, call `drawdo_notifications_apple_open(on_tap)` from
`drawdo_notifications_apple.h`. Forward APNs token success or failure through
`drawdo_notifications_apple_device`. Forward the cold scene's notification response
through `drawdo_notifications_apple_response`. The callback receives a borrowed
userInfo dictionary for default taps. Deduplicate using the message ID if
the system reports the same tap through multiple callbacks.

## Android

Include `notifications/android/java` in the Java source set with Firebase
Messaging and Installations. The C adapter uses DrawDo's drawdo_native_android.h.
Declare the notification permission and a non-exported MessagingService
subclass handling the Firebase messaging event. Enable Firebase installation
ID registration in the app manifest. The foreground display helper uses
Android API 29 or newer.

Load the native library and call `MessagingService.install(activity, channel, label, code)`
before the native loop starts. Forward permission results with
`MessagingService.permissionResult(code)` and call
`MessagingService.uninstall(activity)` after the loop stops. Implement
onMessageReceived to choose foreground notifications and provide their tap
intents to show. Handle both launch intents and new intents in the activity.
