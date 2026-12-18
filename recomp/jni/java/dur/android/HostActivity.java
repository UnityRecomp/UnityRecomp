package dur.android;

import android.app.Activity;
import android.app.Application;
import android.content.Context;
import android.content.ContextWrapper;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

/**
 * The Activity a Unity game expects in UnityPlayer.currentActivity.
 *
 * As Instrumentation.newActivity does on a device, the host instantiates the
 * app's own launcher Activity class (from its manifest), so the object has the
 * class, fields and overrides the game's code expects; HostActivity itself is
 * used only when the app declares no usable launcher Activity. Created on the
 * main Looper thread (Activity.runOnUiThread posts to that thread, as on a
 * device). It has no window: Unity renders through the Windows player, so the
 * Activity's onCreate (which would build the Android UnityPlayer view on top of
 * libunity.so) is not run, and fields it would set stay null.
 *
 * What Activity.attach() does that the app can observe is done here: the base
 * context, the app's Application (getApplication()), and a FragmentManager with
 * the Activity as host, moved to the resumed state, so headless fragments (SDK
 * result/permission helpers) attach and run their lifecycle as on a device.
 */
public class HostActivity extends Activity {
    public HostActivity() {}

    /** Instance of the launcher Activity class, or HostActivity; the String[] gets a note. */
    static Activity create(String className, String[] note) {
        if (className != null) {
            try {
                Class<?> c = Class.forName(className);
                if (Activity.class.isAssignableFrom(c)) {
                    note[0] = "launcher Activity " + className;
                    return (Activity) c.getDeclaredConstructor().newInstance();
                }
                note[0] = className + " is not an Activity; using " + HostActivity.class.getName();
            } catch (Throwable t) {
                note[0] = "launcher Activity " + className + " not instantiable (" + t + "); using " + HostActivity.class.getName();
            }
        } else
            note[0] = "no launcher Activity in the manifest; using " + HostActivity.class.getName();
        return new HostActivity();
    }

    /** The game's launcher Activity: attached with a task record of its own. */
    static void attach(Activity a, Context base, Application application) throws ReflectiveOperationException {
        attach(a, base, application, null, null);
    }

    /**
     * Activity.attach for an Activity the host runs: base context, Application, component,
     * ActivityInfo and theme, window and token. component: what the Intent resolved to (an
     * activity-alias keeps its own name), or null for the class itself; token: the task
     * record's (HostActivityTask), or null to create the launcher's.
     */
    static void attach(Activity a, Context base, Application application, android.content.ComponentName as,
                       android.os.IBinder taskToken) throws ReflectiveOperationException {
        if (as == null)
            as = new android.content.ComponentName(base.getPackageName(), a.getClass().getName());
        Method attachBase = ContextWrapper.class.getDeclaredMethod("attachBaseContext", Context.class);
        attachBase.setAccessible(true);
        attachBase.invoke(a, base);
        Field app = Activity.class.getDeclaredField("mApplication");
        app.setAccessible(true);
        app.set(a, application);
        // Activity.attach stores the ActivityInfo of the component (initWindowDecorActionBar,
        // setContentView/addContentView, getRequestedOrientation... read it)
        android.content.pm.ActivityInfo info = activityInfo(as, base);
        Field activityInfo = Activity.class.getDeclaredField("mActivityInfo");
        activityInfo.setAccessible(true);
        activityInfo.set(a, info);
        // Activity.attach: mComponent (getComponentName, getLocalClassName...)
        Field component = Activity.class.getDeclaredField("mComponent");
        component.setAccessible(true);
        component.set(a, as);
        Field manager = Activity.class.getDeclaredField("mWindowManager");
        manager.setAccessible(true);
        Field token = Activity.class.getDeclaredField("mToken");
        token.setAccessible(true);
        if (taskToken != null)
            token.set(a, taskToken);
        if (!NativeRuntime.ready) {
            // no Android window: Unity renders through the Windows player
            manager.set(a, base.getSystemService(Context.WINDOW_SERVICE));
            applyTheme(a, info);
            return;
        }
        // a framework window supplies the layout inflater used by fragments and dialogs (UNO)
        android.os.IBinder hostToken = taskToken != null ? taskToken : HostActivityTask.attach();
        token.set(a, hostToken);
        Field window = Activity.class.getDeclaredField("mWindow");
        window.setAccessible(true);
        var hostWindow = new com.android.internal.policy.PhoneWindow(a);
        hostWindow.setCallback(a);
        window.set(a, hostWindow);
        hostWindow.setWindowManager((android.view.WindowManager) base.getSystemService(Context.WINDOW_SERVICE),
                hostToken, a.getClass().getName());
        manager.set(a, hostWindow.getWindowManager());
        applyTheme(a, info);
    }

    /** The manifest's ActivityInfo for the component (PackageManager), or a bare one for HostActivity. */
    private static android.content.pm.ActivityInfo activityInfo(android.content.ComponentName component, Context base) {
        try {
            // without the manifest (java/app.json) there is no declared ActivityInfo
            if (base instanceof HostContext host && !host.hasManifest())
                throw new android.content.pm.PackageManager.NameNotFoundException(component.getClassName());
            return base.getPackageManager().getActivityInfo(component, 0);
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            android.content.pm.ActivityInfo info = new android.content.pm.ActivityInfo();
            info.name = component.getClassName();
            info.packageName = base.getPackageName();
            if (base instanceof HostContext host && !host.hasManifest()) {
                // no manifest: an application without declared attributes (theme 0)
                info.applicationInfo = new android.content.pm.ApplicationInfo();
                info.applicationInfo.packageName = base.getPackageName();
            } else {
                info.applicationInfo = base.getApplicationInfo();
            }
            return info;
        }
    }

    /** ActivityThread.performLaunchActivity: the activity's theme (or the application's), after attach. */
    private static void applyTheme(Activity a, android.content.pm.ActivityInfo info) {
        int theme = info.getThemeResource();
        if (theme != 0)
            a.setTheme(theme);
    }

    /** Fragment host up to RESUMED (FragmentController, as Activity.performCreate/Start/Resume drive it). */
    static void startFragments(Activity a) throws ReflectiveOperationException {
        Field f = Activity.class.getDeclaredField("mFragments");
        f.setAccessible(true);
        Object fc = f.get(a);
        Class<?> c = fc.getClass();
        c.getMethod("attachHost", android.app.Fragment.class).invoke(fc, (Object) null);
        for (String step : new String[] { "dispatchCreate", "dispatchActivityCreated", "noteStateNotSaved",
                                          "execPendingActions", "dispatchStart", "dispatchResume", "execPendingActions" })
            c.getMethod(step).invoke(fc);
    }

    /**
     * UnityPlayerActivity.onCreate(Bundle) as the app's onCreate calls it (super.onCreate,
     * redirected here by AndroidPathsRewriter). On a device it builds the Android view of
     * Unity's player over libunity.so; on this host the Windows player renders, so its
     * equivalent is the UnityPlayer object without a view in mUnityPlayer, which the app's
     * code may have dropped just before (quit() and null). Nothing else is skipped: the
     * rest of the app's onCreate runs as on a device.
     */
    public static void unityPlayerActivityOnCreate(Activity a, android.os.Bundle saved) {
        String note = HostRuntime.ensureUnityPlayerObject(a);
        android.util.Log.i("dur-host", "UnityPlayerActivity.onCreate (host equivalent): " + note);
    }
}
