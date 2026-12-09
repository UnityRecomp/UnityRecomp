package dur.android;

public final class FrameworkLog {
    private FrameworkLog() {}

    public static void warn(String message) {
        android.util.Log.w("AndroidFramework", message);
    }
    public static void writeServiceManagerSlow(int milliseconds, String service) {
        android.util.Log.w("ServiceManager", "Slow Windows binder lookup (" + milliseconds + " ms): " + service);
    }

    public static void writeServiceManagerStats(int calls, int elapsed, int duration) {
        android.util.Log.i("ServiceManager", "Windows binder lookups: " + calls
                + ", total duration " + elapsed + " ms in " + duration + " ms");
    }
}
