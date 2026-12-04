package dur.android;

import android.app.DurHostActivityManager;
import android.app.DurHostNotificationManager;
import android.content.Context;
import android.util.Log;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;

/**
 * System services available on the host. A service the host does not provide
 * yields null, as Context.getSystemService does on Android for an unknown
 * service; callers then fail the way they would there. Each one asked for is
 * logged once, so the next service to implement is visible.
 */
final class HostServices {
    private static final ConcurrentHashMap<String, Object> cache = new ConcurrentHashMap<>();
    private static final Set<String> missing = ConcurrentHashMap.newKeySet();

    static Object get(Context context, String name) {
        if (name == null)
            return null;
        switch (name) {
            case Context.ACTIVITY_SERVICE:
                return cache.computeIfAbsent(name, n -> DurHostActivityManager.create(context));
            case Context.LAYOUT_INFLATER_SERVICE:
                return cache.computeIfAbsent(name, n -> new com.android.internal.policy.PhoneLayoutInflater(context));
            case Context.WINDOW_SERVICE:
                return cache.computeIfAbsent(name, n -> new android.view.WindowManagerImpl(context));
            case Context.NOTIFICATION_SERVICE:
                return cache.computeIfAbsent(name, n -> new DurHostNotificationManager(context));
            case Context.TELEPHONY_SERVICE:
                return cache.computeIfAbsent(name, n -> new HostTelephonyManager(context.getApplicationContext()));
            default:
                if (missing.add(name)) {
                    StringBuilder where = new StringBuilder();
                    int shown = 0;
                    for (StackTraceElement f : new Throwable().getStackTrace()) {
                        String c = f.getClassName();
                        if (c.startsWith("dur.android.") || c.startsWith("android.content.ContextWrapper")
                                || c.startsWith("android.app.Activity") || c.startsWith("android.view.ContextThemeWrapper"))
                            continue;
                        where.append(shown == 0 ? "" : " <- ").append(c).append('.').append(f.getMethodName());
                        if (++shown == 4)
                            break;
                    }
                    Log.w("dur-host", "UNIMPLEMENTED system service '" + name + "' (getSystemService -> null) | called from " + where);
                }
                return null;
        }
    }
}
