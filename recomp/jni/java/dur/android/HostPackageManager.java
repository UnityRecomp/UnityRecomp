package dur.android;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ApplicationInfo;
import android.content.pm.DurPackageManagerBase;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.content.pm.ResolveInfo;
import android.content.res.Resources;
import android.os.Build;
import java.io.File;
import java.util.Collections;
import java.util.List;
import org.json.JSONObject;

/**
 * PackageManager of the host: the only installed package is the app itself, as
 * its manifest declares it (HostApp). Other packages are not installed here, so
 * they get NameNotFoundException as on a device without them. Everything else
 * comes from DurPackageManagerBase (generated): logged as not implemented.
 */
final class HostPackageManager extends DurPackageManagerBase {
    private final HostContext context;
    private final HostApp app;

    HostPackageManager(HostContext context, HostApp app) {
        this.context = context;
        this.app = app;
    }

    private boolean own(String packageName) {
        return app != null && app.packageName.equals(packageName);
    }

    private SharedPreferences componentSettings() {
        return context.getSharedPreferences("dur-package-components", Context.MODE_PRIVATE);
    }

    private String componentKey(ComponentName component) {
        if (component == null || !own(component.getPackageName()) || !app.components.containsKey(component.getClassName()))
            throw new IllegalArgumentException("Unknown installed component: " + component);
        return component.getClassName();
    }

    @Override public int getComponentEnabledSetting(ComponentName component) {
        return componentSettings().getInt(componentKey(component), COMPONENT_ENABLED_STATE_DEFAULT);
    }

    @Override public void setComponentEnabledSetting(ComponentName component, int newState, int flags) {
        String key = componentKey(component);
        if (newState < COMPONENT_ENABLED_STATE_DEFAULT || newState > COMPONENT_ENABLED_STATE_DISABLED_UNTIL_USED)
            throw new IllegalArgumentException("Invalid component state: " + newState);
        SharedPreferences.Editor edit = componentSettings().edit();
        if (newState == COMPONENT_ENABLED_STATE_DEFAULT)
            edit.remove(key);
        else
            edit.putInt(key, newState);
        if (!edit.commit())
            throw new IllegalStateException("Failed to persist component state for " + component);
    }

    private boolean componentEnabled(String name, JSONObject declaration) {
        int current = componentSettings().getInt(name, COMPONENT_ENABLED_STATE_DEFAULT);
        if (current == COMPONENT_ENABLED_STATE_DEFAULT)
            return declaration.optBoolean("enabled", true);
        return current == COMPONENT_ENABLED_STATE_ENABLED;
    }

    @Override public ProviderInfo resolveContentProvider(String authority, int flags) {
        if (app == null || authority == null)
            return null;
        for (var component : app.components.entrySet()) {
            JSONObject declaration = component.getValue();
            if (!"provider".equals(declaration.optString("kind")))
                continue;
            String names = declaration.optString("authorities", "");
            if (!java.util.Arrays.asList(names.split(";")).contains(authority))
                continue;
            boolean enabled = componentEnabled(component.getKey(), declaration);
            if (!enabled && (flags & MATCH_DISABLED_COMPONENTS) == 0)
                continue;
            return providerInfo(component.getKey(), declaration, enabled, flags);
        }
        return null;
    }

    private ProviderInfo providerInfo(String name, JSONObject declaration, boolean enabled, int flags) {
        ProviderInfo info = new ProviderInfo();
        info.name = name;
        info.packageName = app.packageName;
        String process = declaration.isNull("process") ? null : declaration.optString("process", null);
        info.processName = process == null ? app.packageName
                : process.startsWith(":") ? app.packageName + process : process;
        info.applicationInfo = applicationInfo(flags);
        info.authority = declaration.optString("authorities", "");
        info.enabled = enabled;
        info.exported = declaration.optBoolean("exported", false);
        String permission = declaration.optString("permission", null);
        info.readPermission = declaration.optString("readPermission", permission);
        info.writePermission = declaration.optString("writePermission", permission);
        info.grantUriPermissions = declaration.optBoolean("grantUriPermissions", false);
        info.initOrder = declaration.optInt("initOrder", 0);
        return info;
    }

