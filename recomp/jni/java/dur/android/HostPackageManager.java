package dur.android;

import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.content.pm.DurPackageManagerBase;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.content.res.Resources;
import android.os.Build;
import java.io.File;
import java.util.Collections;
import java.util.List;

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

    ApplicationInfo applicationInfo(long flags) {
        ApplicationInfo ai = new ApplicationInfo();
        ai.packageName = app.packageName;
        ai.processName = app.packageName;
        ai.className = app.applicationClass;
        ai.name = app.applicationClass;
        ai.labelRes = app.applicationLabelResource;
        ai.nonLocalizedLabel = app.applicationLabel;
        ai.uid = Integer.parseInt(System.getProperty("dur.app.uid", "10000"));
        ai.minSdkVersion = app.minSdk;
        ai.targetSdkVersion = app.targetSdk;
        ai.enabled = true;
        ai.flags = ApplicationInfo.FLAG_INSTALLED | (app.hasCode ? ApplicationInfo.FLAG_HAS_CODE : 0)
                | (app.debuggable ? ApplicationInfo.FLAG_DEBUGGABLE : 0);
        ai.dataDir = context.getDataDir().getPath();
        ai.sourceDir = app.apkPath;
        ai.publicSourceDir = app.apkPath;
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
        ComponentName component = intent.getComponent();
        if (component == null && intent.getSelector() != null)
            intent = intent.getSelector();
        component = intent.getComponent();
        String target = component != null ? component.getPackageName() : intent.getPackage();
        // The host package registry contains only this app. A lookup scoped to
        // any other package has no matching services.
        if (target != null && !own(target))
            return Collections.emptyList();
        return super.queryIntentServices(intent, flags);
    }

    @Override public List<ResolveInfo> queryIntentServices(Intent intent, ResolveInfoFlags flags) {
        return queryIntentServices(intent, (int) flags.getValue());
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
        ai.enabled = true;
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
