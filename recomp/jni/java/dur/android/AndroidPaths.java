package dur.android;

import java.io.File;
import java.io.IOException;

/**
 * java.io.File paths as the app's code expects them on Android, where the name
 * separator is '/' (File.separatorChar). HotSpot on Windows joins and normalizes
 * paths with '\', so code that builds a zip entry or asset name with
 * new File("assets", name).getPath(), or splits a path on File.separator, gets
 * names that exist nowhere. The APK's classes are linked to these methods instead
 * of File's own (tools/java_runtime.py, java_gen AndroidPathsRewriter); Windows
 * accepts '/' in file names, so the paths still open the same files.
 */
public final class AndroidPaths {
    private AndroidPaths() {}

    public static final String SEPARATOR = "/";
    public static final char SEPARATOR_CHAR = '/';

    static String slash(String s) {
        return s == null ? null : s.replace('\\', '/');
    }

    public static String getPath(File f) { return slash(f.getPath()); }

    public static String getAbsolutePath(File f) { return slash(f.getAbsolutePath()); }

    public static String getCanonicalPath(File f) throws IOException { return slash(f.getCanonicalPath()); }

    public static String getParent(File f) { return slash(f.getParent()); }

    public static String toString(File f) { return slash(f.toString()); }
}