    /**
     * The providers ActivityThread.installContentProviders creates when the app's
     * main process starts: enabled, declared for that process, higher initOrder first
     * (manifest order among equals, the sort is stable).
     */
    List<ProviderInfo> mainProcessProviders() {
        var out = new java.util.ArrayList<ProviderInfo>();
        if (app == null)
            return out;
        for (var component : app.components.entrySet()) {
            JSONObject declaration = component.getValue();
            if (!"provider".equals(declaration.optString("kind")) || !componentEnabled(component.getKey(), declaration))
                continue;
            ProviderInfo info = providerInfo(component.getKey(), declaration, true, 0);
            if (info.processName.equals(app.packageName))
                out.add(info);
        }
        out.sort((a, b) -> Integer.compare(b.initOrder, a.initOrder));
        return out;
    }

    @Override public ProviderInfo resolveContentProvider(String authority, ComponentInfoFlags flags) {
        return resolveContentProvider(authority, (int) flags.getValue());
    }

    ApplicationInfo applicationInfo(long flags) {
        ApplicationInfo ai = new ApplicationInfo();
        ai.packageName = app.packageName;
        ai.processName = app.packageName;
        ai.className = app.applicationClass;
        ai.name = app.applicationClass;
        ai.labelRes = app.applicationLabelResource;
        ai.nonLocalizedLabel = app.applicationLabel;
        ai.theme = app.applicationTheme;
        ai.uid = Integer.parseInt(System.getProperty("dur.app.uid", "10000"));
        ai.minSdkVersion = app.minSdk;
        ai.targetSdkVersion = app.targetSdk;
        ai.enabled = true;
        ai.flags = ApplicationInfo.FLAG_INSTALLED | (app.hasCode ? ApplicationInfo.FLAG_HAS_CODE : 0)
                | (app.debuggable ? ApplicationInfo.FLAG_DEBUGGABLE : 0);
        ai.dataDir = context.getDataDir().getPath();
        ai.sourceDir = app.apkPath;
        ai.publicSourceDir = app.apkPath;
        ai.nativeLibraryDir = app.nativeLibraryDir;
        if (app.splitPaths.length != 0) {
            ai.splitNames = app.splitNames.clone();
            ai.splitSourceDirs = app.splitPaths.clone();
            ai.splitPublicSourceDirs = app.splitPaths.clone();
        }
        if ((flags & PackageManager.GET_META_DATA) != 0)
            ai.metaData = app.metaData();
        return ai;
    }

    @Override public PackageInfo getPackageInfo(String packageName, int flags) throws NameNotFoundException {
        if (!own(packageName))
            throw new NameNotFoundException(packageName);
        PackageInfo pi = new PackageInfo();
        pi.packageName = app.packageName;
        pi.versionName = app.versionName;
        pi.versionCode = app.versionCode;
        pi.setLongVersionCode(app.versionCode);
        pi.applicationInfo = applicationInfo(flags);
        if (app.splitNames.length != 0)
            pi.splitNames = app.splitNames.clone();
        // installed when its private data folder was created on this machine
        File data = context.getDataDir();
        pi.firstInstallTime = data.lastModified();
        pi.lastUpdateTime = new File(app.apkPath == null ? "" : app.apkPath).lastModified();
        if ((flags & PackageManager.GET_PERMISSIONS) != 0)
            pi.requestedPermissions = app.permissions.clone();
        if ((flags & (PackageManager.GET_SIGNATURES | PackageManager.GET_SIGNING_CERTIFICATES)) != 0)
            Unimplemented.report("PackageInfo signatures (GET_SIGNATURES / GET_SIGNING_CERTIFICATES) of " + packageName
                    + ": the host does not read the APK signing block; the fields stay null");
        return pi;
    }

    @Override public PackageInfo getPackageInfo(String packageName, PackageInfoFlags flags) throws NameNotFoundException {
        return getPackageInfo(packageName, (int) flags.getValue());
    }

