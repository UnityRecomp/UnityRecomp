package dur.android;

import android.app.Application;
import android.content.Context;
import android.content.ContextWrapper;
import java.lang.reflect.Method;

/** Publishes the installed Android Application on the host's main Looper. */
public final class HostApplication {
    private static volatile Application application;

    private HostApplication() {}

    public static void attach(Application app, Context context) throws ReflectiveOperationException {
        Method attach = ContextWrapper.class.getDeclaredMethod("attachBaseContext", Context.class);
        attach.setAccessible(true);
        attach.invoke(app, context);
        application = app;
    }

    public static Application get() { return application; }
}
