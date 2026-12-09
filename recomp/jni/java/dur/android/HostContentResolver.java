package dur.android;

import android.content.ContentResolver;
import android.content.Context;
import android.content.IContentProvider;
import android.os.Bundle;
import android.util.Log;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.lang.reflect.Proxy;
import java.security.SecureRandom;
import java.util.Properties;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;

/**
 * ContentResolver of the host. Android's framework code (Settings, ContentResolver)
 * runs as is; what it reaches through IContentProvider is answered here:
 *
 *   settings   the Settings provider (Settings.System / Secure / Global), backed by
 *              files of this installation (device/settings_TABLE.properties in the
 *              app's data folder). ANDROID_ID is generated once with SecureRandom,
 *              as Android generates it on a new device/app key, and kept. Settings
 *              the host does not define are absent (getString -> null), and each one
 *              asked for is logged.
 *
 *   the app's own providers (its manifest), created at process start; their
 *              IContentProvider is the provider's in-process transport
 *
 * Any other authority has no provider on the host: acquireProvider returns null,
 * which ContentResolver turns into the same results as on a device without that
 * provider (query -> null, insert -> IllegalArgumentException), and it is logged.
 */
final class HostContentResolver extends ContentResolver {
    private static final Set<String> logged = ConcurrentHashMap.newKeySet();
    private final File deviceDir;
    private final IContentProvider settings;

    HostContentResolver(HostContext context) {
        super(context);
        this.deviceDir = new File(context.getDataDir().getParentFile(), "device");
        this.settings = (IContentProvider) Proxy.newProxyInstance(IContentProvider.class.getClassLoader(),
                new Class<?>[] { IContentProvider.class }, (proxy, m, args) -> {
                    switch (m.getName()) {
                        case "call":
                            // call(AttributionSource, String authority, String method, String arg, Bundle extras)
                            if (args != null && args.length == 5)
                                return settingsCall((String) args[2], (String) args[3], (Bundle) args[4]);
                            break;
                        case "hashCode": return System.identityHashCode(proxy);
                        case "equals": return proxy == args[0];
                        case "toString": return "HostSettingsProvider";
                    }
                    throw Unimplemented.report("IContentProvider(settings)." + m.getName());
                });
    }

    private synchronized Properties table(String name) {
        Properties p = new Properties();
        File f = new File(deviceDir, "settings_" + name + ".properties");
        if (f.exists())
            try (FileInputStream in = new FileInputStream(f)) {
                p.load(in);
            } catch (IOException e) {
                Log.e("dur-host", "settings " + f + " unreadable: " + e);
            }
        if (name.equals("secure") && !p.containsKey("android_id")) {
            // Android: a random 64-bit value, hex, created once and kept (Settings.Secure.ANDROID_ID)
            byte[] b = new byte[8];
            new SecureRandom().nextBytes(b);
            StringBuilder id = new StringBuilder();
            for (byte x : b)
                id.append(String.format("%02x", x));
            p.setProperty("android_id", id.toString());
            store(name, p);
        }
        return p;
    }

    private synchronized void store(String name, Properties p) {
        deviceDir.mkdirs();
        File f = new File(deviceDir, "settings_" + name + ".properties");
        try (FileOutputStream out = new FileOutputStream(f)) {
            p.store(out, "Android settings of this host installation (" + name + ")");
        } catch (IOException e) {
            Log.e("dur-host", "settings " + f + " not written: " + e);
        }
    }

    private Bundle settingsCall(String method, String key, Bundle extras) {
        // Settings.CALL_METHOD_GET_SECURE = "GET_secure", PUT_secure, GET_system, ...
        int us = method == null ? -1 : method.indexOf('_');
        if (us < 0)
            throw Unimplemented.report("Settings provider call " + method);
        String op = method.substring(0, us), table = method.substring(us + 1);
        Properties p = table(table);
        if (op.equals("GET")) {
            String v = p.getProperty(key);
            if (v == null && logged.add(table + "/" + key))
                Log.i("dur-host", "Settings." + table + " " + key + ": not defined on the host (absent)");
            Bundle b = new Bundle();
            b.putString("value", v);
            return b;
        }
        if (op.equals("LIST") && table.equals("config")) {
            String prefix = extras == null ? null : extras.getString("_prefix");
            var entries = new java.util.HashMap<String, String>();
            for (String name : p.stringPropertyNames())
                if (prefix == null || name.startsWith(prefix)) entries.put(name, p.getProperty(name));
            Bundle b = new Bundle();
            b.putSerializable("value", entries);
            return b;
        }
        if (op.equals("PUT")) {
            String v = extras != null ? extras.getString("value") : null;
            if (v == null)
                p.remove(key);
            else
                p.setProperty(key, v);
            store(table, p);
            return new Bundle();
        }
        throw Unimplemented.report("Settings provider call " + method);
    }

    /** The app's own providers, installed at process start (HostRuntime.installContentProviders). */
    private static final java.util.Map<String, android.content.ContentProvider> installed = new ConcurrentHashMap<>();

    static void publish(String authorities, android.content.ContentProvider provider) {
        for (String authority : authorities.split(";"))
            if (!authority.isEmpty())
                installed.put(authority, provider);
    }

    @Override protected IContentProvider acquireProvider(Context c, String authority) {
        if ("settings".equals(authority))
            return settings;
        android.content.ContentProvider own = authority == null ? null : installed.get(authority);
        if (own != null)
            return own.getIContentProvider();
        if (logged.add("provider/" + authority))
            Log.w("dur-host", "ContentResolver: no content provider '" + authority + "' on the host");
        return null;
    }
    @Override protected IContentProvider acquireExistingProvider(Context c, String authority) { return acquireProvider(c, authority); }
    @Override public boolean releaseProvider(IContentProvider p) { return true; }
    @Override protected IContentProvider acquireUnstableProvider(Context c, String authority) { return acquireProvider(c, authority); }
    @Override public boolean releaseUnstableProvider(IContentProvider p) { return true; }
    @Override public void unstableProviderDied(IContentProvider p) {}
}
