package dur.android;

import android.os.IBinder;
import android.os.IServiceManager;
import android.util.Log;
import java.util.HashSet;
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
    private static final Set<String> HOST_SERVICES = Set.of("window", "content");
    /** Created once the app context exists. */
    private static final Set<String> CONTEXT_SERVICES = Set.of("mount", "storagestats", "package", "notification", "input");
    private static volatile HostServiceManager instance;
    private record Service(IBinder binder, int dumpPriority) {}
    private final Map<String, Service> services = new ConcurrentHashMap<>();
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
        if ("content".equals(name))
            return new HostContentService();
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
            case "input":
                return new HostInputManager(context);
            default:
                return null;
        }
    }

    @Override public IBinder getService(String name) { return checkService(name); }

    @Override public IBinder checkService(String name) {
        if (name == null)
            return null;
        Service existing = services.get(name);
        if (existing != null)
            return existing.binder();
        IBinder b = create(name);
        if (b != null) {
            Service prev = services.putIfAbsent(name, new Service(b, IServiceManager.DUMP_FLAG_PRIORITY_DEFAULT));
            return prev != null ? prev.binder() : b;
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
        services.put(name, new Service(java.util.Objects.requireNonNull(service), dumpPriority));
    }

    @Override public boolean isDeclared(String name) {
        return name != null && (services.containsKey(name) || HOST_SERVICES.contains(name) || CONTEXT_SERVICES.contains(name));
    }

    @Override public String[] listServices(int dumpPriority) {
        // Lazy host services are available even if nobody has looked them up yet.
        var names = new HashSet<String>();
        if ((dumpPriority & IServiceManager.DUMP_FLAG_PRIORITY_DEFAULT) != 0) {
            names.addAll(HOST_SERVICES);
            if (HostRuntime.context != null)
                names.addAll(CONTEXT_SERVICES);
        }
        services.forEach((name, service) -> {
            if ((service.dumpPriority() & dumpPriority) != 0) names.add(name);
            else names.remove(name);
        });
        return names.stream().sorted().toArray(String[]::new);
    }
}
