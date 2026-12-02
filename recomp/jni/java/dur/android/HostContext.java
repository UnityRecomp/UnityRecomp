package dur.android;

import android.content.Context;
import android.content.ContextWrapper;
import java.io.File;

/**
 * The app's Context on the host. Directories map to real folders inside the
 * isolated data folder (the same layout as /data/data/PACKAGE and the external
 * storage on a device). Anything not provided here is delegated to a null base
 * and fails with a Java exception, which Unity reports like on a device: no
 * service answers on Android's behalf.
 */
public class HostContext extends ContextWrapper {
    private final File root;
    private final String packageName;

    public HostContext(String dataDir, String packageName) {
        super(null);
        this.root = new File(dataDir);
        this.packageName = packageName;
    }

    private File dir(String path) {
        File f = new File(root, path);
        f.mkdirs();
        return f;
    }

    @Override public Context getApplicationContext() { return this; }
    @Override public Context getBaseContext() { return this; }
    @Override public String getPackageName() { return packageName; }
    @Override public String getOpPackageName() { return packageName; }
    @Override public File getDataDir() { return dir("data"); }
    @Override public File getFilesDir() { return dir("data/files"); }
    @Override public File getCacheDir() { return dir("data/cache"); }
    @Override public File getCodeCacheDir() { return dir("data/code_cache"); }
    @Override public File getNoBackupFilesDir() { return dir("data/no_backup"); }
    @Override public File getDir(String name, int mode) { return dir("data/app_" + name); }
    @Override public File getDatabasePath(String name) { return new File(dir("data/databases"), name); }
    @Override public File getFileStreamPath(String name) { return new File(getFilesDir(), name); }

    @Override public File getExternalFilesDir(String type) {
        return dir("external/Android/data/" + packageName + "/files" + (type == null ? "" : "/" + type));
    }
    @Override public File[] getExternalFilesDirs(String type) { return new File[] { getExternalFilesDir(type) }; }
    @Override public File getExternalCacheDir() { return dir("external/Android/data/" + packageName + "/cache"); }
    @Override public File[] getExternalCacheDirs() { return new File[] { getExternalCacheDir() }; }
    @Override public File getObbDir() { return dir("external/Android/obb/" + packageName); }
    @Override public File[] getObbDirs() { return new File[] { getObbDir() }; }

    @Override public Object getSystemService(String name) { return HostServices.get(this, name); }

    // The host has no autofill service: an Activity attached to this context keeps no client.
    @Override public void setAutofillClient(android.view.autofill.AutofillManager.AutofillClient client) {}
    @Override public android.view.autofill.AutofillManager.AutofillClient getAutofillClient() { return null; }
}
