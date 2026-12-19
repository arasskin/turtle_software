package dev.drawdo.notifications;

import android.app.Activity;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Intent;
import android.os.Build;
import com.google.firebase.installations.FirebaseInstallations;
import com.google.firebase.messaging.FirebaseMessaging;
import com.google.firebase.messaging.FirebaseMessagingService;
import com.google.firebase.messaging.RemoteMessage;

/** Subclass to select foreground messages and build the app's tap Intent. */
public abstract class MessagingService extends FirebaseMessagingService {
    private static native void bind(Registration host);
    private static native void registration(String fid);
    private static volatile Registration current;

    public static void install(Activity activity, String channel, String label, int permissionCode) {
        current = new Registration(activity, channel, label, permissionCode);
        bind(current);
    }

    public static void uninstall(Activity activity) {
        if (current != null && current.activity == activity) {
            current = null;
            bind(null);
        }
    }

    public static void permissionResult(int code) {
        Registration host = current;
        if (host != null && code == host.permissionCode) host.start(false);
    }

    private static final class Registration {
        final Activity activity;
        final String channel, label;
        final int permissionCode;
        boolean running;

        Registration(Activity activity, String channel, String label, int permissionCode) {
            this.activity = activity;
            this.channel = channel;
            this.label = label;
            this.permissionCode = permissionCode;
        }

        // Called from the native owner thread.
        public void start(boolean ask) {
            activity.runOnUiThread(() -> {
                if (current != this) return;
                NotificationManager manager = activity.getSystemService(NotificationManager.class);
                manager.createNotificationChannel(new NotificationChannel(
                    channel, label, NotificationManager.IMPORTANCE_HIGH));
                if (!manager.areNotificationsEnabled()) {
                    registration("");
                    if (ask && Build.VERSION.SDK_INT >= 33)
                        activity.requestPermissions(new String[]{
                            android.Manifest.permission.POST_NOTIFICATIONS}, permissionCode);
                    return;
                }
                if (manager.getNotificationChannel(channel).getImportance() == NotificationManager.IMPORTANCE_NONE) {
                    registration("");
                    return;
                }
                if (running) return;
                running = true;
                FirebaseMessaging.getInstance().register()
                    .onSuccessTask(unused -> FirebaseInstallations.getInstance().getId())
                    .addOnCompleteListener(result -> {
                        running = false;
                        if (current == this)
                            registration(result.isSuccessful() ? result.getResult() : null);
                    });
            });
        }
    }

    // FCM may start a process before any activity has loaded the native library.
    @Override public void onRegistered(String fid) {
        if (current != null) registration(fid);
    }
    @Override public void onUnregistered(String fid) {
        if (current != null) registration("");
    }

    protected final void show(RemoteMessage message, String channel, String id, int icon, Intent intent) {
        RemoteMessage.Notification text = message.getNotification();
        NotificationManager manager = getSystemService(NotificationManager.class);
        if (text == null || !manager.areNotificationsEnabled()) return;
        PendingIntent tap = PendingIntent.getActivity(this, 0, intent.setIdentifier(id),
            PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
        manager.notify(id, 1, new Notification.Builder(this, channel)
            .setSmallIcon(icon).setContentTitle(text.getTitle()).setContentText(text.getBody())
            .setContentIntent(tap).setAutoCancel(true).build());
    }
}
