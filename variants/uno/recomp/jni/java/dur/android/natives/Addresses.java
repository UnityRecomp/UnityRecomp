package dur.android.natives;

import java.lang.ref.WeakReference;
import java.lang.ref.ReferenceQueue;
import java.lang.reflect.Field;
import java.util.Map;
import java.util.WeakHashMap;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicLong;
import java.util.function.LongConsumer;

/**
 * Host-side plumbing for framework natives implemented in Java
 * (UnityRecomp, Android compatibility layer):
 *  - "addresses" of primitive arrays: ART lets native code take an array's
 *    address (VMRuntime.addressOf) and the framework passes it to natives such
 *    as AssetManager.nativeApplyStyle; on the JVM the address is a token that
 *    maps back to the same array (Robolectric's ShadowVMRuntime does the same);
 *  - free functions implemented in Java: NativeAllocationRegistry receives a
 *    free-function "pointer" from natives like nativeGetThemeFreeFunction; for
 *    Java-implemented natives it is a negative token dispatched here;
 *  - small reflective accessors the ported natives need.
 */
public final class Addresses {
    private static final AtomicLong next = new AtomicLong(0x10000);
    private static final Map<Object, Long> byArray = new WeakHashMap<>();
    private static final Map<Long, ArrayReference> byAddress = new ConcurrentHashMap<>();
    private static final ReferenceQueue<Object> collected = new ReferenceQueue<>();

    private static final class ArrayReference extends WeakReference<Object> {
        final long token;
        ArrayReference(Object array, long token) {
            super(array, collected);
            this.token = token;
        }
    }

    private Addresses() {}

    public static synchronized long addressOf(Object array) {
        if (array == null)
            return 0;
        for (ArrayReference old; (old = (ArrayReference) collected.poll()) != null; )
            byAddress.remove(old.token, old);
        Long a = byArray.get(array);
        if (a == null) {
            a = next.addAndGet(0x1000);
            byArray.put(array, a);
            byAddress.put(a, new ArrayReference(array, a));
        }
        return a;
    }

    public static Object get(long address) {
        WeakReference<Object> r = byAddress.get(address);
        return r == null ? null : r.get();
    }

    // ---- free functions implemented in Java ------------------------------------
    private static final Map<Long, LongConsumer> freeFunctions = new ConcurrentHashMap<>();
    private static final AtomicLong nextFree = new AtomicLong(0);

    /** A free-function token (negative, never a valid code address) for NativeAllocationRegistry. */
    public static long javaFreeFunction(LongConsumer free) {
        long t = nextFree.decrementAndGet();
        freeFunctions.put(t, free);
        return t;
    }

    /** True when the token was a Java free function (it has then been applied). */
    public static boolean applyJavaFree(long token, long ptr) {
        LongConsumer f = token < 0 ? freeFunctions.get(token) : null;
        if (f == null)
            return false;
        f.accept(ptr);
        return true;
    }

    // ---- reflective accessors ------------------------------------------------------
    public static long apkAssetsPtr(Object apkAssets) {
        return longField(apkAssets, "mNativePtr");
    }

    public static String staticString(Class<?> c, String name) {
        try {
            Field f = c.getDeclaredField(name);
            f.setAccessible(true);
            return (String) f.get(null);
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(c.getName() + "." + name, e);
        }
    }

    public static long longField(Object o, String name) {
        try {
            Field f = o.getClass().getDeclaredField(name);
            f.setAccessible(true);
            return f.getLong(o);
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(name + " of " + o.getClass().getName(), e);
        }
    }

    /** The framework's resources (framework-res.apk on a device): the android-all jar on the class path. */
    public static String frameworkJar() {
        for (String e : System.getProperty("java.class.path").split(java.io.File.pathSeparator))
            if (e.replace('\\', '/').matches(".*/android-all[^/]*\\.jar"))
                return e;
        throw new IllegalStateException("android-all jar not on the class path");
    }
}
