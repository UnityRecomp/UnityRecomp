package dur.android;

import android.os.IBinder;
import android.util.Log;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;

/**
 * servicemanager of the host: what BinderInternal.getContextObject() returns
 * (android_natives.cpp), so ServiceManager.getService(name) works as on Android.
 * Services the host implements are created on first request; for any other
 * name it answers null, like servicemanager for a service that does not exist,
 * and logs the name and caller once, so the next one to implement is visible.
 * Services registered with addService are kept and returned.
 */
public final class HostServiceManager extends dur.android.gen.DurServiceManagerBase {
    private static volatile HostServiceManager instance;
    private final Map<String, IBinder> services = new ConcurrentHashMap<>();
    private final Set<String> missing = ConcurrentHashMap.newKeySet();

    public static IBinder contextObject() {
        HostServiceManager i = instance;
        if (i == null) {
            synchronized (HostServiceManager.class) {
                if (instance == null)
                    instance = new HostServiceManager();
                i = instance;
            }
        }
        return i;
    }

    private IBinder create(String name) {
        if ("window".equals(name))
            return new HostWindowService();
        HostContext context = HostRuntime.context;
        if (context == null)
            return null;
        switch (name) {
            case "mount":
                return new HostStorageManager(context);
            case "storagestats":
                return new HostStorageStatsManager(context);
            case "notification":
                return new HostNotificationManager(context);
            case "package":
                return new HostIPackageManager(context);
            default:
                return null;
        }
    }

    @Override public IBinder getService(String name) { return checkService(name); }

    @Override public IBinder checkService(String name) {
        if (name == null)
            return null;
        IBinder b = services.get(name);
        if (b != null)
            return b;
        b = create(name);
        if (b != null) {
            IBinder prev = services.putIfAbsent(name, b);
            return prev != null ? prev : b;
        }
        if (missing.add(name)) {
            StringBuilder where = new StringBuilder();
            int shown = 0;
            for (StackTraceElement f : new Throwable().getStackTrace()) {
                String c = f.getClassName();
                if (c.startsWith("dur.android.") || c.startsWith("android.os.ServiceManager"))
                    continue;
                where.append(shown == 0 ? "" : " <- ").append(c).append('.').append(f.getMethodName());
                if (++shown == 4)
                    break;
            }
            Log.w("dur-host", "UNIMPLEMENTED binder service '" + name + "' (ServiceManager -> null) | called from " + where);
        }
        return null;
    }

    @Override public void addService(String name, IBinder service, boolean allowIsolated, int dumpPriority) {
        services.put(name, service);
    }

    @Override public boolean isDeclared(String name) {
        return services.containsKey(name) || "mount".equals(name) || "storagestats".equals(name) ||
                "package".equals(name) || "window".equals(name);
    }

    @Override public String[] listServices(int dumpPriority) {
        return services.keySet().toArray(new String[0]);
    }
}