    @Override public ApplicationInfo getApplicationInfo(String packageName, int flags) throws NameNotFoundException {
        if (!own(packageName))
            throw new NameNotFoundException(packageName);
        return applicationInfo(flags);
    }

    @Override public ApplicationInfo getApplicationInfo(String packageName, ApplicationInfoFlags flags) throws NameNotFoundException {
        return getApplicationInfo(packageName, (int) flags.getValue());
    }

    @Override public CharSequence getApplicationLabel(ApplicationInfo info) {
        return info.loadLabel(this);
    }

    /** AOSP: the framework's sym_def_app_icon (PhoneWindow.installDecor asks for it). */
    @Override public android.graphics.drawable.Drawable getDefaultActivityIcon() {
        return context.getResources().getDrawable(android.R.drawable.sym_def_app_icon, null);
    }

    @Override public Resources getResourcesForApplication(ApplicationInfo info) throws NameNotFoundException {
        return getResourcesForApplication(info.packageName);
    }

    @Override public Resources getResourcesForApplication(String packageName) throws NameNotFoundException {
        if (!own(packageName))
            throw new NameNotFoundException(packageName);
        return context.getResources();
    }

    @Override public CharSequence getText(String packageName, int id, ApplicationInfo info) {
        try {
            return getResourcesForApplication(packageName).getText(id);
        } catch (NameNotFoundException | Resources.NotFoundException e) {
            return null;
        }
    }

    @Override public List<ResolveInfo> queryIntentServices(Intent intent, int flags) {
        return resolve("service", intent, flags);
    }

    @Override public List<ResolveInfo> queryIntentActivities(Intent intent, int flags) {
        return resolve("activity", intent, flags);
    }

    @Override public List<ResolveInfo> queryIntentActivities(Intent intent, ResolveInfoFlags flags) {
        return queryIntentActivities(intent, (int) flags.getValue());
    }

    @Override public List<ResolveInfo> queryIntentContentProviders(Intent intent, int flags) {
        return resolve("provider", intent, flags);
    }

    @Override public List<ResolveInfo> queryIntentContentProviders(Intent intent, ResolveInfoFlags flags) {
        return queryIntentContentProviders(intent, (int) flags.getValue());
    }

    @Override public ResolveInfo resolveActivity(Intent intent, int flags) {
        List<ResolveInfo> found = queryIntentActivities(intent, flags);
        return found.isEmpty() ? null : found.get(0);
    }

    @Override public ResolveInfo resolveActivity(Intent intent, ResolveInfoFlags flags) {
        return resolveActivity(intent, (int) flags.getValue());
    }

    /**
     * AOSP ApplicationPackageManager.getLaunchIntentForPackage: the package's MAIN activity
     * in category INFO, else in category LAUNCHER, as an explicit NEW_TASK intent; null when
     * the package has none. Only this app is installed on the host, so another package has
     * no launch intent, as on a device where that package is not installed.
     */
    @Override public Intent getLaunchIntentForPackage(String packageName) {
        Intent query = new Intent(Intent.ACTION_MAIN);
        query.addCategory(Intent.CATEGORY_INFO);
        query.setPackage(packageName);
        List<ResolveInfo> found = queryIntentActivities(query, 0);
        if (found.isEmpty()) {
            query.removeCategory(Intent.CATEGORY_INFO);
            query.addCategory(Intent.CATEGORY_LAUNCHER);
            found = queryIntentActivities(query, 0);
        }
        if (found.isEmpty())
            return null;
        Intent launch = new Intent(query);
        launch.setFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        launch.setClassName(found.get(0).activityInfo.packageName, found.get(0).activityInfo.name);
        return launch;
    }

