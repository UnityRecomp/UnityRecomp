package dur.android;

import android.os.Environment;
import android.os.ParcelableException;
import android.os.Process;
import android.os.UserHandle;
import android.os.storage.StorageManager;
import android.os.storage.StorageVolume;
import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;

/**
 * The "mount" service (IStorageManager) of the host. The device has one
 * volume, the primary emulated shared storage, as on a phone without SD card:
 * a real folder, the isolated data folder's "external" directory (the same one
 * Context.getExternalFilesDir uses), always mounted. The private internal
 * volume (StorageManager.UUID_PRIVATE_INTERNAL, /data on a device) is the
 * isolated data folder. Space figures are those of the Windows volume holding
 * these folders (java.io.File: GetDiskFreeSpaceExW, 64-bit). Anything else of
 * IStorageManager reports itself as not implemented (DurStorageManagerBase).
 */
final class HostStorageManager extends dur.android.gen.DurStorageManagerBase {
    private final HostContext context;
    private final File root;

    HostStorageManager(HostContext context) {
        this.context = context;
        this.root = context.externalStorageRoot();
    }

    private StorageVolume primary() {
        return new StorageVolume("emulated;0", root, root, "Internal shared storage", true, false, true, false,
                false, 0L, UserHandle.getUserHandleForUid(Process.myUid()), null, null, Environment.MEDIA_MOUNTED);
    }

    /** The host folder of a volume uuid: internal (null) is the app's data folder, primary_physical the shared storage. */
    static File volumeFolder(HostContext context, String volumeUuid) {
        if (volumeUuid == null)  // StorageManager.UUID_PRIVATE_INTERNAL
            return context.getDataDir();
        if (StorageManager.UUID_PRIMARY_PHYSICAL.equals(volumeUuid))
            return context.externalStorageRoot();
        // as StorageManagerService for a volume that is not mounted
        throw new ParcelableException(new FileNotFoundException("Failed to find storage device for UUID " + volumeUuid));
    }

    /** Bytes in a folder tree (the app's cache directories). */
    static long sizeOf(File f) {
        if (f.isFile())
            return f.length();
        long n = 0;
        File[] l = f.listFiles();
        if (l != null)
            for (File c : l)
                n += sizeOf(c);
        return n;
    }

    static long cacheBytes(HostContext context) {
        return sizeOf(context.getCacheDir()) + sizeOf(context.getCodeCacheDir()) + sizeOf(context.getExternalCacheDir());
    }

    @Override public StorageVolume[] getVolumeList(int userId, String callingPackage, int flags) {
        return new StorageVolume[] { primary() };
    }

    @Override public String getPrimaryStorageUuid() { return StorageManager.UUID_PRIVATE_INTERNAL; }

    @Override public String getMountedObbPath(String rawPath) { return null; }

    @Override public boolean isObbMounted(String rawPath) { return false; }

    @Override public int getExternalStorageMountMode(int uid, String packageName) {
        return StorageManager.MOUNT_MODE_EXTERNAL_DEFAULT;
    }

    /**
     * What the app may still write on the volume: on a device the free space plus the
     * cache the system would clear for it. On the host nothing else clears the app's
     * cache, so it is the volume's space available to this user.
     */
    @Override public long getAllocatableBytes(String volumeUuid, int flags, String callingPackage) {
        return volumeFolder(context, volumeUuid).getUsableSpace();
    }

    /** Succeeds when the volume has the space; otherwise IOException, as StorageManagerService. */
    @Override public void allocateBytes(String volumeUuid, long bytes, int flags, String callingPackage) {
        File f = volumeFolder(context, volumeUuid);
        long usable = f.getUsableSpace();
        if (usable < bytes)
            throw new ParcelableException(new IOException(
                    "Failed to allocate " + bytes + " bytes on " + f + ": " + usable + " available"));
    }

    @Override public long getCacheSizeBytes(String volumeUuid, int uid) {
        volumeFolder(context, volumeUuid);
        return cacheBytes(context);
    }
}
