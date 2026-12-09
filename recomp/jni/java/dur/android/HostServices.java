package dur.android;

import android.app.DurHostActivityManager;
import android.app.DurHostNotificationManager;
import android.content.Context;
import android.graphics.Rect;
import android.graphics.Region;
import android.util.Log;
import android.view.Display;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.view.WindowMetrics;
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
                // With the Android native runtime (UNO) the framework's own WindowManager hosts real
                // dialog windows; without it a window-less manager reports the Win32 metrics (Subway).
                return cache.computeIfAbsent(name, n -> NativeRuntime.ready
                        ? new android.view.WindowManagerImpl(context) : new HostWindowManager());
            case Context.NOTIFICATION_SERVICE:
                return cache.computeIfAbsent(name, n -> new DurHostNotificationManager(context));
            case Context.ACCOUNT_SERVICE:
                return cache.computeIfAbsent(name, n -> new HostAccountManager(context.getApplicationContext()));
            case Context.CONNECTIVITY_SERVICE:
                return cache.computeIfAbsent(name, n -> new HostConnectivityManager(context.getApplicationContext()));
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

    private static final class HostWindowManager implements WindowManager {
        @Override public WindowMetrics getMaximumWindowMetrics() {
            return metrics(HostRuntime.displayWidth, HostRuntime.displayHeight, HostRuntime.displayDpi);
        }

        @Override public WindowMetrics getCurrentWindowMetrics() {
            int[] geometry = HostRuntime.currentWindowGeometry();
            // Before the player creates its window the context has maximum display bounds.
            return geometry == null ? getMaximumWindowMetrics() : metrics(geometry[0], geometry[1], geometry[2]);
        }

        private static WindowMetrics metrics(int width, int height, int dpi) {
            if (width <= 0 || height <= 0 || dpi <= 0)
                throw new IllegalStateException("Windows display metrics unavailable");
            return new WindowMetrics(new Rect(0, 0, width, height), WindowInsets.CONSUMED, dpi / 96f);
        }

        @Override public Display getDefaultDisplay() { throw Unimplemented.report("WindowManager.getDefaultDisplay"); }
        @Override public Region getCurrentImeTouchRegion() { throw Unimplemented.report("WindowManager.getCurrentImeTouchRegion"); }
        @Override public void requestAppKeyboardShortcuts(KeyboardShortcutsReceiver receiver, int id) {
            throw Unimplemented.report("WindowManager.requestAppKeyboardShortcuts");
        }
        @Override public void addView(View view, ViewGroup.LayoutParams params) { throw Unimplemented.report("WindowManager.addView"); }
        @Override public void updateViewLayout(View view, ViewGroup.LayoutParams params) { throw Unimplemented.report("WindowManager.updateViewLayout"); }
        @Override public void removeView(View view) { throw Unimplemented.report("WindowManager.removeView"); }
        @Override public void removeViewImmediate(View view) { throw Unimplemented.report("WindowManager.removeViewImmediate"); }
    }
}
