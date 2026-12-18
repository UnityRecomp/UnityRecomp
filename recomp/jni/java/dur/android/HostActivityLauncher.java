package dur.android;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.view.View;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.ArrayDeque;
import java.util.Deque;

/**
 * Starts this app's own Activities in the process, as ActivityThread.performLaunchActivity
 * does on a device, and returns their results.
 *
 * startActivity is asynchronous on Android: the Activity is created later on the main Looper.
 * Here the start is posted to the main Looper thread; there the Activity is instantiated,
 * attached like the launcher (HostActivity.attach: base context, Application, ActivityInfo,
 * theme), given its own task record (HostActivityTask: token, caller, request code) and the
 * Intent, and taken to the resumed state: onCreate, onStart, onPostCreate, onResume,
 * onPostResume. Activity.finish reaches HostActivityTask.finishActivity, which calls
 * finish() below: onPause, onStop, onDestroy, then the caller's onActivityResult (through
 * Activity.dispatchActivityResult, so the Fragment that asked receives it) when the Activity
 * was started for a result. An Activity started by another one the host runs pauses it, and
 * it resumes when the started one finishes. An exception thrown by the app's lifecycle code
 * is reported with its type and stack and then rethrown on the main Looper, as it would
 * crash the app there.
 *
 * With the Android native runtime (NativeRuntime.ready) the Activity has a framework window:
 * its lifecycle is the framework's own performCreate/Start/Resume/..., and its decor is added
 * to the window manager and made visible, which shows it as a Windows window
 * (DurSoftwareDialog). Without it there is no window: a flow Activity (SDK login, permission
 * or result helpers) runs completely; one that needs its own UI shows nothing. The game's
 * launcher Activity, which the Windows player renders, is never paused or stopped here.
 */
final class HostActivityLauncher {
    private HostActivityLauncher() {}

    private static final Deque<HostActivityTask.Record> stack = new ArrayDeque<>();
    private static Handler main;

    private static synchronized Handler mainHandler() {
        if (main == null)
            main = new Handler(Looper.getMainLooper());
        return main;
    }

    private static final Instrumentation instrumentation = new Instrumentation();

    /** who: the caller's Fragment that asked, or null; className: the <activity> or <activity-alias> name. */
    static void start(Activity caller, String who, Intent intent, String className, int requestCode) {
        Intent copy = new Intent(intent);
        android.util.Log.i("dur-host", "startActivity" + (requestCode >= 0 ? "ForResult (request " + requestCode + ")" : "")
                + ": " + className + " in this process, from " + (caller == null ? "?" : caller.getClass().getName()));
        mainHandler().post(() -> launch(caller, who, copy, className, requestCode));
    }

    /** The class an <activity> name runs: the target of an <activity-alias>, else the name itself. */
    private static String activityClass(HostContext context, ComponentName component) {
        if (!context.hasManifest())
            return component.getClassName();
        try {
            String target = context.getPackageManager().getActivityInfo(component, 0).targetActivity;
            return target != null ? target : component.getClassName();
        } catch (PackageManager.NameNotFoundException e) {
            return component.getClassName();
        }
    }

