package dur.android;

import android.app.Notification;
import android.app.NotificationChannel;
import android.content.pm.ParceledListSlice;
import android.service.notification.StatusBarNotification;
import android.util.Log;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * The "notification" service (INotificationManager) of the host, behind
 * android.app.NotificationManager.
 *
 * Windows has no Android notification shade, so nothing the app posts is shown.
 * The service keeps what an app can observe of its own notifications on a device:
 * the channels it created and the notifications it posted and not yet cancelled
 * (getActiveNotifications). areNotificationsEnabled answers false, which is true
 * on this host: a posted notification reaches no user. Each post is logged. Other
 * calls report themselves (DurNotificationManagerBase).
 */
final class HostNotificationManager extends dur.android.gen.DurNotificationManagerBase {
    private final HostContext context;
    private final Map<String, NotificationChannel> channels = new LinkedHashMap<>();
    private final Map<String, StatusBarNotification> active = new LinkedHashMap<>();

    HostNotificationManager(HostContext context) {
        this.context = context;
    }

    private static String key(String tag, int id) { return tag + "|" + id; }

    @Override public synchronized void enqueueNotificationWithTag(String pkg, String opPkg, String tag, int id,
                                                                  Notification notification, int userId) {
        CharSequence title = notification.extras == null ? null : notification.extras.getCharSequence(Notification.EXTRA_TITLE);
        Log.i("dur-host", "notification " + id + (tag != null ? " (" + tag + ")" : "") + " posted by " + pkg
                + ": not shown (Windows has no Android notification shade)" + (title != null ? "; title: " + title : ""));
        active.put(key(tag, id), new StatusBarNotification(pkg, opPkg, id, tag,
                Integer.parseInt(System.getProperty("dur.app.uid", "10000")), 0, notification,
                android.os.Process.myUserHandle(), null, System.currentTimeMillis()));
    }

    @Override public synchronized void cancelNotificationWithTag(String pkg, String opPkg, String tag, int id, int userId) {
        active.remove(key(tag, id));
    }

    @Override public synchronized void cancelAllNotifications(String pkg, int userId) {
        active.clear();
    }

    @Override public synchronized StatusBarNotification[] getActiveNotifications(String callingPkg) {
        return active.values().toArray(new StatusBarNotification[0]);
    }

    @Override public boolean areNotificationsEnabled(String pkg) { return false; }

    @Override public boolean areNotificationsEnabledForPackage(String pkg, int uid) { return false; }

    @SuppressWarnings("unchecked")
    @Override public synchronized void createNotificationChannels(String pkg, ParceledListSlice list) {
        for (NotificationChannel c : (List<NotificationChannel>) list.getList())
            channels.put(c.getId(), c);
    }

    @Override public void createNotificationChannelGroups(String pkg, ParceledListSlice list) {
        // groups only organize channels in the system settings, which the host does not have
    }

    @Override public synchronized NotificationChannel getNotificationChannel(String callingPkg, int userId, String pkg,
                                                                           String channelId) {
        return channels.get(channelId);
    }

    @Override public synchronized void deleteNotificationChannel(String pkg, String channelId) {
        channels.remove(channelId);
    }

    @Override public synchronized ParceledListSlice getNotificationChannels(String callingPkg, String targetPkg, int userId) {
        return new ParceledListSlice<>(new ArrayList<>(channels.values()));
    }
}
