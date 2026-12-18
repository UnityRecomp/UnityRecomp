package dur.android;

import android.app.ITransientNotification;
import android.app.ITransientNotificationCallback;
import android.app.Notification;
import android.app.NotificationChannel;
import android.content.Context;
import android.content.pm.ParceledListSlice;
import android.graphics.PixelFormat;
import android.os.Binder;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.RemoteException;
import android.service.notification.StatusBarNotification;
import android.util.Log;
import android.view.ContextThemeWrapper;
import android.view.View;
import android.view.WindowManager;
import android.widget.Toast;
import android.widget.ToastPresenter;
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
 * on this host: a posted notification reaches no user. Each post is logged.
 *
 * Toasts: as NotificationManagerService does, they wait in one queue and are shown one at a
 * time, for 2 s (LENGTH_SHORT) or 3.5 s (LENGTH_LONG); a toast enqueued again keeps its
 * place. A text toast is drawn by the system on Android 11+ (SystemUI's ToastUI with
 * ToastPresenter's layout): here the host draws that layout in a window of its own, when the
 * Android native runtime is there to draw it. A custom-view toast is shown by the app's own
 * Toast.TN, which the service tells to show and hide. The text of a toast is also written to
 * the host log (tag Toast). Other calls report themselves (DurNotificationManagerBase).
 */
final class HostNotificationManager extends dur.android.gen.DurNotificationManagerBase {
    private final HostContext context;
    private final Map<String, NotificationChannel> channels = new LinkedHashMap<>();
    private final Map<String, StatusBarNotification> active = new LinkedHashMap<>();

    /** The service's permission checks are the app's own: its callers are this process. */
    HostNotificationManager(HostContext context) {
        super(new android.os.PermissionEnforcer(context));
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

    // ---- toasts

    private static final long SHORT_DELAY = 2000, LONG_DELAY = 3500;

    private static final class ToastRecord {
        final String pkg;
        final IBinder token;
        CharSequence text;
        ITransientNotificationCallback textCallback;
        ITransientNotification custom;
        int duration;
        View view;  // the window of a text toast while it is shown

        ToastRecord(String pkg, IBinder token) {
            this.pkg = pkg;
            this.token = token;
        }
    }

    private final Handler main = new Handler(Looper.getMainLooper());
    private final List<ToastRecord> toasts = new ArrayList<>();
    private final Runnable timeout = this::hideCurrent;

    private ToastRecord find(String pkg, IBinder token) {
        for (ToastRecord r : toasts)
            if (r.pkg.equals(pkg) && r.token == token)
                return r;
        return null;
    }

    private void enqueueRecord(ToastRecord update) {
        synchronized (toasts) {
            ToastRecord r = find(update.pkg, update.token);
            if (r == null) {
                toasts.add(update);
                r = update;
            } else {
                r.text = update.text;
                r.textCallback = update.textCallback;
                r.custom = update.custom;
                r.duration = update.duration;
            }
            if (toasts.get(0) == r)
                main.post(this::showCurrent);
        }
    }

    @Override public void enqueueTextToast(String pkg, IBinder token, CharSequence text, int duration,
            boolean isUiContext, int displayId, ITransientNotificationCallback callback) {
        if (pkg == null || token == null || text == null)
            throw new IllegalArgumentException("Invalid text toast of " + pkg);
        Log.i("Toast", String.valueOf(text));
        ToastRecord r = new ToastRecord(pkg, token);
        r.text = text;
        r.textCallback = callback;
        r.duration = duration;
        enqueueRecord(r);
    }

    @Override public void enqueueToast(String pkg, IBinder token, ITransientNotification callback, int duration,
            boolean isUiContext, int displayId) {
        if (pkg == null || token == null || callback == null)
            throw new IllegalArgumentException("Invalid toast of " + pkg);
        ToastRecord r = new ToastRecord(pkg, token);
        r.custom = callback;
        r.duration = duration;
        enqueueRecord(r);
    }

    @Override public void cancelToast(String pkg, IBinder token) {
        synchronized (toasts) {
            ToastRecord r = find(pkg, token);
            if (r == null)
                return;
            if (toasts.get(0) == r) {
                main.removeCallbacks(timeout);
                main.post(this::hideCurrent);
            } else {
                toasts.remove(r);
            }
        }
    }

    /** Toast.TN tells the service its window is gone: nothing is kept for the window token. */
    @Override public void finishToken(String pkg, IBinder token) {}

    @Override public void setToastRateLimitingEnabled(boolean enable) {}

    private void showCurrent() {
        ToastRecord r;
        synchronized (toasts) {
            if (toasts.isEmpty())
                return;
            r = toasts.get(0);
        }
        try {
            if (r.custom != null) {
                r.custom.show(new Binder());
            } else if (NativeRuntime.ready) {
                Context themed = new ContextThemeWrapper(context, android.R.style.Theme_DeviceDefault_Light);
                View view = ToastPresenter.getTextToastView(themed, r.text);
                var params = new WindowManager.LayoutParams(WindowManager.LayoutParams.WRAP_CONTENT,
                        WindowManager.LayoutParams.WRAP_CONTENT, WindowManager.LayoutParams.TYPE_TOAST,
                        WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE,
                        PixelFormat.TRANSLUCENT);
                params.setTitle(String.valueOf(r.text));
                context.getSystemService(WindowManager.class).addView(view, params);
                r.view = view;
                if (r.textCallback != null)
                    r.textCallback.onToastShown();
            }
        } catch (RemoteException e) {
            Log.w("Toast", "Toast of " + r.pkg + " could not be shown", e);
        }
        main.postDelayed(timeout, r.duration == Toast.LENGTH_LONG ? LONG_DELAY : SHORT_DELAY);
    }

    private void hideCurrent() {
        ToastRecord r;
        synchronized (toasts) {
            if (toasts.isEmpty())
                return;
            r = toasts.remove(0);
        }
        try {
            if (r.custom != null) {
                r.custom.hide();
            } else if (r.view != null) {
                context.getSystemService(WindowManager.class).removeViewImmediate(r.view);
                r.view = null;
                if (r.textCallback != null)
                    r.textCallback.onToastHidden();
            }
        } catch (RemoteException e) {
            Log.w("Toast", "Toast of " + r.pkg + " could not be hidden", e);
        }
        synchronized (toasts) {
            if (!toasts.isEmpty())
                main.post(this::showCurrent);
        }
    }
}