    private static void launch(Activity caller, String who, Intent intent, String className, int requestCode) {
        HostActivityTask.Record record = HostActivityTask.register(caller, who, requestCode);
        try {
            HostContext context = HostRuntime.context;
            ComponentName component = new ComponentName(context.getPackageName(), className);
            Activity a = (Activity) Class.forName(activityClass(context, component), true, caller != null
                    ? caller.getClassLoader() : HostActivityLauncher.class.getClassLoader())
                    .getDeclaredConstructor().newInstance();
            HostActivity.attach(a, context, context.application, component, record.token);
            set(a, "mReferrer", context.getPackageName());
            set(a, "mInstrumentation", instrumentation);
            a.setIntent(intent);
            record.activity = a;
            HostActivityTask.Record callerRecord = running(caller);
            if (callerRecord != null)
                pause(callerRecord);
            synchronized (stack) {
                stack.push(record);
            }
            // Activity.attach: the fragment host is attached before onCreate (whose base
            // implementation dispatches the fragments' create)
            fragments(a, "attachHost");
            if (framed(a)) {
                perform(a, "performCreate", new Class<?>[] { Bundle.class }, (Object) null);
            } else {
                call(a, "onCreate", new Class<?>[] { Bundle.class }, (Object) null);
                fragments(a, "dispatchActivityCreated", "noteStateNotSaved", "execPendingActions");
            }
            if (!record.finished) {
                record.started = true;
                if (framed(a)) {
                    perform(a, "performStart", new Class<?>[] { String.class }, "host launch");
                } else {
                    call(a, "onStart", new Class<?>[0]);
                    fragments(a, "dispatchStart");
                }
            }
            if (!record.finished)
                call(a, "onPostCreate", new Class<?>[] { Bundle.class }, (Object) null);
            if (!record.finished)
                resume(record);
            if (!record.finished && framed(a) && (boolean) get(a, "mVisibleFromClient")) {
                // ActivityThread.handleResumeActivity: the decor joins the window manager
                set(a, "mDecor", a.getWindow().getDecorView());
                perform(a, "makeVisible", new Class<?>[0]);
            }
            android.util.Log.i("dur-host", className + (record.finished ? " finished during its start" : " resumed"));
        } catch (ReflectiveOperationException e) {
            remove(record);
            HostActivityTask.forget(record);
            throw rethrow(className + " could not be started", e);
        }
    }

    /** Called by HostActivityTask.finishActivity (Activity.finish, any thread). */
    static void finish(HostActivityTask.Record record, int resultCode, Intent data) {
        mainHandler().post(() -> {
            Activity a = record.activity;
            String name = a.getClass().getName();
            try {
                pause(record);
                if (record.started) {
                    if (framed(a))
                        perform(a, "performStop", new Class<?>[] { boolean.class, String.class }, false, "host finish");
                    else
                        call(a, "onStop", new Class<?>[0]);
                }
                if (framed(a)) {
                    if ((boolean) get(a, "mWindowAdded")) {
                        a.getWindowManager().removeViewImmediate((View) get(a, "mDecor"));
                        set(a, "mWindowAdded", false);
                    }
                    perform(a, "performDestroy", new Class<?>[0]);
                } else {
                    call(a, "onDestroy", new Class<?>[0]);
                }
            } catch (ReflectiveOperationException e) {
                throw rethrow(name + " lifecycle while finishing", e);
            } finally {
                remove(record);
                HostActivityTask.forget(record);
            }
            boolean wanted = record.caller != null && record.requestCode >= 0;
            android.util.Log.i("dur-host", name + " finished, result " + resultCode
                    + (wanted ? " -> " + record.caller.getClass().getName() + ".onActivityResult(request "
                       + record.requestCode + ")" : " (not started for a result)"));
            try {
                if (wanted)  // Activity.dispatchActivityResult: onActivityResult, or the Fragment's
                    perform(record.caller, "dispatchActivityResult", new Class<?>[] { String.class, int.class, int.class,
                            Intent.class, String.class }, record.who, record.requestCode, resultCode, data, "ACTIVITY_RESULT");
                HostActivityTask.Record callerRecord = running(record.caller);
                if (callerRecord != null && callerRecord.started && !callerRecord.finished && !callerRecord.resumed)
                    resume(callerRecord);
            } catch (ReflectiveOperationException e) {
                throw rethrow(record.caller.getClass().getName() + " after the result of " + name, e);
            }
        });
    }

    /** The Activity has a framework window (HostActivity.attach with the Android native runtime). */
    private static boolean framed(Activity a) {
        return a.getWindow() != null;
    }

    private static void resume(HostActivityTask.Record record) throws ReflectiveOperationException {
        Activity a = record.activity;
        record.resumed = true;
        if (framed(a)) {  // onResume and onPostResume
            perform(a, "performResume", new Class<?>[] { boolean.class, String.class }, false, "host resume");
            return;
        }
        call(a, "onResume", new Class<?>[0]);
        if (!record.finished)
            call(a, "onPostResume", new Class<?>[0]);
    }

