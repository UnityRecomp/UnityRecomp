package dur.android;

import android.app.Activity;
import android.app.Application;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.os.Looper;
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
    static int displayWidth, displayHeight, displayDpi;

    private HostRuntime() {}

    public static void setDisplayConfiguration(int width, int height, int dpi) {
        displayWidth = width;
        displayHeight = height;
        displayDpi = dpi;
    }

    /** Starts the main Looper thread, creates the Activity on it and publishes it to Unity's Java side. */
    public static String start(String dataDir, String packageName) throws InterruptedException {
        new File(dataDir).mkdirs();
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
            if (failure[0] == null)
                Looper.loop();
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

    private static Application newApplication(HostContext context) throws ReflectiveOperationException {
        String name = context.applicationClassName();
        if (name != null && name.startsWith("."))
            name = context.getPackageName() + name;
        Application app = name == null ? new Application()
                : (Application) Class.forName(name).getDeclaredConstructor().newInstance();
        Method attach = ContextWrapper.class.getDeclaredMethod("attachBaseContext", Context.class);
        attach.setAccessible(true);
        attach.invoke(app, context);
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
            slot.setAccessible(true);
            slot.set(activity, player);
            return "; " + slot.getDeclaringClass().getSimpleName() + "." + slot.getName()
                    + " = UnityPlayer object without its Android view (the Windows player renders)";
        } catch (Throwable t) {
            return "; UnityPlayer object not created: " + t;
        }
    }
}
