package dur.android;

import android.content.Context;
import android.content.DurUnimplementedContext;
import android.content.BroadcastReceiver;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.res.ApkAssets;
import android.content.res.AssetManager;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.os.Looper;
import android.os.Handler;
import android.util.DisplayMetrics;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.HashMap;
import java.util.Map;

/**
 * The app's Context on the host. Directories map to real folders inside the
 * isolated data folder (the same layout as /data/data/PACKAGE and the external
 * storage on a device); SharedPreferences are files there; PackageManager knows
 * the app from its own manifest. Anything not provided here reaches
 * DurUnimplementedContext (generated from the framework's Context), which logs
 * the API and fails with a Java exception, which Unity reports like on a device:
 * no service answers on Android's behalf.
 */
public class HostContext extends DurUnimplementedContext {
    private final File root;
    private final String packageName;
    private final HostApp app;
    private final Map<String, HostSharedPreferences> prefs = new HashMap<>();
    private final HostBroadcasts broadcasts = new HostBroadcasts(this);
    private HostPackageManager packageManager;

    public HostContext(String dataDir, String packageName) {
        this.root = new File(dataDir);
        this.packageName = packageName;
        this.app = HostApp.load(packageName);
    }

    private File dir(String path) {
        File f = new File(root, path);
        f.mkdirs();
        return f;
    }

    /** The app's Application (HostRuntime creates it at process start), its application context. */
    volatile android.app.Application application;

    String applicationClassName() { return app != null ? app.applicationClass : null; }
    String launcherActivityName() { return app != null ? app.launcherActivity : null; }
    /** Whether the app's manifest (java/app.json) is known: without it there are no declared components. */
    boolean hasManifest() { return app != null; }

