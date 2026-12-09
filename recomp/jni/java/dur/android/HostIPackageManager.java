package dur.android;

import android.os.Process;

/**
 * The "package" binder service (IPackageManager), what framework code reaches
 * through ActivityThread.getPackageManager(). The process runs one app, so the
 * app's uid has exactly the app's package. Everything else of IPackageManager
 * reports itself as not implemented (DurIPackageManagerBase); the app-facing
 * PackageManager is HostPackageManager.
 */
final class HostIPackageManager extends dur.android.gen.DurIPackageManagerBase {
    private final String packageName;

    HostIPackageManager(HostContext context) {
        this.packageName = context.getPackageName();
    }

    @Override public String[] getPackagesForUid(int uid) {
        return uid == Process.myUid() ? new String[] { packageName } : null;
    }

    @Override public String getNameForUid(int uid) {
        return uid == Process.myUid() ? packageName : null;
    }
}
