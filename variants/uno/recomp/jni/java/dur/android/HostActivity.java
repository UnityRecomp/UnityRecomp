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
 * device). A framework window supplies the layout inflater used by fragments.
 * Unity renders through the Windows player.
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

    static void attach(Activity a, Context base, Application application) throws ReflectiveOperationException {
        Method attachBase = ContextWrapper.class.getDeclaredMethod("attachBaseContext", Context.class);
        attachBase.setAccessible(true);
        attachBase.invoke(a, base);
        Field app = Activity.class.getDeclaredField("mApplication");
        app.setAccessible(true);
        app.set(a, application);
        Field token = Activity.class.getDeclaredField("mToken");
        token.setAccessible(true);
        android.os.IBinder hostToken = HostActivityTask.attach();
        token.set(a, hostToken);
        Field window = Activity.class.getDeclaredField("mWindow");
        window.setAccessible(true);
        var hostWindow = new com.android.internal.policy.PhoneWindow(a);
        hostWindow.setCallback(a);
        window.set(a, hostWindow);
        hostWindow.setWindowManager((android.view.WindowManager) base.getSystemService(Context.WINDOW_SERVICE),
                hostToken, a.getClass().getName());
        Field manager = Activity.class.getDeclaredField("mWindowManager");
        manager.setAccessible(true);
        manager.set(a, hostWindow.getWindowManager());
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
}
