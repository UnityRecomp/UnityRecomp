package dur.android;

/**
 * The "storagestats" service (IStorageStatsManager) of the host, behind
 * android.app.usage.StorageStatsManager. Volumes as HostStorageManager: the
 * internal one is the app's data folder, measured on its Windows volume
 * (java.io.File: GetDiskFreeSpaceExW, 64-bit). No quotas or reserved space on
 * the host. Per-package and per-user statistics are not implemented
 * (DurStorageStatsManagerBase reports them).
 */
final class HostStorageStatsManager extends dur.android.gen.DurStorageStatsManagerBase {
    private final HostContext context;

    HostStorageStatsManager(HostContext context) {
        this.context = context;
    }

    @Override public boolean isQuotaSupported(String volumeUuid, String callingPackage) { return false; }

    @Override public boolean isReservedSupported(String volumeUuid, String callingPackage) { return false; }

    @Override public long getTotalBytes(String volumeUuid, String callingPackage) {
        return HostStorageManager.volumeFolder(context, volumeUuid).getTotalSpace();
    }

    /** Free space the app can use; on a device also the cache it could clear (none is cleared for it here). */
    @Override public long getFreeBytes(String volumeUuid, String callingPackage) {
        return HostStorageManager.volumeFolder(context, volumeUuid).getUsableSpace();
    }

    @Override public long getCacheBytes(String volumeUuid, String callingPackage) {
        HostStorageManager.volumeFolder(context, volumeUuid);
        return HostStorageManager.cacheBytes(context);
    }
}