    /**
     * This app's own components of one kind (service, activity, provider), resolved as
     * Android's IntentResolver does: an explicit component names one; an implicit intent
     * matches the manifest's <intent-filter>s (action, categories, scheme/host/MIME type).
     * MATCH_DEFAULT_ONLY (activities) also requires android.intent.category.DEFAULT in the
     * filter. The host package registry contains only this app: a lookup scoped to another
     * package, or a component no filter matches, gives an empty list, as on a device
     * where nothing handles the intent.
     */
    private List<ResolveInfo> resolve(String kind, Intent intent, int flags) {
        ComponentName component = intent.getComponent();
        if (component == null && intent.getSelector() != null)
            intent = intent.getSelector();
        component = intent.getComponent();
        String target = component != null ? component.getPackageName() : intent.getPackage();
        if (target != null && !own(target))
            return Collections.emptyList();
        List<ResolveInfo> found = new java.util.ArrayList<>();
        if (app == null)
            return found;
        boolean defaultOnly = "activity".equals(kind) && (flags & MATCH_DEFAULT_ONLY) != 0;
        for (var entry : app.components.entrySet()) {
            JSONObject declaration = entry.getValue();
            if (!kind.equals(declaration.optString("kind")))
                continue;
            int match = component != null
                    ? (component.getClassName().equals(entry.getKey()) ? android.content.IntentFilter.MATCH_CATEGORY_EMPTY : -1)
                    : matchFilters(intent, declaration.optJSONArray("filters"), defaultOnly);
            if (match < 0)
                continue;
            boolean enabled = componentEnabled(entry.getKey(), declaration);
            if (!enabled && (flags & MATCH_DISABLED_COMPONENTS) == 0)
                continue;
            ResolveInfo ri = new ResolveInfo();
            String permission = declaration.optString("permission", null);
            boolean exported = declaration.optBoolean("exported", false);
            switch (kind) {
                case "service": {
                    android.content.pm.ServiceInfo si = new android.content.pm.ServiceInfo();
                    fill(si, entry.getKey(), enabled, exported, flags);
                    si.permission = permission;
                    ri.serviceInfo = si;
                    break;
                }
                case "activity": {
                    android.content.pm.ActivityInfo ai = new android.content.pm.ActivityInfo();
                    fill(ai, entry.getKey(), enabled, exported, flags);
                    ai.permission = permission;
                    ai.theme = declaration.optInt("theme", 0);
                    if (declaration.has("targetActivity"))
                        ai.targetActivity = declaration.optString("targetActivity");
                    ri.activityInfo = ai;
                    break;
                }
                default: {
                    ProviderInfo pi = new ProviderInfo();
                    fill(pi, entry.getKey(), enabled, exported, flags);
                    pi.authority = declaration.optString("authorities", null);
                    pi.readPermission = declaration.optString("readPermission", permission);
                    pi.writePermission = declaration.optString("writePermission", permission);
                    pi.grantUriPermissions = declaration.optBoolean("grantUriPermissions", false);
                    ri.providerInfo = pi;
                    break;
                }
            }
            if (component == null)
                ri.match = match;
            found.add(ri);
        }
        return found;
    }

    private void fill(android.content.pm.ComponentInfo ci, String name, boolean enabled, boolean exported, int flags) {
        ci.name = name;
        ci.packageName = app.packageName;
        ci.processName = app.packageName;
        ci.applicationInfo = applicationInfo(flags);
        ci.enabled = enabled;
        ci.exported = exported;
    }

    /** An <intent-filter> of the manifest (app.json "filters") as Android's IntentFilter. */
    private static android.content.IntentFilter intentFilter(JSONObject f) {
        android.content.IntentFilter filter = new android.content.IntentFilter();
        org.json.JSONArray actions = f.optJSONArray("actions");
        for (int i = 0; actions != null && i < actions.length(); i++)
            filter.addAction(actions.optString(i));
        org.json.JSONArray categories = f.optJSONArray("categories");
        for (int i = 0; categories != null && i < categories.length(); i++)
            filter.addCategory(categories.optString(i));
        org.json.JSONArray data = f.optJSONArray("data");
        for (int i = 0; data != null && i < data.length(); i++) {
            JSONObject d = data.optJSONObject(i);
            if (d == null)
                continue;
            if (d.has("scheme"))
                filter.addDataScheme(d.optString("scheme"));
            if (d.has("host"))
                filter.addDataAuthority(d.optString("host"), d.has("port") ? String.valueOf(d.opt("port")) : null);
            if (d.has("path"))
                filter.addDataPath(d.optString("path"), android.os.PatternMatcher.PATTERN_LITERAL);
            if (d.has("pathPrefix"))
                filter.addDataPath(d.optString("pathPrefix"), android.os.PatternMatcher.PATTERN_PREFIX);
            if (d.has("pathPattern"))
                filter.addDataPath(d.optString("pathPattern"), android.os.PatternMatcher.PATTERN_SIMPLE_GLOB);
            if (d.has("mimeType")) {
                try {
                    filter.addDataType(d.optString("mimeType"));
                } catch (android.content.IntentFilter.MalformedMimeTypeException e) {
                    // PackageParser rejects the filter the same way
                }
            }
        }
        filter.setPriority(f.optInt("priority", 0));
        return filter;
    }

