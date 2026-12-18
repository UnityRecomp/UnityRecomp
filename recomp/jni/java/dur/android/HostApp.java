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
    final String[] splitNames, splitPaths;
    final String nativeLibraryDir;  // the APK's lib/arm64-v8a, extracted as the installer does; null if it has none
    final String applicationClass;  // <application android:name>, or null
    final String launcherActivity;
    final String applicationLabel;
    final int applicationLabelResource;
    final int applicationTheme;
    final boolean hasCode, debuggable;
    final String[] permissions;
    final JSONArray meta;
    final java.util.Set<String> activities = new java.util.HashSet<>();  // <activity>/<activity-alias> names
    // manifest order: providers are installed in it (then by initOrder), as on Android
    final java.util.Map<String, JSONObject> components = new java.util.LinkedHashMap<>();

    private HostApp(JSONObject j) throws org.json.JSONException {
        packageName = j.getString("package");
        versionCode = j.optInt("versionCode", 0);
        versionName = j.isNull("versionName") ? null : j.optString("versionName", null);
        minSdk = j.optInt("minSdk", 1);
        targetSdk = j.optInt("targetSdk", minSdk);
        apkPath = resolveApk(j.optString("apk", null));
        JSONArray splits = j.optJSONArray("splits");
        int splitCount = splits == null ? 0 : splits.length();
        // Android's package parser publishes splits ordered by name (ApkLite /
        // PackageParser sort them), and callers rely on it: Play Core finds an
        // install-time asset pack with Arrays.binarySearch(PackageInfo.splitNames).
        // Keep each path next to its name while sorting.
        JSONObject[] ordered = new JSONObject[splitCount];
        for (int i = 0; i < splitCount; i++)
            ordered[i] = splits.getJSONObject(i);
        java.util.Arrays.sort(ordered, java.util.Comparator.comparing((JSONObject s) -> s.optString("name")));
        splitNames = new String[splitCount];
        splitPaths = new String[splitCount];
        for (int i = 0; i < splitCount; i++) {
            splitNames[i] = ordered[i].getString("name");
            splitPaths[i] = resolveApk(ordered[i].getString("apk"));
        }
        nativeLibraryDir = resolveApk(j.optString("nativeLibraryDir", null));
        launcherActivity = j.isNull("launcher") ? null : j.optString("launcher", null);
        JSONObject app = j.optJSONObject("application");
        JSONArray label = app == null ? null : app.optJSONArray("label");
        applicationLabel = label != null && "string".equals(label.optString(0)) ? label.optString(1, null) : null;
        applicationLabelResource = label != null && "ref".equals(label.optString(0)) ? label.optInt(1, 0) : 0;
        JSONArray theme = app == null ? null : app.optJSONArray("theme");
        applicationTheme = theme != null && "ref".equals(theme.optString(0)) ? theme.optInt(1, 0) : 0;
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
                activities.add(qualifiedName(a));
        }
        JSONArray declarations = j.optJSONArray("components");
        for (int i = 0; declarations != null && i < declarations.length(); i++) {
            JSONObject declaration = declarations.getJSONObject(i);
            String name = declaration.optString("name", null);
            if (name != null)
                components.put(qualifiedName(name), declaration);
        }
    }

    private String qualifiedName(String name) {
        if (name.startsWith("."))
            return packageName + name;
        return name.indexOf('.') < 0 ? packageName + "." + name : name;
    }

    private static String resolveApk(String source) {
        if (source == null)
            return null;
        File apk = new File(source);
        String gameDir = System.getProperty("dur.game.dir");
        return !apk.isAbsolute() && gameDir != null ? new File(gameDir, source).getPath() : apk.getPath();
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
