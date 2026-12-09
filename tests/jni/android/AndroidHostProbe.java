package dur.test;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.Context;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.util.LongSparseArray;
import android.view.WindowManager;
import dur.android.HostRuntime;
import java.io.File;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

// Layer 3 checks (tests/jni/android_host_test.cpp): the AOSP framework from
// android-all running on the host natives and the dur.android host, no game.
public final class AndroidHostProbe {
    private static int failures;
    private static final StringBuilder report = new StringBuilder();
    private static volatile boolean unityCallbackRan;

    public static boolean unityCallbackPassed() {
        return unityCallbackRan;
    }

    private static void check(boolean ok, String what) {
        report.append(ok ? "  ok   " : "  FAIL ").append(what).append('\n');
        if (!ok) failures++;
    }

    public static String run(int expectedSdk, String expectedRelease) throws Exception {
        check(Build.VERSION.SDK_INT == expectedSdk, "Build.VERSION.SDK_INT = " + Build.VERSION.SDK_INT);
        check(expectedRelease.equals(Build.VERSION.RELEASE), "Build.VERSION.RELEASE = " + Build.VERSION.RELEASE);
        check("UnityRecomp".equals(Build.MANUFACTURER), "Build.MANUFACTURER identifies the host: " + Build.MANUFACTURER);

        Looper main = Looper.getMainLooper();
        check(main != null && main.getThread().getName().equals("main"), "main Looper on thread 'main'");
        CountDownLatch done = new CountDownLatch(1);
        String[] ranOn = new String[1];
        long t0 = SystemClock.uptimeMillis();
        new Handler(main).postDelayed(() -> { ranOn[0] = Thread.currentThread().getName(); done.countDown(); }, 50);
        boolean ran = done.await(5, TimeUnit.SECONDS);
        long waited = SystemClock.uptimeMillis() - t0;
        check(ran && "main".equals(ranOn[0]), "Handler.postDelayed ran on the main thread");
        check(waited >= 45, "postDelayed waited (" + waited + " ms)");

        Thread unityThread = Thread.currentThread();
        check(Looper.myLooper() != null && Looper.myLooper() != main, "Unity and Android UI have separate Loopers");
        Handler unity = new Handler();
        new Handler(main).post(() -> unity.postDelayed(() ->
                unityCallbackRan = Thread.currentThread() == unityThread && Looper.getMainLooper() == main, 25));

        Activity a = HostRuntime.activity;
        check(a != null, "Activity created");
        check(a != null && "dur.test.app".equals(a.getPackageName()), "package name");
        File files = a != null ? a.getFilesDir() : null;
        check(files != null && files.isDirectory(), "getFilesDir is a real folder: " + files);
        check(a != null && a.getExternalFilesDir(null).isDirectory(), "external files dir");
        WindowManager wm = a == null ? null : a.getSystemService(WindowManager.class);
        check(wm != null && wm == a.getWindowManager()
                && wm.getMaximumWindowMetrics().getBounds().width() > 0
                && wm.getMaximumWindowMetrics().getDensity() > 0, "Activity exposes maximum Windows display metrics");
        check(wm != null && wm.getCurrentWindowMetrics().getBounds().width() == 320
                && wm.getCurrentWindowMetrics().getBounds().height() == 480,
                "Activity exposes the Windows client rectangle");

        ActivityManager am = a == null ? null : (ActivityManager) a.getSystemService(Context.ACTIVITY_SERVICE);
        ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
        if (am != null) am.getMemoryInfo(mi);
        check(am != null && mi.totalMem > (256L << 20) && mi.availMem > 0 && mi.availMem <= mi.totalMem,
              "ActivityManager memory: " + (mi.totalMem >> 20) + " MiB total");
        check(a != null && a.getSystemService("no.such.service") == null, "unknown service is null, as on Android");

        check(SystemClock.uptimeMillis() > 0 && SystemClock.elapsedRealtime() >= SystemClock.uptimeMillis(),
              "SystemClock uptime <= elapsedRealtime");
        check(Log.i("dur-test", "hello from android.util.Log") > 0, "android.util.Log");
        LongSparseArray<String> sparse = new LongSparseArray<>();
        for (long i = 0; i < 100; i++) sparse.put(i * 7, "v" + i);
        check(sparse.size() == 100 && "v99".equals(sparse.get(693)), "LongSparseArray (VMRuntime.newUnpaddedArray)");

        return (failures == 0 ? "PASS\n" : "FAIL (" + failures + ")\n") + report;
    }
}
