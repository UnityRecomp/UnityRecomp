package libcore.util;

import java.lang.ref.Cleaner;

/**
 * Host replacement of libcore's NativeAllocationRegistry (UnityRecomp,
 * Android compatibility layer). Android's version is built on sun.misc.Cleaner,
 * which ART's libcore has and JDK 9+ removed; this one keeps the same public API
 * and behaviour on java.lang.ref.Cleaner: when the Java object becomes
 * unreachable, freeFunction(nativePtr) runs once (applyFreeFunction, native).
 * It precedes android-all on the class path.
 */
public class NativeAllocationRegistry {
    private static final Cleaner CLEANER = Cleaner.create();
    private final ClassLoader classLoader;
    private final long freeFunction;
    private final long size;

    public static NativeAllocationRegistry createNonmalloced(ClassLoader classLoader, long freeFunction, long size) {
        return new NativeAllocationRegistry(classLoader, freeFunction, size);
    }

    public static NativeAllocationRegistry createMalloced(ClassLoader classLoader, long freeFunction, long size) {
        return new NativeAllocationRegistry(classLoader, freeFunction, size);
    }

    public static NativeAllocationRegistry createMalloced(ClassLoader classLoader, long freeFunction) {
        return new NativeAllocationRegistry(classLoader, freeFunction, 0);
    }

    public NativeAllocationRegistry(ClassLoader classLoader, long freeFunction, long size) {
        if (size < 0)
            throw new IllegalArgumentException("Invalid native allocation size: " + size);
        this.classLoader = classLoader;
        this.freeFunction = freeFunction;
        this.size = size;
    }

    public Runnable registerNativeAllocation(Object referent, long nativePtr) {
        if (referent == null)
            throw new IllegalArgumentException("referent is null");
        if (nativePtr == 0)
            throw new IllegalArgumentException("nativePtr is null");
        final long fn = freeFunction;
        Cleaner.Cleanable c = CLEANER.register(referent, new Runnable() {
            private boolean done;
            @Override public synchronized void run() {
                if (!done) {
                    done = true;
                    applyFreeFunction(fn, nativePtr);
                }
            }
        });
        return c::clean;
    }

    public static native void applyFreeFunction(long freeFunction, long nativePtr);
}