    @Override public Context getApplicationContext() { return application != null ? application : this; }
    @Override public String getPackageName() { return packageName; }
    @Override public String getOpPackageName() { return packageName; }
    @Override public android.view.Display getDisplay() { return android.view.DurSoftwareDialog.display(this); }
    @Override public android.view.Display getDisplayNoVerify() { return getDisplay(); }
    @Override public int getDisplayId() { return android.view.Display.DEFAULT_DISPLAY; }
    @Override public boolean canLoadUnsafeResources() { return false; }
    @Override public boolean isUiContext() { return true; }
    @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter) {
        return broadcasts.register(receiver, filter, null, null, 0);
    }
    @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter, int flags) {
        return broadcasts.register(receiver, filter, null, null, flags);
    }
    @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter, String permission, Handler handler) {
        return broadcasts.register(receiver, filter, permission, handler, 0);
    }
    @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter, String permission, Handler handler, int flags) {
        return broadcasts.register(receiver, filter, permission, handler, flags);
    }
    @Override public void unregisterReceiver(BroadcastReceiver receiver) { broadcasts.unregister(receiver); }
    @Override public void sendBroadcast(Intent intent) { broadcasts.send(intent, null); }
    @Override public void sendBroadcast(Intent intent, String permission) { broadcasts.send(intent, permission); }
    /** The app's own identity (its uid and package), as ContextImpl builds it. */
    @Override public android.content.AttributionSource getAttributionSource() {
        return new android.content.AttributionSource.Builder(android.os.Process.myUid()).setPackageName(packageName).build();
    }
    @Override public File getDataDir() { return dir("data"); }
    @Override public File getFilesDir() { return dir("data/files"); }
    @Override public File getCacheDir() { return dir("data/cache"); }
    @Override public File getCodeCacheDir() { return dir("data/code_cache"); }
    @Override public File getNoBackupFilesDir() { return dir("data/no_backup"); }
    @Override public File getDir(String name, int mode) { return dir("data/app_" + name); }
    @Override public File getDatabasePath(String name) { return new File(dir("data/databases"), name); }
    @Override public File getFileStreamPath(String name) { return new File(getFilesDir(), name); }

    /** Root of the primary shared storage (/storage/emulated/0 on a device): HostStorageManager's volume. */
    File externalStorageRoot() { return dir("external"); }

    @Override public File getExternalFilesDir(String type) {
        return dir("external/Android/data/" + packageName + "/files" + (type == null ? "" : "/" + type));
    }
    @Override public File[] getExternalFilesDirs(String type) { return new File[] { getExternalFilesDir(type) }; }
    @Override public File getExternalCacheDir() { return dir("external/Android/data/" + packageName + "/cache"); }
    @Override public File[] getExternalCacheDirs() { return new File[] { getExternalCacheDir() }; }
    @Override public File getObbDir() { return dir("external/Android/obb/" + packageName); }
    @Override public File[] getObbDirs() { return new File[] { getObbDir() }; }

    // ---- app-private files (Context.openFileInput / openFileOutput)
    @Override public FileInputStream openFileInput(String name) throws FileNotFoundException {
        return new FileInputStream(getFileStreamPath(name));
    }
    @Override public FileOutputStream openFileOutput(String name, int mode) throws FileNotFoundException {
        return new FileOutputStream(getFileStreamPath(name), (mode & Context.MODE_APPEND) != 0);
    }
    @Override public boolean deleteFile(String name) { return getFileStreamPath(name).delete(); }
    @Override public String[] fileList() {
        String[] l = getFilesDir().list();
        return l != null ? l : new String[0];
    }

    // ---- SharedPreferences: data/shared_prefs/NAME.xml
    @Override public SharedPreferences getSharedPreferences(String name, int mode) {
        synchronized (prefs) {
            return prefs.computeIfAbsent(String.valueOf(name),
                    n -> new HostSharedPreferences(new File(dir("data/shared_prefs"), n + ".xml")));
        }
    }
    @Override public File getSharedPreferencesPath(String name) { return new File(dir("data/shared_prefs"), name + ".xml"); }
    @Override public boolean deleteSharedPreferences(String name) {
        synchronized (prefs) {
            prefs.remove(name);
        }
        File f = getSharedPreferencesPath(name);
        return !f.exists() || f.delete();
    }

    // ---- the app's package, from its manifest
    @Override public PackageManager getPackageManager() {
        if (app == null)
            throw Unimplemented.report("Context.getPackageManager() without java/app.json (dur.bat jvm GAME)");
        synchronized (this) {
            if (packageManager == null)
                packageManager = new HostPackageManager(this, app);
            return packageManager;
        }
    }
    @Override public ApplicationInfo getApplicationInfo() {
        if (app == null)
            throw Unimplemented.report("Context.getApplicationInfo() without java/app.json (dur.bat jvm GAME)");
        return ((HostPackageManager) getPackageManager()).applicationInfo(PackageManager.GET_META_DATA);
    }
    // ---- permissions of this process (the app's own uid): what PackageManager grants it
    @Override public int checkPermission(String permission, int pid, int uid) {
        if (permission == null)
            throw new IllegalArgumentException("permission is null");
        if (uid != android.os.Process.myUid())
            return PackageManager.PERMISSION_DENIED;
        return getPackageManager().checkPermission(permission, packageName);
    }
    @Override public int checkSelfPermission(String permission) {
        return checkPermission(permission, android.os.Process.myPid(), android.os.Process.myUid());
    }
    @Override public int checkCallingOrSelfPermission(String permission) { return checkSelfPermission(permission); }

    @Override public String getPackageCodePath() { return app != null ? app.apkPath : null; }
    @Override public String getPackageResourcePath() { return app != null ? app.apkPath : null; }

    private Resources resources;
    private Resources.Theme theme;
    private int themeResource;

    @Override public synchronized void setTheme(int resourceId) {
        if (themeResource != resourceId) {
            themeResource = resourceId;
            theme = null;
        }
    }

    /** The style a theme resource id stands for: the application's theme or the platform default for 0. */
    int themeStyle(int resourceId) {
        int style = resourceId;
        if (style == 0 && app != null)
            style = app.applicationTheme;
        return Resources.selectDefaultTheme(style, app != null ? app.targetSdk : android.os.Build.VERSION.SDK_INT);
    }

    @Override public synchronized Resources.Theme getTheme() {
        if (theme == null) {
            theme = getResources().newTheme();
            theme.applyStyle(themeStyle(themeResource), true);
        }
        return theme;
    }

    @Override public int getThemeResId() { return themeResource; }

    // ---- Context.createConfigurationContext: the app with an overridden Configuration
    Context configurationContext(Configuration override) {
        return new HostConfigurationContext(this, getResources().getConfiguration(), override);
    }

    @Override public Context createConfigurationContext(Configuration overrideConfiguration) {
        if (overrideConfiguration == null)
            throw new IllegalArgumentException("overrideConfiguration must not be null");
        return configurationContext(overrideConfiguration);
    }

    @Override public synchronized Resources getResources() {
        if (resources == null) {
            String path = getPackageResourcePath();
            if (path == null)
                throw Unimplemented.report("Context.getResources() without an APK resource path");
            try {
                Resources system = Resources.getSystem();
                AssetManager.Builder builder = new AssetManager.Builder().addApkAssets(ApkAssets.loadFromPath(path));
                for (String split : app.splitPaths)
                    builder.addApkAssets(ApkAssets.loadFromPath(split));
                AssetManager assets = builder.build();
                DisplayMetrics metrics = new DisplayMetrics();
                metrics.setTo(system.getDisplayMetrics());
                Configuration config = new Configuration(system.getConfiguration());
                if (HostRuntime.displayDpi > 0 && HostRuntime.displayWidth > 0 && HostRuntime.displayHeight > 0) {
                    metrics.widthPixels = metrics.noncompatWidthPixels = HostRuntime.displayWidth;
                    metrics.heightPixels = metrics.noncompatHeightPixels = HostRuntime.displayHeight;
                    // Windows uses 96 DPI and Android 160 DPI for a scale factor of one.
                    metrics.densityDpi = metrics.noncompatDensityDpi = Math.round(HostRuntime.displayDpi * (160f / 96));
                    metrics.density = metrics.noncompatDensity = metrics.densityDpi / 160f;
                    metrics.scaledDensity = metrics.noncompatScaledDensity = metrics.density;
                    config.densityDpi = metrics.densityDpi;
                    config.screenWidthDp = Math.round(metrics.widthPixels / metrics.density);
                    config.screenHeightDp = Math.round(metrics.heightPixels / metrics.density);
                    config.smallestScreenWidthDp = Math.min(config.screenWidthDp, config.screenHeightDp);
                    config.orientation = metrics.widthPixels >= metrics.heightPixels
                            ? Configuration.ORIENTATION_LANDSCAPE : Configuration.ORIENTATION_PORTRAIT;
                }
                resources = new Resources(assets, metrics, config);
            } catch (IOException e) {
                throw new IllegalStateException("Unable to load resources from " + path, e);
            }
        }
        return resources;
    }

    @Override public AssetManager getAssets() {
        return getResources().getAssets();
    }

    // ---- content providers (Settings), HostContentResolver
    private HostContentResolver contentResolver;
    @Override public synchronized android.content.ContentResolver getContentResolver() {
        if (contentResolver == null)
            contentResolver = new HostContentResolver(this);
        return contentResolver;
    }

    // ---- threads and classes of the process
    @Override public Looper getMainLooper() { return Looper.getMainLooper(); }
    @Override public ClassLoader getClassLoader() { return HostContext.class.getClassLoader(); }

    @Override public String getSystemServiceName(Class type) {
        if (type == android.app.ActivityManager.class) return ACTIVITY_SERVICE;
        if (type == android.view.LayoutInflater.class) return LAYOUT_INFLATER_SERVICE;
        if (type == android.view.WindowManager.class) return WINDOW_SERVICE;
        if (type == android.app.NotificationManager.class) return NOTIFICATION_SERVICE;
        if (type == android.telephony.TelephonyManager.class) return TELEPHONY_SERVICE;
        if (type == android.view.inputmethod.InputMethodManager.class) return INPUT_METHOD_SERVICE;
        if (type == android.net.ConnectivityManager.class) return CONNECTIVITY_SERVICE;
        if (type == android.accounts.AccountManager.class) return ACCOUNT_SERVICE;
        // others: the framework's own class -> name table (ContextImpl does the same); a
        // name the host does not provide then reaches HostServices, which logs it and
        // answers null as Android does for a service the device lacks
        try {
            java.lang.reflect.Method m = Class.forName("android.app.SystemServiceRegistry")
                    .getDeclaredMethod("getSystemServiceName", Class.class);
            m.setAccessible(true);
            String name = (String) m.invoke(null, type);
            if (name != null)
                return name;
        } catch (ReflectiveOperationException | LinkageError e) {
            android.util.Log.w("dur-host", "SystemServiceRegistry unavailable for " + type + ": " + e);
        }
        // unknown to the framework too: reported by the unimplemented-context base (no silent null)
        return super.getSystemServiceName(type);
    }

    @Override public Object getSystemService(String name) { return HostServices.get(this, name); }

    // The host has no autofill service: an Activity attached to this context keeps no client.
    @Override public void setAutofillClient(android.view.autofill.AutofillManager.AutofillClient client) {}
    @Override public android.view.autofill.AutofillManager.AutofillClient getAutofillClient() { return null; }
}
