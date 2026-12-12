package dur.android;

import android.app.Activity;
import android.content.Intent;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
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
 * Activity.dispatchActivityResult, so fragments that asked receive it) when the Activity was
 * started for a result. An exception thrown by the app's lifecycle code is reported with its
 * type and stack and then rethrown on the main Looper, as it would crash the app there.
 * The Activity has no Android window of its own: a flow Activity (SDK login, permission or
 * result helpers) runs completely; one that needs its own UI shows nothing.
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

    static void start(Activity caller, Intent intent, String className, int requestCode) {
        Intent copy = new Intent(intent);
        android.util.Log.i("dur-host", "startActivity" + (requestCode >= 0 ? "ForResult (request " + requestCode + ")" : "")
                + ": " + className + " in this process, from " + (caller == null ? "?" : caller.getClass().getName()));
        mainHandler().post(() -> launch(caller, copy, className, requestCode));
    }

    private static void launch(Activity caller, Intent intent, String className, int requestCode) {
        HostActivityTask.Record record = HostActivityTask.register(caller, requestCode);
        try {
            Activity a = (Activity) Class.forName(className, true, caller != null ? caller.getClassLoader()
                    : HostActivityLauncher.class.getClassLoader()).getDeclaredConstructor().newInstance();
            HostContext context = HostRuntime.context;
            HostActivity.attach(a, context, context.application);
            set(a, "mToken", record.token);
            set(a, "mReferrer", context.getPackageName());
            a.setIntent(intent);
            record.activity = a;
            synchronized (stack) {
                stack.push(record);
            }
            // Activity.attach: the fragment host is attached before onCreate (whose base
            // implementation dispatches the fragments' create)
            fragments(a, "attachHost");
            call(a, "onCreate", new Class<?>[] { android.os.Bundle.class }, (Object) null);
            fragments(a, "dispatchActivityCreated", "noteStateNotSaved", "execPendingActions");
            if (!record.finished) {
                record.started = true;
                call(a, "onStart", new Class<?>[0]);
                fragments(a, "dispatchStart");
            }
            if (!record.finished)
                call(a, "onPostCreate", new Class<?>[] { android.os.Bundle.class }, (Object) null);
            if (!record.finished) {
                record.resumed = true;
                call(a, "onResume", new Class<?>[0]);
            }
            if (!record.finished)
                call(a, "onPostResume", new Class<?>[0]);
            android.util.Log.i("dur-host", className + (record.finished ? " finished during its start" : " resumed"));
        } catch (ReflectiveOperationException e) {
            remove(record);
            HostActivityTask.forget(record);
            Throwable cause = e instanceof InvocationTargetException ? e.getCause() : e;
            report(className + " could not be started", cause);
            if (cause instanceof RuntimeException)
                throw (RuntimeException) cause;
            if (cause instanceof Error)
                throw (Error) cause;
            throw new IllegalStateException(className + " could not be started", cause);
        }
    }

    /** Called by HostActivityTask.finishActivity (Activity.finish, any thread). */
    static void finish(HostActivityTask.Record record, int resultCode, Intent data) {
        mainHandler().post(() -> {
            Activity a = record.activity;
            String name = a == null ? "?" : a.getClass().getName();
            try {
                if (a != null) {
                    if (record.resumed)
                        call(a, "onPause", new Class<?>[0]);
                    if (record.started)
                        call(a, "onStop", new Class<?>[0]);
                    call(a, "onDestroy", new Class<?>[0]);
                }
            } catch (ReflectiveOperationException e) {
                report(name + " lifecycle while finishing", e instanceof InvocationTargetException ? e.getCause() : e);
            } finally {
                remove(record);
                HostActivityTask.forget(record);
            }
            android.util.Log.i("dur-host", name + " finished, result " + resultCode
                    + (record.caller != null && record.requestCode >= 0 ? " -> " + record.caller.getClass().getName()
                       + ".onActivityResult(request " + record.requestCode + ")" : " (not started for a result)"));
            if (record.caller != null && record.requestCode >= 0)
                deliver(record.caller, record.requestCode, resultCode, data);
        });
    }

    private static void remove(HostActivityTask.Record record) {
        synchronized (stack) {
            stack.remove(record);
        }
    }

    /** Activity.dispatchActivityResult(who=null, requestCode, resultCode, data, reason): onActivityResult and fragments. */
    private static void deliver(Activity caller, int requestCode, int resultCode, Intent data) {
        try {
            Method m = Activity.class.getDeclaredMethod("dispatchActivityResult", String.class, int.class, int.class,
                    Intent.class, String.class);
            m.setAccessible(true);
            m.invoke(caller, null, requestCode, resultCode, data, "ACTIVITY_RESULT");
        } catch (InvocationTargetException e) {
            report(caller.getClass().getName() + ".onActivityResult", e.getCause());
            if (e.getCause() instanceof RuntimeException)
                throw (RuntimeException) e.getCause();
            throw new IllegalStateException(e.getCause());
        } catch (ReflectiveOperationException e) {
            report("Activity.dispatchActivityResult unavailable", e);
            throw new IllegalStateException(e);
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
