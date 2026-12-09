package dur.android;

import android.app.Activity;
import android.app.Application;
import android.content.Context;
import android.content.Intent;
import android.os.Binder;
import android.os.Handler;
import android.os.Looper;
import android.os.Message;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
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
    /** The Looper of Unity's main thread (see prepareGameThread). */
    public static volatile Looper gameLooper;
    private static Handler gameHandler;
    private static Method loopOnce;
    private static long gameIdentity;
    static int displayWidth, displayHeight, displayDpi;

    private HostRuntime() {}

    /** AndroidX MultiDex expects a dotted version without a JVM vendor suffix. */
    public static String multiDexVersion(String original) {
        if (original == null)
            return original;
        Runtime.Version version = Runtime.version();
        return version.feature() + "." + version.interim() + "." + version.update();
    }

    public static void setDisplayConfiguration(int width, int height, int dpi) {
        displayWidth = width;
        displayHeight = height;
        displayDpi = dpi;
    }

    /** Starts the main Looper thread, creates the Activity on it and publishes it to Unity's Java side. */
    public static String start(String dataDir, String packageName) throws InterruptedException {
        new File(dataDir).mkdirs();
        if (java.security.Security.getProvider("BC") == null)
            java.security.Security.addProvider(new com.android.internal.org.bouncycastle.jce.provider.BouncyCastleProvider());
        context = new HostContext(dataDir, packageName);
        CountDownLatch ready = new CountDownLatch(1);
        Throwable[] failure = new Throwable[1];
        String[] notes = { "" };
        mainThread = new Thread(() -> {
            try {
                Looper.prepareMainLooper();
                // the process start of an Android app: its Application first (the manifest's
                // class, or android.app.Application), attached to the app context, onCreate()
                Application app = newApplication(context);
                context.application = app;
                app.onCreate();
                String[] which = { "" };
                Activity a = HostActivity.create(context.launcherActivityName(), which);
                HostActivity.attach(a, context, app);
                Intent launch = new Intent(Intent.ACTION_MAIN);
                launch.addCategory(Intent.CATEGORY_LAUNCHER);
                launch.setClassName(context.getPackageName(), a.getClass().getName());
                a.setIntent(launch);
                notes[0] = "; " + which[0];
                try {
                    HostActivity.startFragments(a);
                } catch (Throwable t) {
                    notes[0] += "; fragment host not started: " + t;
                }
                activity = a;
            } catch (Throwable t) {
                failure[0] = t;
            } finally {
                ready.countDown();
            }
            if (failure[0] == null) {
                try {
                    Looper.loop();
                } catch (RuntimeException | Error error) {
                    // Report exception types and stack frames without SDK messages or event payloads.
                    for (Throwable cause = error; cause != null; cause = cause.getCause()) {
                        android.util.Log.e("dur-host", "Android main Looper failed: " + cause.getClass().getName());
                        for (StackTraceElement frame : cause.getStackTrace())
                            android.util.Log.e("dur-host", "  at " + frame);
                    }
                    throw error;
                }
            }
        }, "main");
        mainThread.setDaemon(true);
        mainThread.start();
        ready.await();
        if (failure[0] != null) {
            java.io.StringWriter sw = new java.io.StringWriter();
            failure[0].printStackTrace(new java.io.PrintWriter(sw));
            return "main thread failed: " + sw;
        }
        return publishToUnity() + "; Application " + context.application.getClass().getName() + notes[0];
    }

    /**
     * On a device Unity's main thread (UnityMain) is a Looper thread: Java code the game
     * calls from C# may create Handlers on it (new Handler(Looper.myLooper())) and post
     * work that must run on the game thread. Called by the host on that thread (Windows
     * player's main thread) when it attaches to the VM; its messages are then run by
     * pumpGameThread() as the player loop advances.
     */
    public static String prepareGameThread() {
        if (gameLooper != null)
            return "game thread Looper already prepared on '" + gameLooper.getThread().getName() + "'";
        Method once;
        try {
            // Looper.loop() without its endless loop: one message per call (Android 12+; threshold
            // -1: the Looper's own slow-dispatch thresholds, as loop() passes without an override)
            once = Looper.class.getDeclaredMethod("loopOnce", Looper.class, long.class, int.class);
            once.setAccessible(true);
        } catch (ReflectiveOperationException e) {
            return "game thread Looper not prepared: the framework has no Looper.loopOnce (" + e + ")";
        }
        if (Looper.myLooper() == null)
            Looper.prepare();
        Thread t = Thread.currentThread();
        t.setName("UnityMain");
        loopOnce = once;
        gameIdentity = Binder.clearCallingIdentity();
        gameHandler = new Handler(Looper.myLooper());
        gameLooper = Looper.myLooper();
        return "Looper prepared on Unity's main thread (Java thread id " + t.getId() + ", now named '" + t.getName() + "')";
    }

    private static final class Mark implements Runnable {
        boolean reached;

        @Override
        public void run() {
            reached = true;
        }
    }

    /**
     * Runs, on the game thread, every message of its Looper that is due now, in order, and
     * returns without waiting for later ones: a mark is queued behind the due messages and
     * messages are dispatched until it is reached. Messages posted meanwhile for "now" run on
     * the next call. An exception thrown by a message goes to the thread's uncaught exception
     * handler, as an exception escaping Looper.loop() does on any thread of the host.
     */
    public static void pumpGameThread() {
        Looper looper = gameLooper;
        if (looper == null || Looper.myLooper() != looper || looper.getQueue().isIdle())
            return;
        Mark mark = new Mark();
        Message m = Message.obtain(gameHandler, mark);
        m.setAsynchronous(true); // not held back by a synchronization barrier
        gameHandler.sendMessage(m);
        while (!mark.reached) {
            try {
                if (!(Boolean) loopOnce.invoke(null, looper, gameIdentity, -1))
                    return; // the Looper quit
            } catch (InvocationTargetException e) {
                Thread t = Thread.currentThread();
                t.getUncaughtExceptionHandler().uncaughtException(t, e.getCause());
            } catch (IllegalAccessException e) {
                throw new IllegalStateException(e);
            }
        }
    }

    private static Application newApplication(HostContext context) throws ReflectiveOperationException {
        String name = context.applicationClassName();
        if (name != null && name.startsWith("."))
            name = context.getPackageName() + name;
        Application app = name == null ? new Application()
                : (Application) Class.forName(name).getDeclaredConstructor().newInstance();
        HostApplication.attach(app, context);
        return app;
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
            return "ok: UnityPlayer.currentActivity set, main Looper on thread '" + mainThread.getName() + "'"
                    + unityPlayerObject(up);
        } catch (ClassNotFoundException e) {
            return "ok: no com.unity3d.player.UnityPlayer on the class path (Activity created, not published)";
        } catch (Throwable t) {
            return "UnityPlayer.currentActivity not set: " + t;
        }
    }

    /**
     * The Activity's UnityPlayer (UnityPlayerActivity.mUnityPlayer), which Unity's C# reads
     * to create every AndroidJavaProxy (ReflectionHelper.newProxyInstance). On a device
     * onCreate constructs it: an Android view plus initJni() on libunity.so. On the host
     * the official Windows player is that player, so the object is allocated without its
     * constructor: Unity's own Java code then sees "native library not loaded"
     * (queueGLThreadEvent and the like return early) and its native methods are absent.
     */
    private static String unityPlayerObject(Class<?> up) {
        try {
            Field slot = null;
            for (Class<?> k = activity.getClass(); k != null && slot == null; k = k.getSuperclass())
                for (Field f : k.getDeclaredFields())
                    if (f.getType() == up && !java.lang.reflect.Modifier.isStatic(f.getModifiers())) {
                        slot = f;
                        break;
                    }
            if (slot == null)
                return "; the Activity has no UnityPlayer field";
            Field uf = Class.forName("sun.misc.Unsafe").getDeclaredField("theUnsafe");
            uf.setAccessible(true);
            Object unsafe = uf.get(null);
            Object player = unsafe.getClass().getMethod("allocateInstance", Class.class).invoke(unsafe, up);
            // The Java player's focus bookkeeping is still used by the SDK's Window callback.
            // Initialize its real state object while leaving the Android renderer inactive.
            try {
                Field state = up.getDeclaredField("mState");
                var ctor = state.getType().getDeclaredConstructor();
                ctor.setAccessible(true);
                state.setAccessible(true);
                state.set(player, ctor.newInstance());
            } catch (NoSuchFieldException ignored) {
                // Some Unity versions do not have this state field.
            }
            slot.setAccessible(true);
            slot.set(activity, player);
            return "; " + slot.getDeclaringClass().getSimpleName() + "." + slot.getName()
                    + " = UnityPlayer object without its Android view (the Windows player renders)";
        } catch (Throwable t) {
            return "; UnityPlayer object not created: " + t;
        }
    }
}