    private static void pause(HostActivityTask.Record record) throws ReflectiveOperationException {
        if (!record.resumed)
            return;
        record.resumed = false;
        if (framed(record.activity))
            perform(record.activity, "performPause", new Class<?>[0]);
        else
            call(record.activity, "onPause", new Class<?>[0]);
    }

    /** The record of an Activity this class runs, or null (the game's launcher Activity). */
    private static HostActivityTask.Record running(Activity a) {
        synchronized (stack) {
            for (HostActivityTask.Record r : stack)
                if (a != null && r.activity == a)
                    return r;
        }
        return null;
    }

    /** Reports the app's own exception and returns it unwrapped, as it leaves the lifecycle call on a device. */
    private static RuntimeException rethrow(String what, ReflectiveOperationException e) {
        Throwable cause = e instanceof InvocationTargetException ? e.getCause() : e;
        report(what, cause);
        if (cause instanceof Error error)
            throw error;
        return cause instanceof RuntimeException r ? r : new IllegalStateException(what, cause);
    }

    private static void remove(HostActivityTask.Record record) {
        synchronized (stack) {
            stack.remove(record);
        }
    }

    static boolean isTop(IBinder token) {
        synchronized (stack) {
            return stack.isEmpty() ? true : stack.peek().token == token;
        }
    }

    /** A lifecycle method as the framework calls it: mCalled cleared, then checked (super.onX() required). */
    private static void call(Activity a, String name, Class<?>[] types, Object... args) throws ReflectiveOperationException {
        Field called = Activity.class.getDeclaredField("mCalled");
        called.setAccessible(true);
        called.setBoolean(a, false);
        Method m = findMethod(a.getClass(), name, types);
        m.setAccessible(true);
        m.invoke(a, args);
        if (!called.getBoolean(a))
            throw new InvocationTargetException(new android.util.SuperNotCalledException(
                    "Activity " + a.getClass().getName() + " did not call through to super." + name + "()"));
    }

    private static Method findMethod(Class<?> c, String name, Class<?>[] types) throws NoSuchMethodException {
        for (Class<?> k = c; k != null; k = k.getSuperclass()) {
            try {
                return k.getDeclaredMethod(name, types);
            } catch (NoSuchMethodException ignored) {
            }
        }
        throw new NoSuchMethodException(c.getName() + "." + name);
    }

    /** Steps of the Activity's FragmentController, as Activity.attach/performCreate/Start/Resume drive them. */
    private static void fragments(Activity a, String... steps) throws ReflectiveOperationException {
        Field f = Activity.class.getDeclaredField("mFragments");
        f.setAccessible(true);
        Object fc = f.get(a);
        for (String step : steps) {
            if (step.equals("attachHost"))
                fc.getClass().getMethod(step, android.app.Fragment.class).invoke(fc, (Object) null);
            else
                fc.getClass().getMethod(step).invoke(fc);
        }
    }

    /** A final or package-private method of android.app.Activity itself (performCreate, makeVisible...). */
    private static void perform(Activity a, String name, Class<?>[] types, Object... args) throws ReflectiveOperationException {
        Method m = Activity.class.getDeclaredMethod(name, types);
        m.setAccessible(true);
        m.invoke(a, args);
    }

    private static Object get(Activity a, String field) throws ReflectiveOperationException {
        Field f = Activity.class.getDeclaredField(field);
        f.setAccessible(true);
        return f.get(a);
    }

    private static void set(Activity a, String field, Object value) throws ReflectiveOperationException {
        Field f = Activity.class.getDeclaredField(field);
        f.setAccessible(true);
        f.set(a, value);
    }

    private static void report(String what, Throwable t) {
        android.util.Log.e("dur-host", what + ": " + t);
        for (StackTraceElement frame : t.getStackTrace())
            android.util.Log.e("dur-host", "  at " + frame);
    }
}