    /** IntentFilter.match of the component's filters: the first match (>= 0), or < 0. */
    private int matchFilters(Intent intent, org.json.JSONArray filters, boolean defaultOnly) {
        for (int i = 0; filters != null && i < filters.length(); i++) {  // no filters: reached only explicitly
            android.content.IntentFilter filter = intentFilter(filters.optJSONObject(i));
            if (defaultOnly && !filter.hasCategory(Intent.CATEGORY_DEFAULT))
                continue;
            int match = filter.match(intent.getAction(), intent.resolveTypeIfNeeded(context.getContentResolver()),
                    intent.getScheme(), intent.getData(), intent.getCategories(), "HostPackageManager");
            if (match >= 0)
                return match;
        }
        return -1;
    }

    @Override public List<ResolveInfo> queryIntentServices(Intent intent, ResolveInfoFlags flags) {
        return queryIntentServices(intent, (int) flags.getValue());
    }

    /** Installed from the files given to the recompiler, never as an instant app. */
    @Override public boolean isInstantApp() {
        return false;
    }

    @Override public boolean isInstantApp(String packageName) {
        return false;
    }

    /** The app's services, as its manifest declares them. */
    @Override public android.content.pm.ServiceInfo getServiceInfo(ComponentName component, int flags)
            throws NameNotFoundException {
        JSONObject declaration = component == null || !own(component.getPackageName()) ? null
                : app.components.get(component.getClassName());
        if (declaration == null || !"service".equals(declaration.optString("kind")))
            throw new NameNotFoundException(String.valueOf(component));
        boolean enabled = componentEnabled(component.getClassName(), declaration);
        if (!enabled && (flags & MATCH_DISABLED_COMPONENTS) == 0)
            throw new NameNotFoundException(String.valueOf(component));
        android.content.pm.ServiceInfo si = new android.content.pm.ServiceInfo();
        si.name = component.getClassName();
        si.packageName = app.packageName;
        si.processName = app.packageName;
        si.enabled = enabled;
        si.exported = declaration.optBoolean("exported", false);
        si.permission = declaration.optString("permission", null);
        si.applicationInfo = applicationInfo(flags);
        if ((flags & PackageManager.GET_META_DATA) != 0)
            Unimplemented.report("ServiceInfo.metaData of " + si.name + ": <service> meta-data is not read from the manifest");
        return si;
    }

    @Override public android.content.pm.ServiceInfo getServiceInfo(ComponentName component, ComponentInfoFlags flags)
            throws NameNotFoundException {
        return getServiceInfo(component, (int) flags.getValue());
    }

    /** The app's broadcast receivers, as its manifest declares them. */
    @Override public android.content.pm.ActivityInfo getReceiverInfo(ComponentName component, int flags)
            throws NameNotFoundException {
        JSONObject declaration = component == null || !own(component.getPackageName()) ? null
                : app.components.get(component.getClassName());
        if (declaration == null || !"receiver".equals(declaration.optString("kind")))
            throw new NameNotFoundException(String.valueOf(component));
        boolean enabled = componentEnabled(component.getClassName(), declaration);
        if (!enabled && (flags & MATCH_DISABLED_COMPONENTS) == 0)
            throw new NameNotFoundException(String.valueOf(component));
        android.content.pm.ActivityInfo ri = new android.content.pm.ActivityInfo();
        ri.name = component.getClassName();
        ri.packageName = app.packageName;
        ri.processName = app.packageName;
        ri.enabled = enabled;
        ri.exported = declaration.optBoolean("exported", false);
        ri.permission = declaration.optString("permission", null);
        ri.applicationInfo = applicationInfo(flags);
        if ((flags & PackageManager.GET_META_DATA) != 0)
            Unimplemented.report("ActivityInfo.metaData of receiver " + ri.name + ": <receiver> meta-data is not read from the manifest");
        return ri;
    }

