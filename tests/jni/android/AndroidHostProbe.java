package dur.test;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.os.Binder;
import android.os.Bundle;
import android.os.Build;
import android.os.Handler;
import android.os.IInterface;
import android.os.IServiceManager;
import android.os.Looper;
import android.os.Parcel;
import android.os.Process;
import android.os.ServiceManager;
import android.os.SystemClock;
import android.util.Log;
import android.util.LongSparseArray;
import android.view.WindowManager;
import dur.android.HostRuntime;
import dur.android.HostServiceManager;
import java.io.File;
import java.util.Arrays;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

// Layer 3 checks (tests/jni/android_host_test.cpp): the AOSP framework from
// android-all running on the host natives and the dur.android host, no game.
public final class AndroidHostProbe {
    private static int failures;
    private static final StringBuilder report = new StringBuilder();
    private static volatile boolean unityCallbackRan;

    public static final class FinishingActivity extends Activity {
        static final ConcurrentLinkedQueue<String> events = new ConcurrentLinkedQueue<>();
        static volatile CountDownLatch destroyed;

        @Override public ApplicationInfo getApplicationInfo() {
            ApplicationInfo info = new ApplicationInfo();
            info.targetSdkVersion = 34;
            return info;
        }

        @Override protected void onCreate(Bundle state) {
            super.onCreate(state);
            events.add("create");
            if (getIntent().getBooleanExtra("finish-on-create", false)) finish();
        }

        @Override protected void onStart() {
            super.onStart();
            events.add("start");
            if (getIntent().getBooleanExtra("finish-on-start", false)) finish();
        }
        @Override protected void onResume() { super.onResume(); events.add("resume"); }
        @Override protected void onPostResume() { super.onPostResume(); finish(); }
        @Override protected void onPause() { super.onPause(); events.add("pause"); }
        @Override protected void onStop() { super.onStop(); events.add("stop"); }
        @Override protected void onDestroy() {
            super.onDestroy();
            events.add("destroy");
            destroyed.countDown();
        }
    }

    private static boolean activityLifecycle(String finishAt, String expected) throws Exception {
        var launcher = Class.forName("dur.android.HostActivityLauncher");
        var launch = launcher.getDeclaredMethod("start", Activity.class, String.class, Intent.class, String.class, int.class);
        launch.setAccessible(true);
        FinishingActivity.events.clear();
        FinishingActivity.destroyed = new CountDownLatch(1);
        launch.invoke(null, null, null, new Intent().putExtra(finishAt, true),
                FinishingActivity.class.getName(), -1);
        return FinishingActivity.destroyed.await(5, TimeUnit.SECONDS) &&
                expected.equals(String.join(",", FinishingActivity.events));
    }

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
        long hostPid = ProcessHandle.current().pid();
        check(Process.myPid() == hostPid && Binder.getCallingPid() == hostPid,
                "Android Process and local Binder report the Windows process ID");
        var running = am == null ? null : am.getRunningAppProcesses();
        check(running != null && running.size() == 1 && running.get(0).pid == hostPid
                && a.getPackageName().equals(running.get(0).processName),
                "ActivityManager lists the current application and its real PID");
        check(a != null && a.getSystemService("no.such.service") == null, "unknown service is null, as on Android");

        Binder local = new Binder();
        IInterface owner = () -> local;
        String descriptor = "dur.test.AndroidHostProbe";
        local.attachInterface(owner, descriptor);
        check(local.queryLocalInterface(descriptor) == owner, "Binder resolves an attached local interface");
        var serviceManager = IServiceManager.Stub.asInterface(HostServiceManager.contextObject());
        var services = Arrays.asList(serviceManager.listServices(15));  // all dump priorities
        check(serviceManager.isDeclared("window") && services.contains("window")
                && serviceManager.checkService("window") != null,
                "ServiceManager lists and resolves its lazy window service");
        // as on a device: always there, also before the process has an ActivityThread
        for (String name : new String[] { "notification", "input", "content", "package" })
            check(serviceManager.isDeclared(name) && services.contains(name) && serviceManager.checkService(name) != null,
                    "ServiceManager lists and resolves its lazy " + name + " service");
        var notifications = android.app.INotificationManager.Stub.asInterface(serviceManager.checkService("notification"));
        check(!notifications.areNotificationsEnabled("dur.test.app"), "notifications are reported as disabled (nothing shows them)");
        report.append("  observed Binder services: activity=")
                .append(ServiceManager.checkService("activity") != null)
                .append(", display=").append(ServiceManager.checkService("display") != null).append('\n');
        try {
            Parcel parcel = Parcel.obtain();
            try {
                parcel.writeInt(42);
                parcel.setDataPosition(0);
                check(parcel.readInt() == 42, "Parcel integer round-trip");
            } finally {
                parcel.recycle();
            }
        } catch (UnsatisfiedLinkError missingNative) {
            report.append("  unavailable Parcel JNI: ").append(missingNative.getMessage()).append('\n');
        }

        check(SystemClock.uptimeMillis() > 0 && SystemClock.elapsedRealtime() >= SystemClock.uptimeMillis(),
              "SystemClock uptime <= elapsedRealtime");
        check(Log.i("dur-test", "hello from android.util.Log") > 0, "android.util.Log");
        LongSparseArray<String> sparse = new LongSparseArray<>();
        for (long i = 0; i < 100; i++) sparse.put(i * 7, "v" + i);
        check(sparse.size() == 100 && "v99".equals(sparse.get(693)), "LongSparseArray (VMRuntime.newUnpaddedArray)");
        check(activityLifecycle("finish-on-create", "create,destroy"),
                "finish in onCreate skips start, resume, pause and stop");
        check(activityLifecycle("finish-on-start", "create,start,stop,destroy"),
                "finish in onStart stops the Activity without pausing");
        check(activityLifecycle("finish-on-resume", "create,start,resume,pause,stop,destroy"),
                "resumed auxiliary Activity follows pause, stop and destroy");

        return (failures == 0 ? "PASS\n" : "FAIL (" + failures + ")\n") + report;
    }
}
