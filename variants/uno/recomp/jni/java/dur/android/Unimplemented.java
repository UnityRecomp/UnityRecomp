package dur.android;

import android.util.Log;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;

/**
 * Android APIs the Windows host does not implement (yet). Each one is logged the
 * first time it is reached, with its full signature and the app code that called
 * it, and the call fails with UnsupportedOperationException, which the app and
 * Unity see as a Java exception: nothing answers on Android's behalf.
 */
public final class Unimplemented {
    private static final Set<String> reported = ConcurrentHashMap.newKeySet();

    private Unimplemented() {}

    public static UnsupportedOperationException report(String api) {
        UnsupportedOperationException e =
                new UnsupportedOperationException("Android API not implemented on the Windows host: " + api);
        if (reported.add(api)) {
            StringBuilder where = new StringBuilder();
            int shown = 0;
            for (StackTraceElement f : e.getStackTrace()) {
                String c = f.getClassName();
                if (c.startsWith("dur.android.") || c.startsWith("android.content.DurUnimplemented")
                        || c.startsWith("android.content.pm.DurPackageManagerBase"))
                    continue;
                where.append(shown == 0 ? "" : " <- ").append(c).append('.').append(f.getMethodName());
                if (++shown == 6)
                    break;
            }
            Log.e("dur-host", "UNIMPLEMENTED " + api + " | called from " + where);
        }
        return e;
    }
}
