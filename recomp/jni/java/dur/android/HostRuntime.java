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
import java.lang.reflect.InvocationTargetException;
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
    static int displayWidth, displayHeight, displayDpi;
    private static Looper unityLooper;
    private static Handler unityPump;
    private static Method loopOnce;
    private static boolean pumping;
    private static boolean pumpFinished;
    private static final Runnable endPump = () -> pumpFinished = true;

    private HostRuntime() {}

    static native int[] currentWindowGeometry();
    /** The Looper of Unity's main thread (see prepareGameThread; UNO, -Ddur.java.gameLooper). */
    public static volatile Looper gameLooper;
    private static Handler gameHandler;
    private static long gameIdentity;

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
                if (Boolean.getBoolean("dur.java.activityOnCreate"))
                    notes[0] += "; " + processActivityThread(app);
                // handleBindApplication: the manifest's content providers before Application.onCreate
                notes[0] += "; " + installContentProviders(app);
                app.onCreate();
                String[] which = { "" };
                Activity a = HostActivity.create(context.launcherActivityName(), which);
                HostActivity.attach(a, context, app);
                Intent launch = new Intent(Intent.ACTION_MAIN);
                launch.addCategory(Intent.CATEGORY_LAUNCHER);
                launch.setClassName(context.getPackageName(), a.getClass().getName());
                a.setIntent(launch);
                notes[0] += "; " + which[0];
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
                        // A NullPointerException message is the JVM's description of the
                        // failing bytecode (helpful NPE), not SDK data
                        android.util.Log.e("dur-host", "Android main Looper failed: " + cause.getClass().getName()
                                + (cause instanceof NullPointerException && cause.getMessage() != null ? ": " + cause.getMessage() : ""));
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
        String published = publishToUnity();
        if (Boolean.getBoolean("dur.java.activityOnCreate"))
            published += "; " + runActivityOnCreate();
        HostRuntimeIntegrationProbe.launch(context);
        return published + "; Application " + context.application.getClass().getName() + notes[0]
                + "; Android UI " + mainThread + ", Unity JVM caller " + Thread.currentThread()
                + ", Unity caller has Looper=" + (Looper.myLooper() != null)
                + ", framework loader=" + Looper.class.getClassLoader()
                + ", UI context loader=" + mainThread.getContextClassLoader()
                + ", Unity context loader=" + Thread.currentThread().getContextClassLoader();
    }

    /**
     * The launcher Activity's own onCreate, on the main Looper thread as Android runs it
     * (opt-in: -Ddur.java.activityOnCreate=true). Its super.onCreate into
     * UnityPlayerActivity is the host equivalent (HostActivity.unityPlayerActivityOnCreate).
     * Failures are reported with the exception, not hidden.
     */
    private static String runActivityOnCreate() throws InterruptedException {
        CountDownLatch done = new CountDownLatch(1);
        Throwable[] failure = new Throwable[1];
        new Handler(mainThreadLooper()).post(() -> {
            try {
                Method onCreate = Activity.class.getDeclaredMethod("onCreate", android.os.Bundle.class);
                onCreate.setAccessible(true);
                onCreate.invoke(activity, (android.os.Bundle) null);
            } catch (InvocationTargetException e) {
                failure[0] = e.getCause();
            } catch (Throwable t) {
                failure[0] = t;
            } finally {
                done.countDown();
            }
        });
        if (!done.await(60, java.util.concurrent.TimeUnit.SECONDS))
            return activity.getClass().getSimpleName() + ".onCreate still running after 60 s on the main Looper";
        if (failure[0] == null)
            return activity.getClass().getSimpleName() + ".onCreate completed on the main Looper";
        java.io.StringWriter sw = new java.io.StringWriter();
        failure[0].printStackTrace(new java.io.PrintWriter(sw));
        return activity.getClass().getSimpleName() + ".onCreate threw " + sw;
    }

    /**
     * Every Android app process has one android.app.ActivityThread, made by
     * ActivityThread.main on the main Looper thread; framework code reaches it through
     * ActivityThread.currentActivityThread() (Android 12+ SplashScreen registers its
     * manager there from Activity.getSplashScreen). The host makes that object with its own
     * constructor on the main thread and records the process's Application, as
     * handleBindApplication does. Not done: attach() to system_server (there is none here),
     * so nothing in it pretends a binder connection exists.
     */
    private static String processActivityThread(Application app) {
        try {
            Class<?> at = Class.forName("android.app.ActivityThread");
            java.lang.reflect.Constructor<?> ctor = at.getDeclaredConstructor();
            ctor.setAccessible(true);
            Object thread = ctor.newInstance();
            Field initial = at.getDeclaredField("mInitialApplication");
            initial.setAccessible(true);
            initial.set(thread, app);
            Field all = at.getDeclaredField("mAllApplications");
            all.setAccessible(true);
            @SuppressWarnings("unchecked") java.util.List<Object> apps = (java.util.List<Object>) all.get(thread);
            apps.add(app);
            // handleBindApplication's record of the bind: the process name of the app's main
            // process is its package name (Application.getProcessName, currentProcessName)
            Class<?> bindData = Class.forName("android.app.ActivityThread$AppBindData");
            java.lang.reflect.Constructor<?> bindCtor = bindData.getDeclaredConstructor();
            bindCtor.setAccessible(true);
            Object bound = bindCtor.newInstance();
            Field processName = bindData.getDeclaredField("processName");
            processName.setAccessible(true);
            processName.set(bound, app.getPackageName());
            Field appInfo = bindData.getDeclaredField("appInfo");
            appInfo.setAccessible(true);
            appInfo.set(bound, app.getApplicationInfo());
            Field boundField = at.getDeclaredField("mBoundApplication");
            boundField.setAccessible(true);
            boundField.set(thread, bound);
            Field current = at.getDeclaredField("sCurrentActivityThread");
            current.setAccessible(true);
            current.set(null, thread);
            return "process ActivityThread created on the main thread, process name " + app.getPackageName() + " (no system_server attach)";
        } catch (Throwable t) {
            return "process ActivityThread not created: " + t;
        }
    }

    private static Looper mainThreadLooper() {
        return Looper.getMainLooper();
    }

    /** mUnityPlayer of the Activity: the UnityPlayer object without its Android view. */
    static String ensureUnityPlayerObject(Activity a) {
        try {
            Class<?> up = Class.forName("com.unity3d.player.UnityPlayer", true, a.getClass().getClassLoader());
            for (Class<?> k = a.getClass(); k != null; k = k.getSuperclass())
                for (Field f : k.getDeclaredFields())
                    if (f.getType() == up && !java.lang.reflect.Modifier.isStatic(f.getModifiers())) {
                        f.setAccessible(true);
                        if (f.get(a) != null)
                            return "mUnityPlayer present";
                        return "mUnityPlayer recreated" + unityPlayerObject(up);
                    }
            return "the Activity has no UnityPlayer field";
        } catch (Throwable t) {
            return "UnityPlayer object not available: " + t;
        }
    }

    /** Unity's Android player has a second Looper, owned by the game thread. */
    public static boolean prepareUnityLooper() throws ReflectiveOperationException {
        if (!Boolean.getBoolean("dur.java.unityLooper"))
            return false;
        loopOnce = Looper.class.getDeclaredMethod("loopOnce", Looper.class, long.class, int.class);
        loopOnce.setAccessible(true);
        Looper.prepare();
        unityLooper = Looper.myLooper();
        unityPump = Handler.createAsync(unityLooper);
        return true;
    }

    /** Called by the Windows message loop on the Unity thread. */
    public static void pumpUnityLooper() throws Throwable {
        if (pumping || Looper.myLooper() != unityLooper)
            return;
        pumping = true;
        pumpFinished = false;
        try {
            // A due async message keeps loopOnce from blocking, even behind a sync barrier.
            if (unityPump.post(endPump))
                for (int i = 0; i < 32 && !pumpFinished; i++)
                    if (!(boolean) loopOnce.invoke(null, unityLooper, 0L, -1))
                        break;
        } catch (InvocationTargetException e) {
            throw e.getCause();
        } finally {
            if (!pumpFinished)
                unityPump.removeCallbacks(endPump);
            pumping = false;
        }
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

    /**
     * ActivityThread.installContentProviders for the app's main process: each provider
     * of the manifest is created with the app's class loader and attachInfo(context, info)
     * runs its onCreate, before Application.onCreate. This is how SDKs initialize
     * themselves on Android (FacebookInitProvider, FirebaseInitProvider, androidx
     * startup). A provider that fails is logged with its exception; on a device it
     * would end the process, here the others still start.
     */
    private static String installContentProviders(Application app) {
        if (!context.hasManifest())
            return "no manifest (java/app.json): no content providers to install";
        var providers = ((HostPackageManager) context.getPackageManager()).mainProcessProviders();
        int started = 0;
        StringBuilder failed = new StringBuilder();
        for (android.content.pm.ProviderInfo info : providers) {
            try {
                var provider = (android.content.ContentProvider) Class.forName(info.name, true,
                        app.getClassLoader()).getDeclaredConstructor().newInstance();
                provider.attachInfo(app, info);
                HostContentResolver.publish(info.authority, provider);
                android.util.Log.i("dur-host", "content provider installed: " + info.name + " (" + info.authority + ")");
                started++;
            } catch (Throwable t) {
                Throwable cause = t instanceof java.lang.reflect.InvocationTargetException && t.getCause() != null ? t.getCause() : t;
                android.util.Log.e("dur-host", "content provider " + info.name + " failed to install: " + cause);
                for (StackTraceElement frame : cause.getStackTrace())
                    android.util.Log.e("dur-host", "  at " + frame);
                failed.append(failed.length() == 0 ? "" : ", ").append(info.name);
            }
        }
        return started + "/" + providers.size() + " content providers installed"
                + (failed.length() == 0 ? "" : " (failed: " + failed + ")");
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

    /**
     * The UnityPlayer constructor's library check, which the host does not run (the object is
     * allocated without its constructor): a private static void method taking the
     * ApplicationInfo calls NativeLoader.load(nativeLibraryDir) and, when it returns true,
     * marks the native libraries as loaded. UnityPlayer.UnitySendMessage drops every message
     * until then. The method is found by that signature (its name is obfuscated per Unity
     * version); NativeLoader.load is registered by the host and answers true, the Unity
     * player being already loaded in this process.
     */
    public static String markUnityNativeLoaded() {
        Class<?> up;
        try {
            up = Class.forName("com.unity3d.player.UnityPlayer");
        } catch (ClassNotFoundException e) {
            return "UnityPlayer not on the class path: native-loaded flag not set";
        }
        java.util.List<Method> found = new java.util.ArrayList<>();
        for (Method m : up.getDeclaredMethods()) {
            int mod = m.getModifiers();
            if (java.lang.reflect.Modifier.isStatic(mod) && java.lang.reflect.Modifier.isPrivate(mod)
                    && m.getReturnType() == void.class && m.getParameterCount() == 1
                    && m.getParameterTypes()[0] == android.content.pm.ApplicationInfo.class)
                found.add(m);
        }
        if (found.size() != 1)
            return "UnityPlayer has " + found.size() + " private static void (ApplicationInfo) methods: "
                    + "native-loaded flag not set, UnitySendMessage keeps dropping messages";
        Method m = found.get(0);
        android.content.pm.ApplicationInfo info = activity != null ? activity.getApplicationInfo()
                                                                   : new android.content.pm.ApplicationInfo();
        try {
            m.setAccessible(true);
            m.invoke(null, info);
            return "UnityPlayer." + m.getName() + "(ApplicationInfo) ran: native libraries marked loaded "
                    + "(UnitySendMessage delivers)";
        } catch (InvocationTargetException e) {
            return "UnityPlayer." + m.getName() + "(ApplicationInfo) threw " + e.getCause();
        } catch (ReflectiveOperationException | RuntimeException e) {
            return "UnityPlayer." + m.getName() + "(ApplicationInfo) not run: " + e;
        }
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
            // with the Activity's own onCreate, mUnityPlayer is made where a device makes it:
            // in super.onCreate (HostActivity.unityPlayerActivityOnCreate), not before
            return "ok: UnityPlayer.currentActivity set, main Looper on thread '" + mainThread.getName() + "'"
                    + (Boolean.getBoolean("dur.java.activityOnCreate")
                       ? "; mUnityPlayer left to the Activity's onCreate" : unityPlayerObject(up));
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
