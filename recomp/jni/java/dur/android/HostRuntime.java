package dur.android;

import android.app.Activity;
import android.content.Intent;
import android.os.Looper;
import java.io.File;
import java.lang.reflect.Field;
import java.util.concurrent.CountDownLatch;

/**
 * Android application environment for a Unity game running on Windows
 * (UnityRecomp, layer 3 of the Android compatibility layer).
 *
 * The AOSP framework classes come from Robolectric's android-all jar; what an
 * Android device provides around them (the app's main thread and Looper, the
 * Activity Unity registers itself with, the app's private directories) is
 * provided here by the host. Directories are real folders inside the game's
 * isolated data folder. Called once, from native code, after the VM starts.
 */
public final class HostRuntime {
    public static volatile HostContext context;
    public static volatile Activity activity;
    public static volatile Thread mainThread;

    private HostRuntime() {}

    /** Starts the main Looper thread, creates the Activity on it and publishes it to Unity's Java side. */
    public static String start(String dataDir, String packageName) throws InterruptedException {
        new File(dataDir).mkdirs();
        context = new HostContext(dataDir, packageName);
        CountDownLatch ready = new CountDownLatch(1);
        Throwable[] failure = new Throwable[1];
        mainThread = new Thread(() -> {
            try {
                Looper.prepareMainLooper();
                HostActivity a = new HostActivity(context);
                a.setIntent(new Intent(Intent.ACTION_MAIN));
                activity = a;
            } catch (Throwable t) {
                failure[0] = t;
            } finally {
                ready.countDown();
            }
            if (failure[0] == null)
                Looper.loop();
        }, "main");
        mainThread.setDaemon(true);
        mainThread.start();
        ready.await();
        if (failure[0] != null)
            return "main thread failed: " + failure[0];
        return publishToUnity();
    }

    /** UnityPlayer.currentActivity / currentContext, as UnityPlayerActivity.onCreate sets them on a device. */
    private static String publishToUnity() {
        try {
            Class<?> up = Class.forName("com.unity3d.player.UnityPlayer");
            Field act = up.getField("currentActivity");
            act.set(null, activity);
            try {
                up.getField("currentContext").set(null, activity);
            } catch (NoSuchFieldException ignored) {
            }
            return "ok: UnityPlayer.currentActivity set, main Looper on thread '" + mainThread.getName() + "'";
        } catch (ClassNotFoundException e) {
            return "ok: no com.unity3d.player.UnityPlayer on the class path (Activity created, not published)";
        } catch (Throwable t) {
            return "UnityPlayer.currentActivity not set: " + t;
        }
    }
}