    @Override public android.content.pm.ActivityInfo getReceiverInfo(ComponentName component, ComponentInfoFlags flags)
            throws NameNotFoundException {
        return getReceiverInfo(component, (int) flags.getValue());
    }

    /** The app's activities, as its manifest declares them (component-level meta-data is not read). */
    @Override public android.content.pm.ActivityInfo getActivityInfo(android.content.ComponentName component, int flags)
            throws NameNotFoundException {
        if (component == null || !own(component.getPackageName()) || !app.activities.contains(component.getClassName()))
            throw new NameNotFoundException(String.valueOf(component));
        android.content.pm.ActivityInfo ai = new android.content.pm.ActivityInfo();
        ai.name = component.getClassName();
        ai.packageName = app.packageName;
        ai.processName = app.packageName;
        JSONObject declaration = app.components.get(ai.name);
        ai.enabled = declaration == null || componentEnabled(ai.name, declaration);
        // android:theme of the <activity>; getThemeResource() falls back to the application's
        ai.theme = declaration == null ? 0 : declaration.optInt("theme", 0);
        ai.exported = declaration != null && declaration.optBoolean("exported", false);
        if (declaration != null && declaration.has("targetActivity"))
            ai.targetActivity = declaration.optString("targetActivity");
        ai.applicationInfo = applicationInfo(flags);
        if ((flags & PackageManager.GET_META_DATA) != 0)
            Unimplemented.report("ActivityInfo.metaData of " + ai.name + ": <activity> meta-data is not read from the manifest");
        return ai;
    }

    @Override public android.content.pm.ActivityInfo getActivityInfo(android.content.ComponentName component,
            ComponentInfoFlags flags) throws NameNotFoundException {
        return getActivityInfo(component, (int) flags.getValue());
    }

    /** Not installed from a store: the app runs from the files the user gave the recompiler. */
    @Override public String getInstallerPackageName(String packageName) {
        if (!own(packageName))
            throw new IllegalArgumentException("Unknown package: " + packageName);
        return null;
    }

    @Override public int checkPermission(String permName, String packageName) {
        // install-time grant of what the manifest requests; runtime (dangerous) permissions
        // are never granted by the host, as no user has granted them
        if (!own(packageName))
            return PERMISSION_DENIED;
        for (String p : app.permissions)
            if (p.equals(permName))
                return isRuntimePermission(p) ? PERMISSION_DENIED : PERMISSION_GRANTED;
        return PERMISSION_DENIED;
    }

    private static boolean isRuntimePermission(String p) {
        switch (p) {
            case "android.permission.INTERNET":
            case "android.permission.ACCESS_NETWORK_STATE":
            case "android.permission.ACCESS_WIFI_STATE":
            case "android.permission.WAKE_LOCK":
            case "android.permission.VIBRATE":
            case "android.permission.RECEIVE_BOOT_COMPLETED":
            case "android.permission.FOREGROUND_SERVICE":
            case "com.android.vending.BILLING":
            case "com.google.android.gms.permission.AD_ID":
                return false;
            default:
                return true;  // unknown or dangerous: not granted on the host
        }
    }

    @Override public boolean hasSystemFeature(String name) {
        return hasSystemFeature(name, 0);
    }

    @Override public boolean hasSystemFeature(String name, int version) {
        // a Windows PC exposes none of Android's optional device features to the app
        android.util.Log.i("dur-host", "PackageManager.hasSystemFeature(" + name + ") -> false (Windows host, SDK " + Build.VERSION.SDK_INT + ")");
        return false;
    }
}
