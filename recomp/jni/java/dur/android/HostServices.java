package dur.android;

import android.app.DurHostActivityManager;
import android.content.Context;
import java.util.concurrent.ConcurrentHashMap;

/**
 * System services available on the host. A service the host does not provide
 * yields null, as Context.getSystemService does on Android for an unknown
 * service; callers then fail the way they would there.
 */
final class HostServices {
    private static final ConcurrentHashMap<String, Object> cache = new ConcurrentHashMap<>();

    static Object get(Context context, String name) {
        if (name == null)
            return null;
        switch (name) {
            case Context.ACTIVITY_SERVICE:
                return cache.computeIfAbsent(name, n -> DurHostActivityManager.create(context));
            default:
                return null;
        }
    }
}
