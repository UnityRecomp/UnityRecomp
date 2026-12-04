package dur.android;

import android.os.Bundle;
import android.util.Log;
import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import org.json.JSONArray;
import org.json.JSONObject;

/**
 * What the app's AndroidManifest.xml declares, read from java/app.json in the game
 * folder (written by tools/java_runtime.py from the original APK). Everything here
 * is the app's own data; nothing is made up for it.
 */
final class HostApp {
    final String packageName;
    final int versionCode;
    final String versionName;
    final int minSdk, targetSdk;
    final String apkPath;          // the original base APK (read only)
    final String applicationClass;  // <application android:name>, or null
    final String launcherActivity;
    final String applicationLabel;
    final int applicationLabelResource;
    final boolean hasCode, debuggable;
    final String[] permissions;
    final JSONArray meta;
    final java.util.Set<String> activities = new java.util.HashSet<>();  // <activity>/<activity-alias> names

    private HostApp(JSONObject j) throws org.json.JSONException {
        packageName = j.getString("package");
        versionCode = j.optInt("versionCode", 0);
        versionName = j.isNull("versionName") ? null : j.optString("versionName", null);
        minSdk = j.optInt("minSdk", 1);
        targetSdk = j.optInt("targetSdk", minSdk);
        String source = j.optString("apk", null);
        File apk = source == null ? null : new File(source);
        if (apk != null && !apk.isAbsolute()) {
            String gameDir = System.getProperty("dur.game.dir");
            if (gameDir != null)
                apk = new File(gameDir, source);
        }
        apkPath = apk == null ? null : apk.getPath();
        launcherActivity = j.isNull("launcher") ? null : j.optString("launcher", null);
        JSONObject app = j.optJSONObject("application");
        JSONArray label = app == null ? null : app.optJSONArray("label");
        applicationLabel = label != null && "string".equals(label.optString(0)) ? label.optString(1, null) : null;
        applicationLabelResource = label != null && "ref".equals(label.optString(0)) ? label.optInt(1, 0) : 0;
        applicationClass = app != null && app.has("name") ? app.getJSONArray("name").optString(1, null) : null;
        hasCode = app == null || !app.has("hasCode") || app.getJSONArray("hasCode").optBoolean(1, true);
        debuggable = app != null && app.has("debuggable") && app.getJSONArray("debuggable").optBoolean(1, false);
        JSONArray p = j.optJSONArray("permissions");
        permissions = new String[p == null ? 0 : p.length()];
        for (int i = 0; i < permissions.length; i++)
            permissions[i] = p.getString(i);
        meta = j.optJSONArray("meta") != null ? j.getJSONArray("meta") : new JSONArray();
        JSONArray acts = j.optJSONArray("activities");
        for (int i = 0; acts != null && i < acts.length(); i++) {
            String a = acts.optString(i, null);
            if (a != null)
                activities.add(a.startsWith(".") ? packageName + a : a);
        }
    }

    static HostApp load(String packageName) {
        String dir = System.getProperty("dur.game.dir");
        File f = dir == null ? null : new File(dir, "java" + File.separator + "app.json");
        try {
            if (f != null && f.exists()) {
                HostApp a = new HostApp(new JSONObject(new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8)));
                if (a.packageName.equals(packageName))
                    return a;
                Log.e("dur-host", "app.json is for " + a.packageName + ", not " + packageName);
            } else
                Log.e("dur-host", "app.json not found (" + f + "): run dur.bat jvm GAME");
        } catch (Exception e) {
            Log.e("dur-host", "app.json unreadable: " + e);
        }
        return null;
    }

    /** <application><meta-data> as Android's package parser stores it (string, int, boolean, float). */
    Bundle metaData() {
        Bundle b = new Bundle();
        for (int i = 0; i < meta.length(); i++) {
            JSONObject m = meta.optJSONObject(i);
            if (m != null)
                try {
                    putMeta(b, m);
                } catch (org.json.JSONException e) {
                    Log.e("dur-host", "app.json meta-data " + m + ": " + e);
                }
        }
        return b;
    }

    private static void putMeta(Bundle b, JSONObject m) throws org.json.JSONException {
        String name = m.optString("name", null), kind = m.optString("kind");
        if (name != null)
            switch (kind) {
                case "string": b.putString(name, m.getString("value")); break;
                case "int": b.putInt(name, m.getInt("value")); break;
                case "bool": b.putBoolean(name, m.getBoolean("value")); break;
                case "float": b.putFloat(name, (float) m.getDouble("value")); break;
                default:
                    // a resource reference (@integer/..., @string/...): its value lives in
                    // resources.arsc, which the host does not resolve yet
                    Log.w("dur-host", "meta-data " + name + " is a resource reference (0x"
                            + Long.toHexString(m.optLong("value")) + "): not resolved on the host, left out");
            }
    }
}
